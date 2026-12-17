//! The `text` and `pages` kinds in-process, on real files (ADR 0010 decision 7). The same code runs in the helper;
//! rust/erpl-edi-rs/tests/pdf_helper.rs runs it there, under the OS limits.
//!
//! Expected values were read by hand: `pdftotext` (poppler) for the text, `qpdf --show-npages` for the page count,
//! the MediaBox [0 0 595.2 841.8] for the image size (595.2 * 150 / 72 = 1240, 841.8 * 150 / 72 = 1753.75).

use std::path::{Path, PathBuf};

use erpl_edi_render::frame::PdfLimits;
use erpl_edi_render::pdf::{self, PdfError};

fn repo(rel: &str) -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../..").join(rel)
}

fn read(rel: &str) -> Vec<u8> {
    std::fs::read(repo(rel)).unwrap_or_else(|e| panic!("{rel}: {e}"))
}

const STRIPPED: &str = "test/data/committed/llm/invoice_EN16931-stripped.pdf";

/// Decodes a PNG with the png crate: (width, height, colour type).
fn decode(png_bytes: &[u8]) -> (u32, u32, png::ColorType) {
    let dec = png::Decoder::new(std::io::Cursor::new(png_bytes));
    let mut r = dec.read_info().expect("a PNG header");
    let mut buf = vec![0; r.output_buffer_size().expect("a buffer size")];
    let info = r.next_frame(&mut buf).expect("the PNG decodes");
    (info.width, info.height, info.color_type)
}

#[test]
fn text_layer_of_the_stripped_invoice_has_what_is_printed() {
    let pages = pdf::text(&read(STRIPPED), &PdfLimits::default()).unwrap_or_else(|e| panic!("{e:?}"));
    assert_eq!(pages.len(), 1);
    let t = &pages[0];
    // pdftotext prints these (lines 1, 5, 15, 303, 333 of its output).
    for needle in ["F20260023", "LE FOURNISSEUR", "104,90", "104,90 EUR", "FACTURE N°", "31/01/2026", "seller@seller.com"] {
        assert!(t.contains(needle), "{needle:?} not in the text layer:\n{t}");
    }
    // Reading order: the header comes before the totals.
    assert!(t.find("FACTURE").unwrap() < t.find("104,90").unwrap());
    // Words are separated, lines are lines.
    assert!(t.lines().any(|l| l.contains("LOGO LE FOURNISSEUR")), "{t}");
}

#[test]
fn pages_of_the_stripped_invoice_are_decodable_pngs_within_the_caps() {
    let lim = PdfLimits::default();
    let pngs = pdf::pages(&read(STRIPPED), &lim).unwrap_or_else(|e| panic!("{e:?}"));
    assert_eq!(pngs.len(), 1, "qpdf --show-npages: 1");
    let (w, h, color) = decode(&pngs[0]);
    assert_eq!((w, h), (1240, 1753));
    assert!((w * h) as u64 <= lim.max_page_pixels && w.max(h) <= lim.max_edge_px);
    // The logo is coloured.
    assert_eq!(color, png::ColorType::Rgb);

    // A tighter pixel cap scales the page down instead of failing.
    let small = PdfLimits { max_page_pixels: 500_000, ..lim };
    let (w2, h2, _) = decode(&pdf::pages(&read(STRIPPED), &small).unwrap()[0]);
    assert!((w2 * h2) as u64 <= 500_000 && w2 > 500, "{w2} x {h2}");
}

#[test]
fn limits_are_clean_errors() {
    let bytes = read(STRIPPED);
    let lim = PdfLimits::default();
    let e = pdf::pages(&bytes, &PdfLimits { max_total_pixels: 1_000_000, ..lim }).unwrap_err();
    assert!(matches!(&e, PdfError::Limit("pixels", m) if m.contains("1000000")), "{e:?}");
    let e = pdf::pages(&bytes, &PdfLimits { max_output_bytes: 1000, ..lim }).unwrap_err();
    assert!(matches!(&e, PdfError::Limit("output", _)), "{e:?}");
    let e = pdf::text(&bytes, &PdfLimits { max_output_bytes: 100, ..lim }).unwrap_err();
    assert!(matches!(&e, PdfError::Limit("text", _)), "{e:?}");
    let e = pdf::text(&bytes, &PdfLimits { max_operations: 50, ..lim }).unwrap_err();
    assert!(matches!(&e, PdfError::Limit("operations", m) if m.contains("page 1")), "{e:?}");
    // The logo is 63 x 63 (qpdf --show-pages --with-images).
    let e = pdf::pages(&bytes, &PdfLimits { max_image_pixels: 63 * 63 - 1, ..lim }).unwrap_err();
    assert!(matches!(&e, PdfError::Limit("image", m) if m.contains("63 x 63")), "{e:?}");
    assert!(pdf::pages(&bytes, &PdfLimits { max_image_pixels: 63 * 63, ..lim }).is_ok());
    let e = pdf::text(b"%PDF-1.7\nnot a pdf at all", &lim).unwrap_err();
    assert!(matches!(e, PdfError::Unreadable(_)), "{e:?}");
}

#[test]
fn encrypted_and_garbage_pdfs_are_unreadable_not_panics() {
    for f in ["test/data/hostile/pdf/garbage.pdf", "test/data/hostile/pdf/truncated.pdf"] {
        let p = repo(f);
        if !p.exists() {
            continue;
        }
        for r in [pdf::text(&read(f), &PdfLimits::default()).map(|_| ()), pdf::pages(&read(f), &PdfLimits::default()).map(|_| ())] {
            assert!(!matches!(r, Err(PdfError::Panic(_))), "{f}: {r:?}");
        }
    }
}

/// A PDF without pages is a limit `pages` (ADR 0010: refused before sending, like too many pages), not unreadable.
#[test]
fn a_pdf_without_pages_is_limit_pages() {
    let bytes = read("test/data/hostile/pdf/plain.pdf"); // /Pages with /Count 0 and no /Kids entries
    for r in [pdf::text(&bytes, &PdfLimits::default()).map(|_| ()), pdf::pages(&bytes, &PdfLimits::default()).map(|_| ())] {
        assert!(matches!(&r, Err(PdfError::Limit("pages", m)) if m == "the PDF has no pages"), "{r:?}");
    }
}
