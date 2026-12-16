//! Logo checks before the logo reaches Typst (ADR 0007 decisions 4 and 8): at most 5 MB, raster images at most
//! 4096 × 4096 px and fully decodable, SVGs without references to anything outside themselves.

use std::io::Cursor;

use image::{ImageFormat, ImageReader, Limits};

use crate::options::LogoType;
use crate::Failure;

pub const MAX_LOGO_BYTES: usize = 5 * 1024 * 1024;
pub const MAX_LOGO_PX: u32 = 4096;

/// Virtual path of the logo in the Typst world.
pub fn virtual_path(t: LogoType) -> &'static str {
    match t {
        LogoType::Png => "/logo.png",
        LogoType::Jpeg => "/logo.jpg",
        LogoType::Svg => "/logo.svg",
    }
}

pub fn check(bytes: &[u8], t: LogoType) -> Result<(), Failure> {
    if bytes.len() > MAX_LOGO_BYTES {
        return Err(Failure::limit(
            "logo",
            format!("the logo has {} bytes, more than the limit of 5 MB; use a smaller file", bytes.len()),
        ));
    }
    match t {
        LogoType::Png => raster(bytes, ImageFormat::Png, "PNG"),
        LogoType::Jpeg => {
            raster(bytes, ImageFormat::Jpeg, "JPEG")?;
            jpeg_complete(bytes)
        }
        LogoType::Svg => svg(bytes),
    }
}

fn bad(msg: impl Into<String>) -> Failure {
    Failure::value("logo", msg)
}

fn raster(bytes: &[u8], fmt: ImageFormat, name: &str) -> Result<(), Failure> {
    if image::guess_format(bytes).ok() != Some(fmt) {
        return Err(bad(format!("the logo is not a {name} file (logo_type says {})", name.to_lowercase())));
    }
    // PNG: the size is in IHDR; read it before any decoder, so a header claiming a huge image is a limit even when
    // the rest of the file is broken.
    let header = (fmt == ImageFormat::Png && bytes.len() >= 24 && &bytes[12..16] == b"IHDR").then(|| {
        (u32::from_be_bytes(bytes[16..20].try_into().unwrap()), u32::from_be_bytes(bytes[20..24].try_into().unwrap()))
    });
    let (w, h) = match header {
        Some(d) => d,
        None => ImageReader::with_format(Cursor::new(bytes), fmt)
            .into_dimensions()
            .map_err(|e| bad(format!("the {name} logo cannot be read: {e}")))?,
    };
    if w > MAX_LOGO_PX || h > MAX_LOGO_PX {
        return Err(Failure::limit(
            "logo",
            format!("the logo is {w} × {h} px, more than the limit of 4096 × 4096 px; scale it down"),
        ));
    }
    let mut reader = ImageReader::with_format(Cursor::new(bytes), fmt);
    let mut limits = Limits::default();
    limits.max_image_width = Some(MAX_LOGO_PX);
    limits.max_image_height = Some(MAX_LOGO_PX);
    limits.max_alloc = Some(128 * 1024 * 1024);
    reader.limits(limits);
    reader.decode().map_err(|e| bad(format!("the {name} logo cannot be decoded: {e}")))?;
    Ok(())
}

/// The JPEG decoder accepts truncated scans (filling the rest with grey); a logo must be complete: after the first
/// start-of-scan there must be an end-of-image marker. Segments before the scan are skipped by their lengths, so an
/// EXIF thumbnail's markers do not count.
fn jpeg_complete(b: &[u8]) -> Result<(), Failure> {
    let truncated = || bad("the JPEG logo is truncated (no end-of-image marker after the image data)");
    let mut i = 2; // after SOI
    loop {
        // Skip fill bytes.
        while i < b.len() && b[i] == 0xFF && b.get(i + 1) == Some(&0xFF) {
            i += 1;
        }
        if i + 4 > b.len() || b[i] != 0xFF {
            return Err(truncated());
        }
        let marker = b[i + 1];
        if marker == 0xD9 {
            return Err(truncated()); // EOI before any scan
        }
        let len = u16::from_be_bytes([b[i + 2], b[i + 3]]) as usize;
        if marker == 0xDA {
            let scan = i + 2 + len;
            return match b.get(scan..).and_then(|rest| rest.windows(2).position(|w| w == [0xFF, 0xD9])) {
                Some(_) => Ok(()),
                None => Err(truncated()),
            };
        }
        i += 2 + len;
    }
}

/// Limits of an SVG logo after expansion (ADR 0007 decision 4; crew finding F3, measured in rust/NOTES-w2.md): the
/// elements Typst/usvg/krilla will instantiate, counting every `<use>`, marker vertex, pattern use and embedded SVG
/// with its multiplicity, and the pixels of embedded rasters (the same budget as one raster logo).
pub const MAX_SVG_NODES: u64 = 50_000;
pub const MAX_SVG_PIXELS: u64 = MAX_LOGO_PX as u64 * MAX_LOGO_PX as u64;
/// SVG in a data: URL in an SVG ... at most this deep.
const MAX_SVG_NESTING: usize = 3;
/// <marker> and <pattern> elements are charged to every shape (they are inherited) and may nest; more than this many
/// (or style-sheet url() targets) is refused.
const MAX_INSTANCED: usize = 8;

#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
struct Cost {
    nodes: u64,
    px: u64,
}

impl Cost {
    fn add(self, o: Cost) -> Cost {
        Cost { nodes: self.nodes.saturating_add(o.nodes), px: self.px.saturating_add(o.px) }
    }
    fn times(self, k: u64) -> Cost {
        Cost { nodes: self.nodes.saturating_mul(k), px: self.px.saturating_mul(k) }
    }
}

/// Distinct embedded raster pixels decoded so far (stops decoding early, before the multiplied total is known).
struct Budget {
    px_seen: u64,
}

fn svg(bytes: &[u8]) -> Result<(), Failure> {
    let cost = svg_doc(bytes, 0, &mut Budget { px_seen: 0 })?;
    over(cost)?;
    // Parse exactly as the renderer will: an SVG usvg rejects is this logo's problem, not a bug of the template.
    let tree = usvg::Tree::from_data(bytes, &usvg::Options::default())
        .map_err(|e| bad(format!("the SVG logo cannot be read: {e}")))?;
    fn count(g: &usvg::Group, n: &mut u64) {
        for c in g.children() {
            *n += 1;
            if *n > MAX_SVG_NODES {
                return;
            }
            if let usvg::Node::Group(g) = c {
                count(g, n);
            }
            c.subroots(|s| count(s, n));
        }
    }
    let mut n = 0;
    count(tree.root(), &mut n);
    over(Cost { nodes: n, px: 0 })
}

fn over(c: Cost) -> Result<(), Failure> {
    if c.nodes > MAX_SVG_NODES {
        return Err(Failure::limit(
            "logo",
            format!(
                "the SVG logo expands to {} elements (counting <use>, markers, patterns and embedded SVGs), more than \
                 the limit of {MAX_SVG_NODES}; simplify it or use a PNG",
                if c.nodes == u64::MAX { "too many".to_string() } else { c.nodes.to_string() }
            ),
        ));
    }
    if c.px > MAX_SVG_PIXELS {
        return Err(Failure::limit(
            "logo",
            format!(
                "the images embedded in the SVG logo have more than {MAX_SVG_PIXELS} pixels in all (the limit of one \
                 4096 × 4096 px logo, each use counted); scale them down"
            ),
        ));
    }
    Ok(())
}

const SHAPES: [&str; 10] = ["path", "rect", "circle", "ellipse", "line", "polyline", "polygon", "text", "tspan", "textPath"];
const RENDERED: [&str; 14] =
    ["path", "rect", "circle", "ellipse", "line", "polyline", "polygon", "text", "tspan", "textPath", "g", "use", "image", "svg"];

/// `url(#id)` targets in a value (attribute, style attribute or style sheet).
fn url_ids(v: &str) -> impl Iterator<Item = &str> {
    v.match_indices("url(").filter_map(move |(i, _)| {
        let rest = v[i + 4..].trim_start().trim_start_matches(['"', '\'']);
        let id = rest.strip_prefix('#')?;
        Some(id.split([')', '"', '\'']).next().unwrap_or("").trim())
    })
}

/// An upper bound of the vertices of a shape (each one may carry a marker): its numbers plus its commands.
fn vertices(n: roxmltree::Node) -> u64 {
    let v = n.attribute("d").or_else(|| n.attribute("points")).unwrap_or("");
    let numbers = v.split(|c: char| !(c.is_ascii_digit() || c == '.')).filter(|t| !t.is_empty()).count();
    let commands = v.chars().filter(|c| c.is_ascii_alphabetic()).count();
    (numbers + commands + 2) as u64
}

/// The checks of one SVG document (the logo, or an SVG in one of its data: URLs) and its cost after expansion.
fn svg_doc(bytes: &[u8], depth: usize, budget: &mut Budget) -> Result<Cost, Failure> {
    let what = if depth == 0 { "the SVG logo" } else { "an SVG embedded in the SVG logo" };
    let text = std::str::from_utf8(bytes).map_err(|_| bad(format!("{what} is not UTF-8 text (compressed .svgz is not supported)")))?;
    let doc = roxmltree::Document::parse_with_options(
        text,
        roxmltree::ParsingOptions { allow_dtd: true, nodes_limit: 1_000_000, ..Default::default() },
    )
    .map_err(|e| bad(format!("{what} is not well-formed XML: {e}")))?;
    if doc.root_element().tag_name().name() != "svg" {
        return Err(bad(format!("{what} has no <svg> root element")));
    }
    let external = |v: &str| {
        let v = v.trim();
        !(v.is_empty() || v.starts_with('#') || v.get(..5).is_some_and(|p| p.eq_ignore_ascii_case("data:")))
    };
    let css_external = |css: &str| {
        let lower = css.to_ascii_lowercase();
        lower.contains("@import")
            || lower.match_indices("url(").any(|(i, _)| {
                let rest = css[i + 4..].trim_start().trim_start_matches(['"', '\'']);
                external(rest.split([')', '"', '\'']).next().unwrap_or(""))
            })
    };
    let mut ids = std::collections::HashMap::new();
    let mut instanced = Vec::new();
    let mut global = Vec::new(); // url(#id) targets of style sheets
    for n in doc.descendants() {
        if n.is_element() {
            for a in n.attributes() {
                let name = a.name();
                if (name == "href" || name == "src") && external(a.value()) {
                    return Err(bad(format!(
                        "{what} references {:?} (in <{} {}>); only #fragment and data: references are allowed",
                        a.value(),
                        n.tag_name().name(),
                        name
                    )));
                }
                if css_external(a.value()) {
                    return Err(bad(format!("{what} references an external resource in its {name} attribute")));
                }
            }
            if let Some(id) = n.attribute("id") {
                ids.insert(id, n);
            }
            match n.tag_name().name() {
                "marker" => instanced.push((n.id().get_usize(), true)),
                "pattern" => instanced.push((n.id().get_usize(), false)),
                _ => {}
            }
        }
        if n.is_text() && n.parent_element().is_some_and(|p| p.tag_name().name() == "style") {
            let css = n.text().unwrap_or("");
            if css_external(css) {
                return Err(bad(format!("{what} references an external resource in a <style> element")));
            }
            global.extend(url_ids(css).map(str::to_string));
        }
    }
    global.sort();
    global.dedup();
    if instanced.len() > MAX_INSTANCED || global.len() > MAX_INSTANCED {
        return Err(Failure::limit("logo", format!("{what} has more than {MAX_INSTANCED} <marker>/<pattern> elements or style-sheet url() references")));
    }
    let target = |id: &str| ids.get(id).map(|n| n.id().get_usize());
    let node = |i: usize| doc.get_node(roxmltree::NodeId::new(i as u32)).expect("node index of this document");
    let len = doc.descendants().count() + 1;
    // last[i]: the last node index inside node i (node indices are in document order).
    let mut last: Vec<usize> = (0..len).collect();
    for n in doc.descendants().collect::<Vec<_>>().into_iter().rev() {
        if let Some(c) = n.last_child() {
            last[n.id().get_usize()] = last[c.id().get_usize()];
        }
    }
    let is_instanced = |t: usize| instanced.iter().any(|&(i, _)| i == t);

    // Edges of an element: (target, multiplicity). References to markers and patterns are not edges: every shape is
    // charged for all of them (they are inherited properties), see the levels below. A reference to an element
    // that contains the referrer (a shape inside the clipPath a style sheet applies to it) is not followed.
    let edges = |n: roxmltree::Node| -> Vec<(usize, u64)> {
        let i = n.id().get_usize();
        let mut e: Vec<(usize, u64)> = n.children().filter(|c| c.is_element()).map(|c| (c.id().get_usize(), 1)).collect();
        let mut refs: Vec<usize> = Vec::new();
        for a in n.attributes() {
            if a.name() == "href" {
                refs.extend(a.value().trim().strip_prefix('#').and_then(target));
            }
            refs.extend(url_ids(a.value()).filter_map(target));
        }
        if RENDERED.contains(&n.tag_name().name()) {
            refs.extend(global.iter().filter_map(|id| target(id)));
        }
        e.extend(refs.into_iter().filter(|&t| !is_instanced(t) && !(t..=last[t]).contains(&i)).map(|t| (t, 1)));
        e
    };

    // Embedded images, decoded once.
    let mut own = vec![Cost { nodes: 1, px: 0 }; len];
    for n in doc.descendants().filter(|n| n.is_element()) {
        let c = &mut own[n.id().get_usize()];
        if matches!(n.tag_name().name(), "text" | "tspan" | "textPath") {
            let chars: u64 = n.children().filter(|c| c.is_text()).map(|t| t.text().unwrap_or("").chars().count() as u64).sum();
            c.nodes = c.nodes.saturating_add(chars);
        }
        if let Some(href) = n.attributes().find(|a| a.name() == "href").map(|a| a.value().trim()) {
            if href.get(..5).is_some_and(|p| p.eq_ignore_ascii_case("data:")) {
                *c = c.add(embedded(href, depth, budget)?);
                over(*c)?;
            }
        }
    }

    // Markers and patterns nest (usvg draws markers on the paths inside a marker, only not the same marker again),
    // so the cost is computed in levels: level 0 without them, level k charging every shape vertices x the markers
    // and once the patterns of level k-1. A chain cannot be longer than the number of markers and patterns.
    let root = doc.root_element();
    let mut prev: Option<Vec<Cost>> = None;
    for _level in 0..=instanced.len() {
        let (mk, pk) = match &prev {
            None => (Cost::default(), Cost::default()),
            Some(p) => instanced.iter().fold((Cost::default(), Cost::default()), |(m, q), &(t, marker)| {
                if marker {
                    (m.add(p[t]), q)
                } else {
                    (m, q.add(p[t]))
                }
            }),
        };
        // Iterative post-order over the reference graph (documents may nest deeper than the stack allows).
        const NEW: u8 = 0;
        const OPEN: u8 = 1;
        const DONE: u8 = 2;
        let mut state = vec![NEW; len];
        let mut cost = vec![Cost::default(); len];
        let mut stack = vec![(root, false)];
        for &(t, _) in &instanced {
            stack.push((node(t), false));
        }
        while let Some((n, exiting)) = stack.pop() {
            let i = n.id().get_usize();
            if exiting {
                let mut c = own[i];
                if SHAPES.contains(&n.tag_name().name()) {
                    c = c.add(mk.times(vertices(n))).add(pk);
                }
                for (t, k) in edges(n) {
                    c = c.add(cost[t].times(k));
                }
                over(c)?;
                cost[i] = c;
                state[i] = DONE;
                continue;
            }
            match state[i] {
                DONE => continue,
                OPEN => return Err(bad(format!("{what} has a recursive reference (<{}> refers to itself)", n.tag_name().name()))),
                _ => {}
            }
            state[i] = OPEN;
            stack.push((n, true));
            for (t, _) in edges(n) {
                match state[t] {
                    NEW => stack.push((node(t), false)),
                    OPEN => {
                        return Err(bad(format!(
                            "{what} has a recursive reference (<{}> refers to its own ancestor)",
                            node(t).tag_name().name()
                        )))
                    }
                    _ => {}
                }
            }
        }
        let done = cost[root.id().get_usize()];
        if instanced.is_empty() || prev.as_ref().is_some_and(|p| p[root.id().get_usize()] == done) {
            return Ok(done);
        }
        prev = Some(cost);
    }
    Ok(prev.map(|p| p[root.id().get_usize()]).unwrap_or_default())
}

/// An image in a data: URL inside an SVG logo: PNG or JPEG under the raster logo's checks, or a nested SVG under
/// all of the SVG checks. Anything else is refused (what is not inspected is not rendered).
fn embedded(href: &str, depth: usize, budget: &mut Budget) -> Result<Cost, Failure> {
    let ctx = |f: Failure| Failure { message: format!("an image embedded in the SVG logo: {}", f.message), ..f };
    let url = data_url::DataUrl::process(href).map_err(|_| bad("an image embedded in the SVG logo has a malformed data: URL"))?;
    let (data, _) = url.decode_to_vec().map_err(|_| bad("an image embedded in the SVG logo has malformed base64 data"))?;
    match image::guess_format(&data).ok() {
        Some(fmt @ (ImageFormat::Png | ImageFormat::Jpeg)) => {
            let (w, h) = ImageReader::with_format(Cursor::new(&data), fmt)
                .into_dimensions()
                .map_err(|e| bad(format!("an image embedded in the SVG logo cannot be read: {e}")))?;
            let px = w as u64 * h as u64;
            budget.px_seen = budget.px_seen.saturating_add(px);
            if budget.px_seen > MAX_SVG_PIXELS {
                return Ok(Cost { nodes: 1, px: budget.px_seen });
            }
            if fmt == ImageFormat::Png {
                raster(&data, fmt, "PNG").map_err(ctx)?;
            } else {
                raster(&data, fmt, "JPEG").map_err(ctx)?;
                jpeg_complete(&data).map_err(ctx)?;
            }
            Ok(Cost { nodes: 1, px })
        }
        _ if data.iter().find(|b| !b.is_ascii_whitespace()).is_some_and(|&b| b == b'<' || b == 0xEF) => {
            if depth + 1 > MAX_SVG_NESTING {
                return Err(Failure::limit("logo", format!("the SVG logo nests SVG images more than {MAX_SVG_NESTING} levels deep")));
            }
            svg_doc(&data, depth + 1, budget)
        }
        _ => Err(bad("an image embedded in the SVG logo is not PNG, JPEG or SVG (only these are allowed)")),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    pub(crate) fn png(w: u32, h: u32) -> Vec<u8> {
        let img = image::RgbImage::from_pixel(w, h, image::Rgb([31, 78, 121]));
        let mut out = Vec::new();
        img.write_to(&mut Cursor::new(&mut out), ImageFormat::Png).unwrap();
        out
    }

    #[test]
    fn small_png_is_fine() {
        check(&png(40, 20), LogoType::Png).unwrap();
    }

    #[test]
    fn png_header_claiming_50000_px_is_a_limit() {
        let mut b = png(1, 1);
        // IHDR width/height at bytes 16..24; the CRC is now wrong, but the size check comes first.
        b[16..20].copy_from_slice(&50000u32.to_be_bytes());
        b[20..24].copy_from_slice(&50000u32.to_be_bytes());
        let e = check(&b, LogoType::Png).unwrap_err();
        assert_eq!((e.rule, e.location.as_str()), ("write.limit", "logo"), "{}", e.message);
        assert!(e.message.contains("4096"));
    }

    #[test]
    fn wrong_type_and_oversize() {
        let e = check(&png(4, 4), LogoType::Jpeg).unwrap_err();
        assert_eq!(e.rule, "write.value");
        let e = check(&vec![0u8; MAX_LOGO_BYTES + 1], LogoType::Png).unwrap_err();
        assert_eq!(e.rule, "write.limit");
    }

    #[test]
    fn svg_references() {
        let ok = br##"<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink"><defs><g id="a"/></defs><use xlink:href="#a"/></svg>"##;
        check(ok, LogoType::Svg).unwrap();
        // A data: URL that is not an image we can inspect is refused, not passed on.
        let e = check(&svg_img("image/png", b"AAAA"), LogoType::Svg).unwrap_err();
        assert_eq!((e.rule, e.location.as_str()), ("write.value", "logo"), "{}", e.message);
        for bad in [
            &br#"<svg xmlns="http://www.w3.org/2000/svg"><image href="file:///etc/passwd"/></svg>"#[..],
            br#"<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink"><image xlink:href="http://example.com/x.png"/></svg>"#,
            br#"<svg xmlns="http://www.w3.org/2000/svg"><image href="logo.png"/></svg>"#,
            br#"<svg xmlns="http://www.w3.org/2000/svg"><style>rect { fill: url(https://x.example/a.svg#p) }</style></svg>"#,
            br#"<svg xmlns="http://www.w3.org/2000/svg"><rect style="fill:url('file:///x#y')"/></svg>"#,
        ] {
            let e = check(bad, LogoType::Svg).unwrap_err();
            assert_eq!((e.rule, e.location.as_str()), ("write.value", "logo"), "{}", String::from_utf8_lossy(bad));
        }
    }

    fn b64(b: &[u8]) -> String {
        const A: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        let mut s = String::new();
        for c in b.chunks(3) {
            let n = (c[0] as u32) << 16 | (*c.get(1).unwrap_or(&0) as u32) << 8 | *c.get(2).unwrap_or(&0) as u32;
            for i in 0..4 {
                s.push(if i <= c.len() { A[(n >> (18 - 6 * i) & 63) as usize] as char } else { '=' });
            }
        }
        s
    }

    const SVG: &str = r#"<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="100" height="40">"#;

    fn svg_img(mime: &str, data: &[u8]) -> Vec<u8> {
        format!(r##"{SVG}<defs><image id="im" width="10" height="10" href="data:{mime};base64,{}"/></defs><use xlink:href="#im"/></svg>"##, b64(data)).into_bytes()
    }

    /// An SVG of `n` rects (plus the root).
    fn rects(n: usize) -> String {
        format!("{SVG}{}</svg>", r#"<rect width="1" height="1"/>"#.repeat(n))
    }

    fn limit(svg: &[u8]) -> String {
        let e = check(svg, LogoType::Svg).unwrap_err();
        assert_eq!((e.rule, e.location.as_str()), ("write.limit", "logo"), "{}", e.message);
        e.message
    }

    #[test]
    fn svg_nodes_are_counted_with_their_multiplicity() {
        // 1 000 rects in a nested SVG: 1 002 elements per use. 10 uses fit in 50 000, 60 do not.
        let inner = b64(rects(1000).as_bytes());
        let with_uses = |k: usize| {
            format!(r##"{SVG}<defs><image id="im" width="10" height="10" href="data:image/svg+xml;base64,{inner}"/></defs>{}</svg>"##, r##"<use xlink:href="#im"/>"##.repeat(k)).into_bytes()
        };
        check(&with_uses(10), LogoType::Svg).unwrap();
        assert!(limit(&with_uses(60)).contains("50000"));
        // The same through <use> of a group: 2 levels of 250 -> 62 500 rects.
        let mut s = format!(r#"{SVG}<defs><rect id="r" width="1" height="1"/><g id="g">{}</g></defs>"#, r##"<use xlink:href="#r"/>"##.repeat(250));
        s.push_str(&r##"<use xlink:href="#g"/>"##.repeat(250));
        s.push_str("</svg>");
        limit(s.as_bytes());
        // Text counts its characters.
        limit(format!("{SVG}<text>{}</text></svg>", "x".repeat(60_000)).as_bytes());
    }

    #[test]
    fn embedded_raster_pixels_are_counted_per_use() {
        let p = png(4096, 2048); // 8.4 M px: once fits the 16.8 M px budget, three uses do not
        let one = format!(r##"{SVG}<image width="10" height="10" href="data:image/png;base64,{}"/></svg>"##, b64(&p));
        check(one.as_bytes(), LogoType::Svg).unwrap();
        let three = String::from_utf8(svg_img("image/png", &p)).unwrap().replace("</svg>", r##"<use xlink:href="#im"/><use xlink:href="#im"/></svg>"##);
        assert!(limit(three.as_bytes()).contains("pixels"));
        // A raster over 4096 px in one dimension is the raster logo's limit, also when embedded.
        assert!(limit(&svg_img("image/png", &png(5000, 10))).contains("4096"));
        // Neither PNG nor JPEG nor SVG (here a GIF header): refused.
        let e = check(&svg_img("image/gif", b"GIF89a\x01\x00\x01\x00\x00\x00\x00;"), LogoType::Svg).unwrap_err();
        assert_eq!(e.rule, "write.value");
    }

    #[test]
    fn nested_svgs_get_every_check() {
        let ext = br#"<svg xmlns="http://www.w3.org/2000/svg"><image href="file:///etc/passwd"/></svg>"#;
        let e = check(&svg_img("image/svg+xml", ext), LogoType::Svg).unwrap_err();
        assert_eq!(e.rule, "write.value");
        assert!(e.message.contains("file:///etc/passwd") && e.message.contains("embedded"), "{}", e.message);
        // Four levels of SVG in SVG: refused.
        let mut s = rects(1).into_bytes();
        for _ in 0..4 {
            s = svg_img("image/svg+xml", &s);
        }
        assert!(limit(&s).contains("levels"));
    }

    #[test]
    fn recursion_markers_and_patterns() {
        // <use> of its own ancestor: usvg skips it (draws nothing), so it costs nothing.
        check(format!(r##"{SVG}<g id="g"><use xlink:href="#g"/></g></svg>"##).as_bytes(), LogoType::Svg).unwrap();
        // Two groups using each other: refused.
        let e = check(format!(r##"{SVG}<defs><g id="a"><use xlink:href="#b"/></g><g id="b"><use xlink:href="#a"/></g></defs><use xlink:href="#a"/></svg>"##).as_bytes(), LogoType::Svg).unwrap_err();
        assert_eq!(e.rule, "write.value");
        assert!(e.message.contains("recursive"), "{}", e.message);
        // A style sheet clipping every rect with a clipPath that holds a rect: not a recursion.
        check(format!(r##"{SVG}<style>rect {{ clip-path: url(#c) }}</style><clipPath id="c"><rect width="5" height="5"/></clipPath><rect width="9" height="9"/></svg>"##).as_bytes(), LogoType::Svg).unwrap();
        // An arrowhead marker on a short line: fine.
        check(format!(r##"{SVG}<marker id="a" markerWidth="4" markerHeight="4"><path d="M0 0 L4 2 L0 4 z"/></marker><path d="M0 0 L50 0" stroke="black" marker-end="url(#a)"/></svg>"##).as_bytes(), LogoType::Svg).unwrap();
        // Markers nest: m1 holds a 100-vertex path carrying m2, which holds 100 rects; a 100-vertex path carrying
        // m1 draws about 100 x 100 x 100 elements. Without the nesting it would look like 100 x 100.
        let path = |m: &str| format!(r#"<path d="M0 0{}" stroke="black" marker-mid="url(#{m})"/>"#, " l1 0".repeat(98));
        let nested = format!(
            r#"{SVG}<marker id="m2">{}</marker><marker id="m1">{}</marker>{}</svg>"#,
            r#"<rect width="1" height="1"/>"#.repeat(100),
            path("m2"),
            path("m1")
        );
        limit(nested.as_bytes());
        // More than 8 markers/patterns: refused.
        limit(format!("{SVG}{}</svg>", r#"<pattern id="p"/>"#.repeat(9)).as_bytes());
    }

}
