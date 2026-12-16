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

/// An SVG may only reference itself (`#id`) or inline data (`data:`). Anything else (file://, http(s)://, relative
/// paths) is refused rather than resolved.
fn svg(bytes: &[u8]) -> Result<(), Failure> {
    let text = std::str::from_utf8(bytes).map_err(|_| bad("the SVG logo is not UTF-8 text (compressed .svgz is not supported)"))?;
    let doc = roxmltree::Document::parse_with_options(
        text,
        roxmltree::ParsingOptions { allow_dtd: true, nodes_limit: 1_000_000, ..Default::default() },
    )
    .map_err(|e| bad(format!("the SVG logo is not well-formed XML: {e}")))?;
    if doc.root_element().tag_name().name() != "svg" {
        return Err(bad("the SVG logo has no <svg> root element"));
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
    for n in doc.descendants() {
        if n.is_element() {
            for a in n.attributes() {
                let name = a.name();
                if (name == "href" || name == "src") && external(a.value()) {
                    return Err(bad(format!(
                        "the SVG logo references {:?} (in <{} {}>); only #fragment and data: references are allowed",
                        a.value(),
                        n.tag_name().name(),
                        name
                    )));
                }
                if css_external(a.value()) {
                    return Err(bad(format!("the SVG logo references an external resource in its {name} attribute")));
                }
            }
        }
        if n.is_text() && n.parent_element().is_some_and(|p| p.tag_name().name() == "style") && css_external(n.text().unwrap_or("")) {
            return Err(bad("the SVG logo references an external resource in a <style> element"));
        }
    }
    Ok(())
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
        let ok = br##"<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink"><defs><g id="a"/></defs><use xlink:href="#a"/><image href="data:image/png;base64,AAAA"/></svg>"##;
        check(ok, LogoType::Svg).unwrap();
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
}
