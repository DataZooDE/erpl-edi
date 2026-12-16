//! The CJK font is decoded only when an invoice needs it (ADR 0007 decision 6). Own test binary: the decode state is
//! per process.

mod common;

use common::*;
use serde_json::json;

#[test]
fn german_invoices_never_decode_the_cjk_font() {
    assert!(!erpl_edi_rs::fonts::cjk_decoded());
    let pdf = render(&xml_for("en16931"), &json("full.json"), "{}");
    let mut inv = json("01.01a-INVOICE_uncefact.json");
    inv["buyer"]["name"] = json!("Ελληνική شركة ☕");
    render(&xml_for("en16931"), &inv, r#"{"language":"fr"}"#);
    assert!(!erpl_edi_rs::fonts::cjk_decoded(), "a render without CJK text decoded the CJK font");

    inv["buyer"]["name"] = json!("株式会社テスト");
    let t0 = std::time::Instant::now();
    render(&xml_for("en16931"), &inv, "{}");
    eprintln!("first CJK render (includes the one-time decode): {:?}", t0.elapsed());
    assert!(erpl_edi_rs::fonts::cjk_decoded());
    // The German PDF does not change once the CJK font is loaded (the font book differs, the output must not).
    assert!(render(&xml_for("en16931"), &json("full.json"), "{}") == pdf);
}
