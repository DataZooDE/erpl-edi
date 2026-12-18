//! The `text` and `pages` kinds of the guarded helper (ADR 0010 decision 7): a PDF's text layer and its pages as
//! PNG images, read with hayro 0.7.1 (the copy Typst 0.15 already compiles in; rasterised by vello_cpu).
//!
//! Both kinds first run a scan pass over every page with a counting device: it collects the glyphs (for `text`), and
//! it stops the interpreter with a limit (not a crash) on too many drawing operations or an image larger than the
//! limits, before anything is rasterised or decoded. Then `pages` renders each page at `dpi`, scaled down to the edge
//! and pixel caps. Every call into hayro runs under `catch_unwind`: a hayro panic is `PdfError::Panic`, never an
//! unwind out of here (the helper is built with `panic = "unwind"` for this).
//!
//! What is not bounded here (the helper's OS limits and time budget stop it): work hayro does without a device call
//! (decompressing a content-stream bomb, interpreting soft masks, tiling patterns and Type 3 glyphs while
//! rasterising).

use std::any::Any;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::sync::Arc;

use hayro::hayro_interpret::font::{FontData, FontQuery, Glyph, StandardFont};
use hayro::hayro_interpret::hayro_cmap::BfString;
use hayro::hayro_interpret::hayro_syntax::object::Stream;
use hayro::hayro_interpret::hayro_syntax::page::Page;
use hayro::hayro_interpret::hayro_syntax::{LoadPdfError, Pdf};
use hayro::hayro_interpret::{
    interpret_page, BlendMode, ClipPath, Context, Device, GlyphDrawMode, Image, InterpreterCache,
    InterpreterSettings, Paint, PathDrawMode, SoftMask, TransformExt,
};
use hayro::vello_cpu::color::palette::css::WHITE;
use kurbo::{Affine, BezPath, Point, Rect};

use crate::frame::PdfLimits;

/// Why a `text` or `pages` request failed.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum PdfError {
    /// A limit of the request: (cause, message). Causes: pages, pixels, output, text, image, operations, page_size.
    Limit(&'static str, String),
    /// The PDF cannot be read (damaged, encrypted). No pages is Limit("pages").
    Unreadable(String),
    /// hayro panicked; caught.
    Panic(String),
}

/// The panic payload a scan device raises to stop the interpreter at a limit.
#[derive(Debug)]
pub struct LimitHit(pub &'static str, pub String);

/// Whether a panic payload is a limit stop (the helper's panic hook keeps those quiet).
pub fn is_limit_hit(p: &(dyn Any + Send)) -> bool {
    p.is::<LimitHit>()
}

fn panic_text(p: &(dyn Any + Send)) -> String {
    if let Some(s) = p.downcast_ref::<&str>() {
        s.to_string()
    } else if let Some(s) = p.downcast_ref::<String>() {
        s.clone()
    } else {
        "a panic without a message".into()
    }
}

fn guarded<T>(f: impl FnOnce() -> Result<T, PdfError>) -> Result<T, PdfError> {
    match catch_unwind(AssertUnwindSafe(f)) {
        Ok(r) => r,
        Err(p) => match p.downcast::<LimitHit>() {
            Ok(l) => Err(PdfError::Limit(l.0, l.1)),
            Err(p) => Err(PdfError::Panic(panic_text(p.as_ref()))),
        },
    }
}

/// The standard 14 fonts for PDFs that do not embed them: the Foxit fonts Typst ships (as typst-svg resolves them).
fn standard_font(f: StandardFont) -> Option<(FontData, u32)> {
    use typst_assets::pdf;
    let bytes: &'static [u8] = match f {
        StandardFont::Helvetica => pdf::SANS,
        StandardFont::HelveticaBold => pdf::SANS_BOLD,
        StandardFont::HelveticaOblique => pdf::SANS_ITALIC,
        StandardFont::HelveticaBoldOblique => pdf::SANS_BOLD_ITALIC,
        StandardFont::Courier => pdf::FIXED,
        StandardFont::CourierBold => pdf::FIXED_BOLD,
        StandardFont::CourierOblique => pdf::FIXED_ITALIC,
        StandardFont::CourierBoldOblique => pdf::FIXED_BOLD_ITALIC,
        StandardFont::TimesRoman => pdf::SERIF,
        StandardFont::TimesBold => pdf::SERIF_BOLD,
        StandardFont::TimesItalic => pdf::SERIF_ITALIC,
        StandardFont::TimesBoldItalic => pdf::SERIF_BOLD_ITALIC,
        StandardFont::ZapfDingBats => pdf::DING_BATS,
        StandardFont::Symbol => pdf::SYMBOL,
    };
    Some((Arc::new(bytes), 0))
}

fn settings() -> InterpreterSettings {
    InterpreterSettings {
        font_resolver: Arc::new(|q| match q {
            FontQuery::Standard(s) => standard_font(*s),
            FontQuery::Fallback(f) => standard_font(f.pick_standard_font()),
        }),
        // Predefined CMaps are not embedded (Typst builds hayro without them): such CID text has no text layer.
        cmap_resolver: Arc::new(|_| None),
        warning_sink: Arc::new(|_| {}),
        // Filled-in form fields live in widget annotations.
        render_annotations: true,
    }
}

fn open(pdf: &[u8], lim: &PdfLimits) -> Result<Pdf, PdfError> {
    let doc = Pdf::new(pdf.to_vec()).map_err(|e| {
        PdfError::Unreadable(match e {
            LoadPdfError::Decryption(_) => "the PDF is encrypted and cannot be read".into(),
            LoadPdfError::Invalid => "the PDF is damaged and cannot be read".into(),
        })
    })?;
    let n = doc.pages().len();
    if n == 0 {
        // A limit, not "unreadable": the LLM path refuses it before sending, like too many pages (ADR 0010).
        return Err(PdfError::Limit("pages", "the PDF has no pages".into()));
    }
    if n as u64 > lim.max_pages as u64 {
        return Err(PdfError::Limit("pages", format!("the PDF has {n} pages, more than the limit of {}", lim.max_pages)));
    }
    Ok(doc)
}

/// One glyph of the text layer, in page space (pt, origin top left, y down).
#[derive(Debug, Clone)]
struct G {
    x: f64,
    y: f64,
    end_x: f64,
    size: f64,
    text: String,
}

/// The scan device: counts operations and image pixels against the limits, collects glyphs.
///
/// An operation costs 1 + the current clip/group nesting: interpreting inside nested forms gets slower with the
/// depth (hayro saves and restores state and resolves resources through every parent), so a self-drawing form
/// (2^50 draws at hayro's depth limit) reaches the limit in about a second instead of minutes.
struct Scan<'l> {
    lim: &'l PdfLimits,
    ops: u64,
    depth: u64,
    drawn_pixels: u64,
    glyphs: Vec<G>,
    page: usize,
}

impl Scan<'_> {
    fn op(&mut self) {
        self.ops = self.ops.saturating_add(1 + self.depth);
        if self.ops > self.lim.max_operations {
            std::panic::panic_any(LimitHit(
                "operations",
                format!(
                    "the PDF needs more than {} drawing operations (page {})",
                    self.lim.max_operations,
                    self.page + 1
                ),
            ));
        }
    }

    fn image(&mut self, w: u64, h: u64, what: &str) {
        let px = w.saturating_mul(h);
        if px > self.lim.max_image_pixels {
            std::panic::panic_any(LimitHit(
                "image",
                format!(
                    "page {} has {what} of {w} x {h} pixels, more than the limit of {} pixels",
                    self.page + 1,
                    self.lim.max_image_pixels
                ),
            ));
        }
        self.drawn_pixels = self.drawn_pixels.saturating_add(px);
        if self.drawn_pixels > self.lim.max_drawn_image_pixels {
            std::panic::panic_any(LimitHit(
                "image",
                format!(
                    "the PDF draws images of more than {} pixels in all (page {})",
                    self.lim.max_drawn_image_pixels,
                    self.page + 1
                ),
            ));
        }
    }
}

fn stream_dims(s: &Stream<'_>) -> (u64, u64) {
    let d = s.dict();
    let n = |k: &[u8]| d.get::<i64>(k).unwrap_or(0).max(0) as u64;
    (n(b"Width"), n(b"Height"))
}

impl<'a> Device<'a> for Scan<'_> {
    fn set_soft_mask(&mut self, _mask: Option<SoftMask<'a>>) {}
    fn set_blend_mode(&mut self, _blend_mode: BlendMode) {}
    fn draw_path(&mut self, _path: &BezPath, _t: Affine, _paint: &Paint<'a>, _mode: &PathDrawMode) {
        self.op();
    }
    fn push_clip_path(&mut self, _clip: &ClipPath) {
        self.op();
        self.depth += 1;
    }
    fn push_transparency_group(&mut self, _opacity: f32, _mask: Option<SoftMask<'a>>, _blend: BlendMode) {
        self.op();
        self.depth += 1;
    }
    fn draw_glyph(&mut self, glyph: &Glyph<'a>, transform: Affine, glyph_transform: Affine, _p: &Paint<'a>, _m: &GlyphDrawMode) {
        self.op();
        let text = match glyph.as_unicode() {
            Some(BfString::Char(c)) => c.to_string(),
            Some(BfString::String(s)) => s,
            None => return,
        };
        // Glyph space has 1000 units per em.
        let m = transform * glyph_transform;
        let o = m * Point::ORIGIN;
        let size = (m * Point::new(0.0, 1000.0) - o).hypot();
        let adv = match glyph {
            Glyph::Outline(g) => g.advance_width().map(f64::from).filter(|a| *a > 0.0),
            Glyph::Type3(_) => None,
        };
        let end_x = match adv {
            Some(a) => (m * Point::new(a, 0.0)).x,
            None => o.x + 0.5 * size,
        };
        if o.x.is_finite() && o.y.is_finite() && end_x.is_finite() && size.is_finite() && size > 0.0 {
            self.glyphs.push(G { x: o.x, y: o.y, end_x, size, text });
        }
    }
    fn draw_image(&mut self, image: Image<'a, '_>, _t: Affine) {
        self.op();
        self.image(image.width() as u64, image.height() as u64, "an image");
        if let Image::Raster(r) = &image {
            let d = r.stream().dict();
            for key in [&b"SMask"[..], b"Mask"] {
                if let Some(s) = d.get::<Stream<'_>>(key) {
                    let (w, h) = stream_dims(&s);
                    self.image(w, h, "an image mask");
                }
            }
        }
    }
    fn pop_clip_path(&mut self) {
        self.depth = self.depth.saturating_sub(1);
    }
    fn pop_transparency_group(&mut self) {
        self.depth = self.depth.saturating_sub(1);
    }
}

fn scan_page<'a>(page: &Page<'a>, cache: &InterpreterCache<'a>, scan: &mut Scan<'_>) {
    let (w, h) = page.render_dimensions();
    scan.depth = 0;
    let mut ctx = Context::new(
        page.initial_transform(true).to_kurbo(),
        Rect::new(0.0, 0.0, w as f64, h as f64),
        cache,
        page.xref(),
        settings(),
    );
    interpret_page(page, &mut ctx, scan);
}

/// Orders the glyphs of one page into lines (top to bottom) and words (left to right).
fn assemble(mut glyphs: Vec<G>) -> String {
    // Fill-and-stroke and fake bold draw the same glyph twice at (nearly) the same place.
    let mut kept: Vec<G> = Vec::with_capacity(glyphs.len());
    for g in glyphs.drain(..) {
        let dup = kept.last().is_some_and(|p| {
            p.text == g.text && (p.x - g.x).abs() < 0.1 * g.size && (p.y - g.y).abs() < 0.1 * g.size
        });
        if !dup {
            kept.push(g);
        }
    }
    kept.sort_by(|a, b| a.y.total_cmp(&b.y));
    let mut lines: Vec<Vec<G>> = Vec::new();
    let mut base = f64::NEG_INFINITY;
    for g in kept {
        match lines.last_mut() {
            Some(line) if g.y - base <= 0.5 * g.size.max(1.0) => line.push(g),
            _ => {
                base = g.y;
                lines.push(vec![g]);
            }
        }
    }
    let mut out = String::new();
    for mut line in lines {
        line.sort_by(|a, b| a.x.total_cmp(&b.x));
        let mut s = String::new();
        let mut prev: Option<&G> = None;
        for g in &line {
            if let Some(p) = prev {
                let gap = g.x - p.end_x;
                let em = p.size.max(g.size);
                let spaced = s.ends_with(char::is_whitespace) || g.text.starts_with(char::is_whitespace);
                if !spaced && gap > 1.5 * em {
                    s.push_str("  ");
                } else if !spaced && gap > 0.15 * em {
                    s.push(' ');
                }
            }
            s.push_str(&g.text);
            prev = Some(g);
        }
        out.push_str(s.trim_end());
        out.push('\n');
    }
    out
}

/// The text layer of every page, in reading order as far as the glyph positions give it.
pub fn text(pdf: &[u8], lim: &PdfLimits) -> Result<Vec<String>, PdfError> {
    guarded(|| {
        let doc = open(pdf, lim)?;
        let cache = InterpreterCache::new();
        let mut scan = Scan { lim, ops: 0, depth: 0, drawn_pixels: 0, glyphs: Vec::new(), page: 0 };
        let mut out = Vec::new();
        let mut bytes = 0u64;
        for (i, page) in doc.pages().iter().enumerate() {
            scan.page = i;
            scan_page(page, &cache, &mut scan);
            let t = assemble(std::mem::take(&mut scan.glyphs));
            bytes += t.len() as u64;
            if bytes > lim.max_output_bytes {
                return Err(PdfError::Limit(
                    "text",
                    format!("the text layer has more than {} bytes (page {})", lim.max_output_bytes, i + 1),
                ));
            }
            out.push(t);
        }
        Ok(out)
    })
}

/// Measurement: (pages, drawing operations, drawn image pixels) of a PDF under `lim`.
#[doc(hidden)]
pub fn scan_stats(pdf: &[u8], lim: &PdfLimits) -> Result<(usize, u64, u64), PdfError> {
    guarded(|| {
        let doc = open(pdf, lim)?;
        let cache = InterpreterCache::new();
        let mut scan = Scan { lim, ops: 0, depth: 0, drawn_pixels: 0, glyphs: Vec::new(), page: 0 };
        for (i, page) in doc.pages().iter().enumerate() {
            scan.page = i;
            scan_page(page, &cache, &mut scan);
            scan.glyphs.clear();
        }
        Ok((doc.pages().len(), scan.ops, scan.drawn_pixels))
    })
}

/// The pixel size of a page image: `dpi`, scaled down to the edge and pixel caps.
pub fn page_pixels(w_pt: f32, h_pt: f32, lim: &PdfLimits) -> (u16, u16, f32) {
    let (w, h) = (w_pt.max(1.0) as f64, h_pt.max(1.0) as f64);
    let mut scale = lim.dpi as f64 / 72.0;
    scale = scale.min(lim.max_edge_px as f64 / w.max(h));
    if w * h * scale * scale > lim.max_page_pixels as f64 {
        scale = (lim.max_page_pixels as f64 / (w * h)).sqrt();
    }
    let px = |v: f64| ((v * scale).floor() as u64).clamp(1, u16::MAX as u64) as u16;
    (px(w), px(h), scale as f32)
}

/// Every page as a PNG (8-bit grey when the page has no colour, else RGB), white background.
pub fn pages(pdf: &[u8], lim: &PdfLimits) -> Result<Vec<Vec<u8>>, PdfError> {
    guarded(|| {
        let doc = open(pdf, lim)?;
        // Everything that can be refused is refused before the first pixel.
        let mut sizes = Vec::new();
        let mut total = 0u64;
        for (i, page) in doc.pages().iter().enumerate() {
            let (w, h) = page.render_dimensions();
            let max = lim.max_page_pt as f32;
            if !(w <= max && h <= max) {
                return Err(PdfError::Limit(
                    "page_size",
                    format!("page {} is {w:.0} x {h:.0} pt, larger than the limit of {} pt", i + 1, lim.max_page_pt),
                ));
            }
            let (pw, ph, scale) = page_pixels(w, h, lim);
            total += pw as u64 * ph as u64;
            if total > lim.max_total_pixels {
                return Err(PdfError::Limit(
                    "pixels",
                    format!("the page images need more than {} pixels in all (page {})", lim.max_total_pixels, i + 1),
                ));
            }
            sizes.push((pw, ph, scale));
        }
        let cache = InterpreterCache::new();
        let mut scan = Scan { lim, ops: 0, depth: 0, drawn_pixels: 0, glyphs: Vec::new(), page: 0 };
        for (i, page) in doc.pages().iter().enumerate() {
            scan.page = i;
            scan_page(page, &cache, &mut scan);
            scan.glyphs.clear();
        }

        let rcache = hayro::RenderCache::new();
        let isettings = settings();
        let mut out = Vec::new();
        let mut bytes = 0u64;
        for (i, (page, &(pw, ph, scale))) in doc.pages().iter().zip(&sizes).enumerate() {
            let rs = hayro::RenderSettings {
                x_scale: scale,
                y_scale: scale,
                width: Some(pw),
                height: Some(ph),
                bg_color: WHITE,
            };
            let pixmap = hayro::render(page, &rcache, &isettings, &rs);
            let png = encode_png(pixmap.width(), pixmap.height(), pixmap.data_as_u8_slice())
                .map_err(|e| PdfError::Panic(format!("PNG encoding of page {}: {e}", i + 1)))?;
            bytes += png.len() as u64;
            if bytes > lim.max_output_bytes {
                return Err(PdfError::Limit(
                    "output",
                    format!("the page images have more than {} bytes (page {})", lim.max_output_bytes, i + 1),
                ));
            }
            out.push(png);
        }
        Ok(out)
    })
}

/// PNG of an opaque RGBA buffer (the white background makes every pixel opaque, so premultiplied = straight).
fn encode_png(w: u16, h: u16, rgba: &[u8]) -> Result<Vec<u8>, png::EncodingError> {
    let grey = rgba.chunks_exact(4).all(|p| p[0] == p[1] && p[1] == p[2]);
    let (color, data): (png::ColorType, Vec<u8>) = if grey {
        (png::ColorType::Grayscale, rgba.chunks_exact(4).map(|p| p[0]).collect())
    } else {
        (png::ColorType::Rgb, rgba.chunks_exact(4).flat_map(|p| [p[0], p[1], p[2]]).collect())
    };
    let mut out = Vec::new();
    let mut enc = png::Encoder::new(&mut out, w as u32, h as u32);
    enc.set_color(color);
    enc.set_depth(png::BitDepth::Eight);
    enc.set_compression(png::Compression::Fast);
    let mut wr = enc.write_header()?;
    wr.write_image_data(&data)?;
    wr.finish()?;
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn page_pixels_follow_dpi_then_the_caps() {
        let lim = PdfLimits::default();
        // A4 at 150 dpi: 595 x 842 pt -> 1239 x 1754 px, under both caps.
        let (w, h, _) = page_pixels(595.0, 842.0, &lim);
        assert_eq!((w, h), (1239, 1754));
        // A3 at 150 dpi would be 1754 x 2480: the long edge is capped at 2000.
        let (w, h, _) = page_pixels(842.0, 1191.0, &lim);
        assert_eq!(h, 2000);
        assert!(w <= 1414 && w >= 1413, "{w}");
        // A square page: the edge cap gives 2000 x 2000 = 4 000 000 <= 4 194 304.
        let (w, h, _) = page_pixels(2000.0, 2000.0, &lim);
        assert_eq!((w, h), (2000, 2000));
        // A tighter pixel cap wins over the edge cap.
        let small = PdfLimits { max_page_pixels: 1_000_000, ..lim };
        let (w, h, _) = page_pixels(2000.0, 2000.0, &small);
        assert!(w as u64 * h as u64 <= 1_000_000 && w >= 999, "{w} x {h}");
        // A sliver never becomes 0 pixels.
        assert_eq!(page_pixels(0.1, 14_400.0, &lim).0, 1);
    }

    fn g(x: f64, y: f64, end_x: f64, t: &str) -> G {
        G { x, y, end_x, size: 10.0, text: t.into() }
    }

    #[test]
    fn glyphs_become_lines_and_words() {
        // Drawn out of order: second line first, words with a gap, a duplicate (fill + stroke), a far column.
        let glyphs = vec![
            g(10.0, 30.0, 16.0, "B"),
            g(16.0, 30.0, 22.0, "2"),
            g(10.0, 10.0, 16.0, "A"),
            g(16.0, 10.2, 22.0, "1"),
            g(16.0, 10.2, 22.0, "1"),
            g(25.0, 10.0, 31.0, "x"),
            g(200.0, 10.0, 206.0, "z"),
        ];
        assert_eq!(assemble(glyphs), "A1 x  z\nB2\n");
    }
}
