//! The bundled template end to end through the C ABI: samples in every profile, the visible page (pdftotext),
//! the attachment (pdfdetach), languages, credit notes, hostile strings, logos, limits, reproducibility, panics.

mod common;

use common::*;
use serde_json::{json, Value};

#[test]
fn abi_version_is_3_and_matches_the_header() {
    assert_eq!(erpl_edi_rs::erpl_edi_rs_abi_version(), 3);
    let h = std::fs::read_to_string(std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../include/erpl_edi_rs.h")).unwrap();
    assert!(h.contains("#define ERPL_EDI_RS_ABI 3u"), "include/erpl_edi_rs.h has another ABI version");
}

/// Expected page text of a sample, written from the sample JSON by hand (independent of the view code).
struct Expect {
    file: &'static str,
    number: &'static str,
    date_de: &'static str,
    seller: &'static str,
    buyer: &'static str,
    lines: &'static [&'static str],
    vat: &'static [&'static str],
    payable_de: &'static str,
}

const SAMPLES: [Expect; 3] = [
    Expect {
        file: "01.01a-INVOICE_uncefact.json",
        number: "123456XX",
        date_de: "04.04.2016",
        seller: "[Seller name]",
        buyer: "[Buyer name]",
        lines: &["Zeitschrift [...]", "Porto + Versandkosten"],
        vat: &["7 % Normalsatz", "314,86 EUR", "22,04 EUR"],
        payable_de: "336,90 EUR",
    },
    Expect {
        file: "01.17a-INVOICE_ubl.json",
        number: "123456XX",
        date_de: "04.04.2016",
        seller: "[Seller name]",
        buyer: "[Buyer name]",
        lines: &["Zeitschrift [...]", "Porto + Versandkosten"],
        vat: &["7 % Normalsatz", "314,86 EUR", "22,04 EUR"],
        payable_de: "336,91 EUR",
    },
    Expect {
        file: "03.01a-INVOICE_uncefact.json",
        number: "123456789",
        date_de: "28.02.2019",
        seller: "[Seller name]",
        buyer: "[Buyer name]",
        lines: &["Arbeitspreis Strom", "Grundpreis Strom", "Grundpreis Wasser"],
        vat: &["19 % Normalsatz", "578,89 EUR", "109,99 EUR", "7 % Normalsatz", "108,39 EUR", "7,59 EUR"],
        payable_de: "-225,14 EUR",
    },
];

#[test]
fn samples_render_in_every_profile_with_page_text_and_attachment() {
    for s in &SAMPLES {
        let inv = json(s.file);
        for profile in PROFILES {
            let xml = xml_for(profile);
            let pdf = render(&xml, &inv, &format!(r#"{{"profile":"{profile}"}}"#));
            let name = format!("{}-{profile}.pdf", s.file);
            let ctx = name.as_str();
            let t = text(&pdf, ctx, None);
            for needle in [s.number, s.date_de, s.seller, s.buyer, s.payable_de].iter().chain(s.lines).chain(s.vat) {
                assert_has(&t, needle, ctx);
            }
            assert_has(&t, "Zahlbetrag", ctx);
            let att = attachments(&pdf, ctx);
            assert_eq!(att.len(), 1, "{ctx}: exactly one attachment");
            let want = if profile == "xrechnung" { "xrechnung.xml" } else { "factur-x.xml" };
            assert_eq!(att[0].0, want, "{ctx}");
            assert!(att[0].1 == xml, "{ctx}: attachment differs from the input XML");
        }
    }
}

#[test]
fn large_sample_spans_pages_with_repeated_header_and_page_numbers() {
    let inv = json("03.01a-INVOICE_uncefact.json");
    let pdf = render(&xml_for("xrechnung"), &inv, r#"{"profile":"xrechnung"}"#);
    let n = pages(&pdf, "0301a.pdf");
    assert!(n > 1, "03.01a should need more than one page, got {n}");
    let last = text(&pdf, "0301a.pdf", Some(n));
    assert_has(&last, &format!("Seite {n} von {n}"), "last page");
    let first = text(&pdf, "0301a.pdf", Some(1));
    assert_has(&first, &format!("Seite 1 von {n}"), "first page");
    let all = text(&pdf, "0301a.pdf", None);
    assert_has(&all, "3.4", "last line id");
    assert_has(&all, "Leitweg-ID 90000000-03083-72", "xrechnung buyer reference");
    assert_has(&all, "01.05.2018 – 31.01.2019", "service period");
    assert_has(&all, "01_15_Anhang_01.pdf", "attachment name listed");
    assert!(!all.contains("PDF-1.5"), "attachment content must not be printed");
}

#[test]
fn many_lines_spill_onto_further_pages_and_the_last_line_appears() {
    let mut inv = json("01.01a-INVOICE_uncefact.json");
    let line = inv["lines"][1].clone();
    let lines: Vec<Value> = (1..=120)
        .map(|i| {
            let mut l = line.clone();
            l["id"] = json!(i.to_string());
            l["item"]["name"] = json!(format!("Position Nummer {i}"));
            l
        })
        .collect();
    inv["lines"] = json!(lines);
    let pdf = render(&xml_for("en16931"), &inv, "{}");
    let n = pages(&pdf, "many.pdf");
    assert!(n >= 3, "{n} pages");
    assert_has(&text(&pdf, "many.pdf", Some(n)), "Position Nummer 120", "last line on the last page");
    assert_has(&text(&pdf, "many.pdf", Some(2)), "Einzelpreis", "header on page 2");
}

#[test]
fn full_invoice_shows_every_section_in_german() {
    let pdf = render(&xml_for("xrechnung"), &json("full.json"), r#"{"profile":"xrechnung","language":"de"}"#);
    let t = text(&pdf, "full-de.pdf", None);
    for needle in [
        "Rechnung RE-2026-0412",
        "Rechnungsdatum 15.12.2026",
        "Fälligkeitsdatum 14.01.2027",
        "Leistungszeitraum 01.11.2026 – 30.11.2026",
        "Lieferdatum 28.11.2026",
        "Leitweg-ID 04011000-12345-34",
        "Bestellnummer PO-88213",
        "Vertragsnummer V-2026-7",
        "Bezug auf Rechnung RE-2026-0300 vom 01.10.2026",
        "Kundennummer K-10442",
        "Müller Maschinenbau AG",
        "1010 Wien",
        "AT",
        "Lieferanschrift",
        "Beratung Softwarearchitektur",
        "davon Workshop vor Ort",
        "Art.-Nr. BER-01",
        "Nachlass: Mengenrabatt: -25,00",
        "1.440,00",
        "Nachlass: Treuerabatt",
        "Zuschlag: Verpackung",
        "Summe Positionen 2.812,00 EUR",
        "Summe Nachlässe -50,00 EUR",
        "Summe Zuschläge 25,00 EUR",
        "Gesamtbetrag netto 2.787,00 EUR",
        "Umsatzsteuer in CHF 450,10 CHF",
        "Gesamtbetrag brutto 3.268,49 EUR",
        "Bereits gezahlt -1.000,00 EUR",
        "Rundungsbetrag 0,01 EUR",
        "Zahlbetrag 2.268,50 EUR",
        "SEPA-Überweisung",
        "DE89 3704 0044 0532 0130 00",
        "COBADEFFXXX",
        "Mandatsreferenz M-77",
        "Lieferung frei Haus.",
        "Steuervertreter: Steuer Vertreter GmbH",
        "Stundenzettel.pdf",
        "USt-IdNr. DE123456789",
        "Steuernr. 27/123/45678",
        "Register: HRB 123456",
        "Seite 1 von",
    ] {
        assert_has(&t, needle, "full de");
    }
    let flow = text_flow(&pdf, "full-de.pdf");
    assert_has(&flow, "Befreiungsgrund: Steuerfrei nach § 4 Nr. 21 UStG (VATEX", "exemption reason");
}

#[test]
fn sub_lines_are_indented() {
    // The x position of the sub-line's text must be right of its parent's (pdftotext -bbox gives word boxes).
    let pdf = render(&xml_for("en16931"), &json("full.json"), "{}");
    let p = write_pdf("indent.pdf", &pdf);
    let out = std::process::Command::new(tool("pdftotext")).args(["-bbox"]).arg(&p).arg("-").output().unwrap();
    let html = String::from_utf8_lossy(&out.stdout);
    let x_of = |word: &str| -> f64 {
        let line = html.lines().find(|l| l.ends_with(&format!(">{word}</word>"))).unwrap_or_else(|| panic!("{word}"));
        let i = line.find("xMin=\"").unwrap() + 6;
        line[i..].split('"').next().unwrap().parse().unwrap()
    };
    let parent = x_of("Beratung");
    let child = x_of("davon");
    assert!(child > parent + 5.0, "sub-line at x={child}, parent at x={parent}");
}

#[test]
fn languages_labels_and_number_formats() {
    let inv = json("full.json");
    let xml = xml_for("en16931");
    let de = text(&render(&xml, &inv, r#"{"language":"de"}"#), "lang-de.pdf", None);
    let en = text(&render(&xml, &inv, r#"{"language":"en"}"#), "lang-en.pdf", None);
    let fr = text(&render(&xml, &inv, r#"{"language":"fr"}"#), "lang-fr.pdf", None);
    for (t, needles) in [
        (&de, &["Rechnungsdatum 15.12.2026", "Zahlbetrag 2.268,50 EUR", "Käuferreferenz 04011000-12345-34", "Leistungszeitraum 01.11.2026 – 30.11.2026", "Einzelpreis"][..]),
        (&en, &["Invoice date 15 Dec 2026", "Amount due 2,268.50 EUR", "Buyer reference 04011000-12345-34", "Service period 1 Nov 2026 – 30 Nov 2026", "Invoice RE-2026-0412", "Unit price", "Page 1 of"][..]),
        (&fr, &["Date de facture 15/12/2026", "Montant à payer 2 268,50 EUR", "Référence acheteur 04011000-12345-34", "Période de prestation 01/11/2026 – 30/11/2026", "Facture RE-2026-0412", "Prix unitaire", "Page 1 sur"][..]),
    ] {
        for n in needles {
            assert_has(t, n, "language");
        }
    }
    // French groups thousands with U+202F (fmt::tests); pdftotext reports it as a plain space.
}

#[test]
fn credit_note_title_in_three_languages() {
    let mut inv = json("full.json");
    inv["type_code"] = json!("381");
    for (lang, title) in [("de", "Gutschrift RE-2026-0412"), ("en", "Credit note RE-2026-0412"), ("fr", "Avoir RE-2026-0412")] {
        let t = text(&render(&xml_for("en16931"), &inv, &format!(r#"{{"language":"{lang}"}}"#)), "cn.pdf", None);
        assert_has(&t, title, lang);
    }
}

#[test]
fn markup_like_strings_print_literally() {
    let mut inv = json("01.01a-INVOICE_uncefact.json");
    inv["buyer"]["name"] = json!("#import \"x\": *");
    inv["lines"][0]["id"] = json!("1");
    inv["lines"][1]["id"] = json!("2");
    inv["lines"][0]["item"]["name"] = json!("*bold* _it_ $x^2$ `raw`");
    inv["lines"][1]["item"]["name"] = json!("#eval(\"1+1\") <lbl> @ref \\ [x] // c");
    inv["notes"] = json!([{"text": "#set text(fill: red) = Heading"}]);
    let pdf = render(&xml_for("en16931"), &inv, "{}");
    let t = text(&pdf, "markup.pdf", None);
    assert_has(&t, "#import \"x\": *", "buyer name");
    assert_has(&t, "*bold* _it_ $x^2$ `raw`", "line 1 name");
    assert_has(&t, "#eval(\"1+1\") <lbl> @ref \\ [x] // c", "line 2 name");
    assert_has(&t, "#set text(fill: red) = Heading", "note");
}

#[test]
fn dropped_paths_are_not_shown() {
    let inv = json("full.json");
    let opts = r#"{"dropped":["buyer.address.lines[2]","lines[3]","purchase_order_reference","notes[1]"]}"#;
    let t = text(&render(&xml_for("en16931"), &inv, opts), "dropped.pdf", None);
    for gone in ["Halle 3", "Entwicklung Schnittstelle", "PO-88213", "Lieferung frei Haus."] {
        assert!(!squash(&t).contains(gone), "{gone} should be dropped");
    }
    for kept in ["Nebenweg 2", "Fachbuch", "Es gelten unsere AGB."] {
        assert_has(&t, kept, "kept");
    }
}

#[test]
fn options_accent_footer_and_usage_errors() {
    let inv = json("full.json");
    let xml = xml_for("en16931");
    let t = text(&render(&xml, &inv, r##"{"accent":"#1F4E79","footer":"Muster GmbH · HRB 1234"}"##), "opt.pdf", None);
    assert_has(&t, "Muster GmbH · HRB 1234", "footer");
    for (opts, needle) in [
        (r#"{"profile":"basic"}"#, "unknown profile"),
        (r#"{"language":"es"}"#, "unknown language"),
        (r#"{"accent":"blue"}"#, "#RRGGBB"),
        (r#"{"colour":"x"}"#, "unknown option"),
        (r#"{"dropped":[1]}"#, "dropped"),
    ] {
        let e = render_err(&xml, &inv, opts);
        assert_eq!((e.status, e.rule.as_str()), (2, "write.usage"), "{opts}");
        assert!(e.message.contains(needle), "{opts}: {}", e.message);
    }
    // Violations of the C++ -> Rust contract are bugs (write.internal), not the user's options (N5).
    let internal = |xml: &[u8], opts: &str, logo: &[u8], needle: &str| {
        let e = call(xml, inv.to_string().as_bytes(), opts, b"", logo).unwrap_err();
        assert_eq!((e.status, e.rule.as_str()), (3, "write.internal"), "{needle}: {e:?}");
        assert!(e.message.contains(needle), "{needle}: {}", e.message);
    };
    internal(&xml, "{}", b"\x89PNG", "logo_type");
    internal(b"", "{}", b"", "xml is empty");
    internal(b"\xff\xfe<x/>", "{}", b"", "not UTF-8");
    internal(&xml, r#"{"dropped":["lines[0]"]}"#, b"", "lines[0]");
    // An own template without a helper directory (the C++ side always passes one): write.template.
    let e = call(&xml, inv.to_string().as_bytes(), "{}", b"#[x]", b"").unwrap_err();
    assert_eq!((e.status, e.rule.as_str(), e.location.as_str()), (1, "write.template", "template"), "{e:?}");
    assert!(e.message.contains("no helper directory") && e.message.contains("SET erpl_edi_helper_dir"), "{e:?}");
    // A relative helper_dir: write.usage naming the setting.
    let e = call(&xml, inv.to_string().as_bytes(), r#"{"helper_dir":"rel/dir"}"#, b"#[x]", b"").unwrap_err();
    assert_eq!((e.status, e.rule.as_str()), (2, "write.usage"), "{e:?}");
    assert!(e.message.contains("absolute") && e.message.contains("SET erpl_edi_helper_dir"), "{e:?}");
}

#[test]
fn hebrew_is_refused_naming_field_and_code_point() {
    let mut inv = json("01.01a-INVOICE_uncefact.json");
    inv["buyer"]["name"] = json!("אבג בע\"מ");
    let e = render_err(&xml_for("en16931"), &inv, "{}");
    assert_eq!((e.status, e.rule.as_str(), e.location.as_str()), (1, "write.value", "buyer.name"));
    assert!(e.message.contains("U+05D0"), "{}", e.message);
    let mut inv = json("01.01a-INVOICE_uncefact.json");
    inv["lines"][1]["item"]["name"] = json!("Thai บ");
    let e = render_err(&xml_for("en16931"), &inv, "{}");
    assert_eq!(e.location, "lines[2].item.name");
    assert!(e.message.contains("U+0E1A"), "{}", e.message);
}

#[test]
fn cjk_arabic_and_emoji_render() {
    let mut inv = json("01.01a-INVOICE_uncefact.json");
    inv["buyer"]["name"] = json!("株式会社テスト");
    inv["lines"][0]["item"]["name"] = json!("شركة");
    inv["lines"][1]["item"]["name"] = json!("Café ☕ 🍕 한국어");
    let pdf = render(&xml_for("en16931"), &inv, "{}");
    let t = text(&pdf, "scripts.pdf", None);
    assert_has(&t, "株式会社テスト", "cjk");
    assert_has(&t, "Café ☕ 🍕 한국어", "emoji + hangul");
}

#[test]
fn same_input_gives_the_same_bytes() {
    let inv = json("full.json");
    let xml = xml_for("en16931");
    let a = render(&xml, &inv, r#"{"language":"fr"}"#);
    let b = render(&xml, &inv, r#"{"language":"fr"}"#);
    assert!(a == b, "two renders differ");
    // Another XML changes the document id.
    let c = render(&xml_for("extended"), &inv, r#"{"language":"fr","profile":"extended"}"#);
    assert!(a != c);
    // The creation date is the issue date.
    let s = String::from_utf8_lossy(&a);
    assert!(s.contains("D:20261215000000"), "creation date from the issue date");
}

#[test]
fn panic_inside_becomes_internal_and_the_process_survives() {
    let inv = json("full.json");
    let e = render_err(&xml_for("en16931"), &inv, r#"{"test_panic":true}"#);
    assert_eq!((e.status, e.rule.as_str()), (3, "write.internal"));
    assert!(e.message.contains("test_panic"), "{}", e.message);
    render(&xml_for("en16931"), &inv, "{}");
}

#[test]
fn line_limit() {
    let mut inv = json("01.01a-INVOICE_uncefact.json");
    let line = inv["lines"][1].clone();
    inv["lines"] = json!(vec![line.clone(); 5001]);
    let e = render_err(&xml_for("en16931"), &inv, "{}");
    assert_eq!((e.rule.as_str(), e.location.as_str()), ("write.limit", "lines"));
    assert!(e.message.contains("5000"), "{}", e.message);
}

#[test]
fn five_thousand_lines_render() {
    let mut inv = json("01.01a-INVOICE_uncefact.json");
    let line = inv["lines"][1].clone();
    inv["lines"] = json!((1..=5000).map(|i| { let mut l = line.clone(); l["id"] = json!(i.to_string()); l }).collect::<Vec<_>>());
    let t0 = std::time::Instant::now();
    let pdf = render(&xml_for("en16931"), &inv, "{}");
    let n = pages(&pdf, "5000.pdf");
    eprintln!("5000 lines: {n} pages, {} bytes, {:?}", pdf.len(), t0.elapsed());
    assert!(n > 50);
}

#[test]
fn concurrent_renders_are_independent() {
    let inv = json("full.json");
    let xml = xml_for("en16931");
    let want = render(&xml, &inv, "{}");
    let handles: Vec<_> = (0..6)
        .map(|_| {
            let (inv, xml) = (inv.clone(), xml.clone());
            std::thread::spawn(move || render(&xml, &inv, "{}"))
        })
        .collect();
    for h in handles {
        assert!(h.join().unwrap() == want);
    }
}

// ---------------------------------------------------------------------------------------------------- logos ----

fn png(w: u32, h: u32) -> Vec<u8> {
    let img = image::RgbImage::from_fn(w, h, |x, _| image::Rgb([(x % 255) as u8, 78, 121]));
    let mut out = Vec::new();
    img.write_to(&mut std::io::Cursor::new(&mut out), image::ImageFormat::Png).unwrap();
    out
}

fn jpeg(w: u32, h: u32) -> Vec<u8> {
    let img = image::RgbImage::from_fn(w, h, |x, y| image::Rgb([(x % 255) as u8, (y % 255) as u8, 121]));
    let mut out = Vec::new();
    img.write_to(&mut std::io::Cursor::new(&mut out), image::ImageFormat::Jpeg).unwrap();
    out
}

fn with_logo(logo: &[u8], ty: &str) -> Result<Vec<u8>, Err> {
    call(&xml_for("en16931"), json("full.json").to_string().as_bytes(), &format!(r#"{{"logo_type":"{ty}"}}"#), b"", logo)
}

#[test]
fn logos_render() {
    for (bytes, ty) in [
        (png(300, 120), "png"),
        (jpeg(300, 120), "jpeg"),
        (br##"<svg xmlns="http://www.w3.org/2000/svg" width="200" height="80"><rect width="200" height="80" fill="#1F4E79"/></svg>"##.to_vec(), "svg"),
    ] {
        let pdf = with_logo(&bytes, ty).unwrap_or_else(|e| panic!("{ty}: {e:?}"));
        let p = write_pdf(&format!("logo.{ty}.pdf"), &pdf);
        if ty != "svg" {
            let out = std::process::Command::new(tool("pdfimages")).arg("-list").arg(&p).output().unwrap();
            let listing = String::from_utf8_lossy(&out.stdout);
            assert!(listing.contains("300   120"), "{ty}: image not embedded:\n{listing}");
        }
    }
}

#[test]
fn hostile_logos_are_refused() {
    let e = with_logo(br#"<svg xmlns="http://www.w3.org/2000/svg"><image href="file:///etc/passwd" width="10" height="10"/></svg>"#, "svg").unwrap_err();
    assert_eq!((e.status, e.rule.as_str(), e.location.as_str()), (1, "write.value", "logo"), "{e:?}");
    assert!(e.message.contains("file:///etc/passwd"));
    let e = with_logo(br#"<svg xmlns="http://www.w3.org/2000/svg"><image href="https://example.com/a.png"/></svg>"#, "svg").unwrap_err();
    assert_eq!(e.location, "logo");

    let mut big = png(1, 1);
    big[16..20].copy_from_slice(&50000u32.to_be_bytes());
    big[20..24].copy_from_slice(&50000u32.to_be_bytes());
    let e = with_logo(&big, "png").unwrap_err();
    assert_eq!((e.rule.as_str(), e.location.as_str()), ("write.limit", "logo"), "{e:?}");

    let j = jpeg(300, 120);
    let e = with_logo(&j[..j.len() * 2 / 3], "jpeg").unwrap_err();
    assert_eq!((e.rule.as_str(), e.location.as_str()), ("write.value", "logo"), "{e:?}");
    let e = with_logo(&j, "png").unwrap_err();
    assert_eq!(e.location, "logo");
}

// ------------------------------------------------------------------------------------------------------ signs ----

/// Allowances and prepaid amounts are subtracted, so the page shows them negated: a positive value with a minus, a
/// negative value (allowed by EN 16931) without one. Expected text written by hand from the JSON below.
#[test]
fn subtracted_amounts_are_negated_not_forced_negative() {
    let xml = xml_for("en16931");
    let mut inv = json("full.json");
    // Positive prepaid 10.00: 3268.49 - 10.00 = 3258.49 payable (rounding dropped).
    inv["totals"]["prepaid"] = json!("10.00");
    inv["totals"]["rounding"] = Value::Null;
    inv["totals"]["payable"] = json!("3258.49");
    let t = text(&render(&xml, &inv, "{}"), "sign-prepaid-pos.pdf", None);
    assert_has(&t, "Bereits gezahlt -10,00 EUR", "prepaid 10.00");
    assert_has(&t, "Zahlbetrag 3.258,49 EUR", "prepaid 10.00");

    // Negative prepaid -10.00 (money returned): 3268.49 - (-10.00) = 3278.49; the page shows +10,00.
    inv["totals"]["prepaid"] = json!("-10.00");
    inv["totals"]["payable"] = json!("3278.49");
    // A negative document allowance of -50.00 (a charge in disguise): allowances total -50.00, shown as 50,00.
    inv["allowances_charges"][0]["amount"] = json!("-50.00");
    inv["totals"]["allowances"] = json!("-50.00");
    let t = text(&render(&xml, &inv, "{}"), "sign-prepaid-neg.pdf", None);
    assert_has(&t, "Bereits gezahlt 10,00 EUR", "prepaid -10.00");
    assert_has(&t, "Zahlbetrag 3.278,49 EUR", "prepaid -10.00");
    assert_has(&t, "Summe Nachlässe 50,00 EUR", "allowances -50.00");
    let s = squash(&t);
    assert!(!s.contains("-10,00") && !s.contains("-50,00") && !s.contains("--"), "a minus too many:\n{t}");
    // The line-level allowance (25.00) is unchanged: still shown subtracted.
    assert_has(&t, "Nachlass: Mengenrabatt: -25,00", "line allowance");
}

/// The XML's BT-24 must belong to the profile (the C++ side guarantees it; this is the backstop): a mismatch is a
/// bug, write.internal, on both paths.
#[test]
fn guideline_id_of_another_profile_is_internal() {
    let inv = json("full.json").to_string();
    for (xml, profile) in [("en16931", "xrechnung"), ("xrechnung", "en16931"), ("en16931", "extended"), ("extended", "en16931")] {
        let e = call(&xml_for(xml), inv.as_bytes(), &format!(r#"{{"profile":"{profile}"}}"#), b"", b"").unwrap_err();
        assert_eq!((e.status, e.rule.as_str()), (3, "write.internal"), "{xml} as {profile}: {e:?}");
        assert!(e.message.contains("GuidelineID"), "{}", e.message);
    }
}

// ------------------------------------------------------------------------------------------------ SVG bombs ----

fn hostile_zugferd(name: &str) -> Vec<u8> {
    let p = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../../test/data/hostile/zugferd").join(name);
    std::fs::read(&p).unwrap_or_else(|e| panic!("{}: {e}", p.display()))
}

/// A single-colour 1-bit PNG of w x h px, streamed row by row (40000 x 40000 is 281 KB compressed, 6.4 GB as RGBA).
fn png_1bit(w: u32, h: u32) -> Vec<u8> {
    let mut out = Vec::new();
    {
    let mut enc = png::Encoder::new(&mut out, w, h);
    enc.set_color(png::ColorType::Grayscale);
    enc.set_depth(png::BitDepth::One);
    enc.set_compression(png::Compression::High);
    let mut wr = enc.write_header().unwrap();
    let mut s = wr.stream_writer().unwrap();
    let row = vec![0xFFu8; w.div_ceil(8) as usize];
    for _ in 0..h {
        std::io::Write::write_all(&mut s, &row).unwrap();
    }
    s.finish().unwrap();
    }
    out
}

fn b64(b: &[u8]) -> String {
    const A: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut s = String::with_capacity(b.len() * 4 / 3 + 4);
    for c in b.chunks(3) {
        let n = (c[0] as u32) << 16 | (*c.get(1).unwrap_or(&0) as u32) << 8 | *c.get(2).unwrap_or(&0) as u32;
        for i in 0..4 {
            s.push(if i <= c.len() { A[(n >> (18 - 6 * i) & 63) as usize] as char } else { '=' });
        }
    }
    s
}

fn svg_with_image(mime: &str, data: &[u8]) -> Vec<u8> {
    format!(
        r#"<svg xmlns="http://www.w3.org/2000/svg" width="100" height="40"><image width="100" height="40" href="data:{mime};base64,{}"/></svg>"#,
        b64(data)
    )
    .into_bytes()
}

/// Measured before the fix (rust/NOTES-w2.md, F3): the PNG bomb rendered in-process with 1.5 GB RSS, the marker
/// fan-out aborted the process at 6 GB, the <use> fan-out was usvg's own node limit reported as write.internal.
#[test]
fn svg_logo_bombs_are_limits_and_the_process_carries_on() {
    let bomb = png_1bit(40000, 40000);
    let bomb_svg = svg_with_image("image/png", &bomb);
    // A plain SVG of 100 000 rects (5 levels of 10 <use>) inside an <image>, used 20 times: 2 000 000 nodes.
    let mut fan = String::from(r#"<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="10" height="10"><defs><rect id="l0" width="0.01" height="0.01"/>"#);
    for i in 1..=5 {
        fan.push_str(&format!(r#"<g id="l{i}">{}</g>"#, (0..10).map(|_| format!(r##"<use xlink:href="#l{}"/>"##, i - 1)).collect::<String>()));
    }
    fan.push_str(r##"</defs><use xlink:href="#l5"/></svg>"##);
    let nested_use = format!(
        r##"<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="100" height="40"><defs><image id="im" width="100" height="40" href="data:image/svg+xml;base64,{}"/></defs>{}</svg>"##,
        b64(fan.as_bytes()),
        r##"<use xlink:href="#im"/>"##.repeat(20)
    );
    for (name, svg) in [
        ("data: PNG 40000 x 40000", bomb_svg.clone()),
        ("data: SVG holding the PNG bomb", svg_with_image("image/svg+xml", &bomb_svg)),
        ("10 levels of 10 <use>", hostile_zugferd("svg_use_fanout_1e10.svg")),
        ("marker on 2000 vertices x 10 000 nodes", hostile_zugferd("svg_marker_fanout_2e7.svg")),
        ("nested SVG of 100 000 nodes used 20 times", nested_use.into_bytes()),
    ] {
        let t0 = std::time::Instant::now();
        let e = with_logo(&svg, "svg").unwrap_err();
        assert_eq!((e.status, e.rule.as_str(), e.location.as_str()), (1, "write.limit", "logo"), "{name}: {e:?}");
        eprintln!("{name}: {:?} {}", t0.elapsed(), e.message);
        assert!(t0.elapsed() < std::time::Duration::from_secs(5), "{name}: took {:?}", t0.elapsed());
    }
    // A normal invoice with a normal SVG logo (embedded small PNG and a few <use>) renders afterwards.
    let ok = format!(
        r##"<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="200" height="80"><defs><rect id="r" width="20" height="20" fill="#1F4E79"/></defs><use xlink:href="#r"/><use xlink:href="#r" x="30"/><image x="60" width="40" height="20" href="data:image/png;base64,{}"/></svg>"##,
        b64(&png(40, 20))
    );
    with_logo(ok.as_bytes(), "svg").unwrap_or_else(|e| panic!("{e:?}"));
    render(&xml_for("en16931"), &json("full.json"), "{}");
}

// ------------------------------------------------------------------------------------------- invoice bounds ----

/// The bundled template renders in-process, so the invoice is bounded before the view is built (crew finding F4):
/// a field, all text, all list entries. Each case names the field or list.
#[test]
fn oversized_invoices_are_limits_naming_the_field_or_list() {
    let xml = xml_for("en16931");
    let base = json("full.json");
    let limit = |inv: &Value, ctx: &str| {
        let t0 = std::time::Instant::now();
        let e = render_err(&xml, inv, "{}");
        assert_eq!((e.status, e.rule.as_str()), (1, "write.limit"), "{ctx}: {e:?}");
        assert!(t0.elapsed() < std::time::Duration::from_secs(5), "{ctx}: took {:?}", t0.elapsed());
        e
    };

    let mut inv = base.clone();
    inv["notes"] = json!(vec![json!({"text": "Bitte beachten Sie unsere AGB."}); 200_000]);
    let e = limit(&inv, "200 000 notes");
    assert_eq!(e.location, "notes", "{e:?}");
    assert!(e.message.contains("20000") && e.message.contains("200000"), "{}", e.message);

    let mut inv = base.clone();
    inv["lines"][0]["item"]["description"] = json!("Wort ".repeat(10 * 1024 * 1024)); // 50 MB
    let e = limit(&inv, "50 MB description");
    assert_eq!(e.location, "lines[1].item.description", "{e:?}");
    assert!(e.message.contains("64 KB"), "{}", e.message);

    let mut inv = base.clone();
    inv["allowances_charges"] = json!(vec![base["allowances_charges"][0].clone(); 20_001]);
    let e = limit(&inv, "20 001 allowances");
    assert_eq!(e.location, "allowances_charges", "{e:?}");

    // 40 notes of 60 KB: each field is fine, all text together (2.4 MB) is not; named where it crosses 2 MB.
    let mut inv = base.clone();
    inv["notes"] = json!((0..40).map(|_| json!({"text": "Lorem ipsum ".repeat(5000)})).collect::<Vec<_>>());
    let e = limit(&inv, "2.4 MB of notes");
    assert!(e.location.starts_with("notes[") && e.location.ends_with("].text"), "{e:?}");
    assert!(e.message.contains("2 MB"), "{}", e.message);

    // A word of 32 768 characters without a space: krilla would refuse the PDF string (PDF/A limit 32 767) as an
    // internal error; it is a limit of this field (measured, rust/NOTES-w2.md).
    let mut inv = base.clone();
    inv["notes"][0]["text"] = json!("X".repeat(40_000));
    let e = limit(&inv, "unbreakable word");
    assert_eq!(e.location, "notes[1].text", "{e:?}");
    assert!(e.message.contains("line break"), "{}", e.message);
    // 64 KB in words of 1000 characters renders.
    let mut inv = base.clone();
    inv["notes"][0]["text"] = json!(format!("{} ", "Y".repeat(999)).repeat(65));
    render(&xml, &inv, "{}");

    // Attachment content never reaches the page and is not counted.
    let mut inv = base.clone();
    inv["attachments"][0]["content"] = json!("x".repeat(3 * 1024 * 1024));
    render(&xml, &inv, "{}");
}

/// N1: the word cap applies to text on the page, and a word is a run without a line-break opportunity (UAX #14, as
/// Typst breaks): CJK breaks between characters; NBSP, NNBSP, FIGURE SPACE and WORD JOINER do not break.
#[test]
fn word_cap_follows_line_breaks_on_the_page() {
    let xml = xml_for("en16931");
    let base = json("full.json");
    // 1200 CJK characters without a space: Typst breaks between them.
    let mut inv = base.clone();
    inv["notes"][0]["text"] = json!("株式会社".repeat(300));
    render(&xml, &inv, "{}");
    // A 1200-character attachment URI is not on the page.
    let mut inv = base.clone();
    inv["attachments"][0]["uri"] = json!(format!("https://example.com/{}", "a".repeat(1200)));
    render(&xml, &inv, "{}");
    // 40 000 characters of "x " (a plain space between): breaks everywhere, renders.
    let mut inv = base.clone();
    inv["notes"][0]["text"] = json!("x ".repeat(20_000));
    render(&xml, &inv, "{}");
    // Joined by no-break characters instead: one word of 20 000 characters (NNBSP is 3 bytes: 40 KB) -> write.limit
    // naming the note.
    for (name, sep) in [("NBSP", '\u{00A0}'), ("NNBSP", '\u{202F}'), ("FIGURE SPACE", '\u{2007}'), ("WORD JOINER", '\u{2060}')] {
        let mut inv = base.clone();
        inv["notes"][0]["text"] = json!(format!("x{sep}").repeat(10_000));
        let e = render_err(&xml, &inv, "{}");
        assert_eq!((e.status, e.rule.as_str(), e.location.as_str()), (1, "write.limit", "notes[1].text"), "{name}: {e:?}");
        assert!(e.message.contains("line break"), "{name}: {}", e.message);
    }
}
