//! The bundled fonts (ADR 0007 decision 6) and the glyph pre-check.
//!
//! Noto Sans Regular + Bold, Noto Sans Arabic, Noto Emoji (monochrome) are parsed once. Noto Sans CJK SC is stored
//! zstd-compressed and decoded once, lazily, only when the pre-check meets a character the other fonts lack, so a
//! German invoice never pays for it. No system font is ever loaded.

use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::OnceLock;

use typst::foundations::Bytes;
use typst::text::Font;

use crate::Failure;

static NOTO_SANS_REGULAR: &[u8] = include_bytes!("../fonts/NotoSans-Regular.ttf");
static NOTO_SANS_BOLD: &[u8] = include_bytes!("../fonts/NotoSans-Bold.ttf");
static NOTO_SANS_ARABIC: &[u8] = include_bytes!("../fonts/NotoSansArabic-Regular.ttf");
static NOTO_EMOJI: &[u8] = include_bytes!("../fonts/NotoEmoji-wght.ttf");
static NOTO_CJK_ZST: &[u8] = include_bytes!("../fonts/NotoSansCJKsc-Regular.otf.zst");

/// SHA-256 of the decompressed CJK font (fonts/SOURCES.md).
pub const CJK_SHA256: &str = "2c76254f6fc379fddfce0a7e84fb5385bb135d3e399294f6eeb6680d0365b74b";

static BASE: OnceLock<Vec<Font>> = OnceLock::new();
static CJK: OnceLock<Vec<Font>> = OnceLock::new();
static CJK_DECODED: AtomicBool = AtomicBool::new(false);

/// Raw bytes of the base fonts (also sent to the render helper).
pub fn base_files() -> [&'static [u8]; 4] {
    [NOTO_SANS_REGULAR, NOTO_SANS_BOLD, NOTO_SANS_ARABIC, NOTO_EMOJI]
}

/// Noto Sans R/B, Arabic, Emoji.
pub fn base() -> &'static [Font] {
    BASE.get_or_init(|| base_files().iter().flat_map(|d| Font::iter(Bytes::new(*d))).collect())
}

/// Decompresses the CJK font (once per process).
pub fn cjk_bytes() -> &'static [u8] {
    static RAW: OnceLock<Vec<u8>> = OnceLock::new();
    RAW.get_or_init(|| {
        use std::io::Read;
        let mut out = Vec::with_capacity(16_437_364);
        let mut dec = ruzstd::decoding::StreamingDecoder::new(NOTO_CJK_ZST).expect("bundled CJK font is zstd");
        dec.read_to_end(&mut out).expect("bundled CJK font decompresses");
        CJK_DECODED.store(true, Ordering::SeqCst);
        out
    })
}

/// Noto Sans CJK SC.
pub fn cjk() -> &'static [Font] {
    CJK.get_or_init(|| Font::iter(Bytes::new(cjk_bytes())).collect())
}

/// Whether this process has decoded the CJK font (for the test that German invoices never do).
pub fn cjk_decoded() -> bool {
    CJK_DECODED.load(Ordering::SeqCst)
}

/// The fonts of a render, in fallback order.
pub fn world_fonts(with_cjk: bool) -> Vec<Font> {
    let mut v = base().to_vec();
    if with_cjk {
        v.extend(cjk().iter().cloned());
    }
    v
}

/// Family names in fallback order, for the template's `text(font: ...)`.
pub fn families(with_cjk: bool) -> Vec<String> {
    let mut out: Vec<String> = Vec::new();
    for f in world_fonts_for_names(with_cjk) {
        let fam = f.info().family.to_string();
        if !out.contains(&fam) {
            out.push(fam);
        }
    }
    out
}

fn world_fonts_for_names(with_cjk: bool) -> Vec<Font> {
    if with_cjk {
        world_fonts(true)
    } else {
        base().to_vec()
    }
}

/// Characters that need no glyph: whitespace, controls, zero-width and bidi marks, variation selectors.
fn ignorable(c: char) -> bool {
    c.is_whitespace()
        || c.is_control()
        || matches!(c, '\u{200B}'..='\u{200F}' | '\u{2060}' | '\u{FEFF}' | '\u{FE00}'..='\u{FE0F}' | '\u{202A}'..='\u{202E}'
            | '\u{2066}'..='\u{2069}')
}

fn covered(fonts: &[Font], c: char) -> bool {
    fonts.iter().any(|f| f.info().coverage.contains(c as u32))
}

/// Result of the pre-check: which fonts the render needs.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Need {
    pub cjk: bool,
}

/// The first character of `s` that no bundled font covers. Decodes the CJK font only for characters the base
/// fonts lack. Returns `Err(c)` for an uncovered char; `Ok(true)` when CJK is needed.
fn scan(s: &str) -> Result<bool, char> {
    let mut need_cjk = false;
    for c in s.chars() {
        if c.is_ascii() || ignorable(c) || covered(base(), c) {
            continue;
        }
        if covered(cjk(), c) {
            need_cjk = true;
        } else {
            return Err(c);
        }
    }
    Ok(need_cjk)
}

/// Checks every invoice string on the page against the bundled fonts (ADR 0007 decision 6). An uncovered character
/// is `write.value` naming the model path and the code point; never a .notdef box.
pub fn precheck(sources: &[(String, String)]) -> Result<Need, Failure> {
    let mut need = Need { cjk: false };
    for (path, text) in sources {
        match scan(text) {
            Ok(c) => need.cjk |= c,
            Err(c) => {
                return Err(Failure::value(
                    path,
                    format!(
                        "{path} contains U+{:04X} '{c}', which none of the bundled fonts (Noto Sans, Noto Sans Arabic, \
                         Noto Emoji, Noto Sans CJK SC) can display; remove or transliterate it",
                        c as u32
                    ),
                ))
            }
        }
    }
    Ok(need)
}

/// The first character of an own template's source that no bundled font covers, with its 1-based line. Typst drops
/// such text silently when the template's font family is not bundled, so it is refused up front.
pub fn first_uncovered(s: &str) -> Option<(char, usize)> {
    for (i, line) in s.lines().enumerate() {
        if let Err(c) = scan(line) {
            return Some((c, i + 1));
        }
    }
    None
}

/// Whether a template source uses characters only the CJK font has (own templates: send that font to the helper).
pub fn needs_cjk(s: &str) -> bool {
    s.chars().any(|c| !c.is_ascii() && !ignorable(c) && !covered(base(), c) && covered(cjk(), c))
}

#[cfg(test)]
mod tests {
    use super::*;
    use sha2::{Digest, Sha256};

    fn src(path: &str, s: &str) -> Vec<(String, String)> {
        vec![(path.to_string(), s.to_string())]
    }

    #[test]
    fn latin_greek_cyrillic_arabic_emoji_are_covered_without_cjk() {
        for s in ["Müller GmbH – Straße 5 €", "Ελληνική Εταιρεία / ООО «Ромашка»", "شركة", "Café ☕ 🍕", "1\u{202F}440,00\u{a0}%"] {
            assert_eq!(precheck(&src("buyer.name", s)).unwrap(), Need { cjk: false }, "{s}");
        }
    }

    #[test]
    fn cjk_needs_the_cjk_font() {
        assert_eq!(precheck(&src("buyer.name", "株式会社テスト 한국어")).unwrap(), Need { cjk: true });
    }

    #[test]
    fn hebrew_is_named_with_path_and_code_point() {
        let e = precheck(&[("seller.name".into(), "ok".into()), ("buyer.name".into(), "אבג".into())]).unwrap_err();
        assert_eq!(e.rule, "write.value");
        assert_eq!(e.location, "buyer.name");
        assert!(e.message.contains("U+05D0"), "{}", e.message);
    }

    #[test]
    fn decoded_cjk_font_matches_the_recorded_hash() {
        let h = Sha256::digest(cjk_bytes());
        let hex: String = h.iter().map(|b| format!("{b:02x}")).collect();
        assert_eq!(hex, CJK_SHA256);
        assert_eq!(families(true), ["Noto Sans", "Noto Sans Arabic", "Noto Emoji", "Noto Sans CJK SC"]);
    }

    #[test]
    fn every_label_is_covered_by_the_base_fonts() {
        use crate::fmt::Lang;
        use crate::options::Profile;
        use crate::view::{build, ViewOptions};
        // A full invoice so every label appears; walk every string of the resulting view.
        let inv: serde_json::Value =
            serde_json::from_str(include_str!("../tests/data/full.json")).expect("full.json");
        for lang in [Lang::De, Lang::En, Lang::Fr] {
            let o = ViewOptions { lang, profile: Profile::Xrechnung, accent: None, footer: None, logo_path: None };
            let v = build(&inv, &o);
            let mut all = Vec::new();
            fn walk(v: &serde_json::Value, out: &mut Vec<(String, String)>) {
                match v {
                    serde_json::Value::String(s) => out.push(("view".into(), s.clone())),
                    serde_json::Value::Array(a) => a.iter().for_each(|x| walk(x, out)),
                    serde_json::Value::Object(m) => m.values().for_each(|x| walk(x, out)),
                    _ => {}
                }
            }
            walk(&v.json, &mut all);
            assert_eq!(precheck(&all).unwrap(), Need { cjk: false });
        }
    }
}
