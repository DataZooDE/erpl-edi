//! Independent oracles over real renders (ADR 0007 "Proof"): veraPDF 1.30.4 (PDF/A-3b) on every kind of output,
//! Mustang 2.27.0 (ZUGFeRD / Factur-X validation) per profile. A missing tool fails the test, it never skips.
//!
//! Tools:
//! - ERPL_EDI_VERAPDF: the veraPDF launcher (default `verapdf` on PATH). Must report version 1.30.4.
//! - ERPL_EDI_MUSTANG_JAR: Mustang-CLI-2.27.0.jar (default <repo>/build/oracle/mustang.jar, as fetched by
//!   scripts/oracle_tools.sh), checked against its SHA-256; needs `java`.
//!
//! rust/check.sh sets both for a local run.

mod common;

use std::path::{Path, PathBuf};
use std::process::Command;

use common::*;
use serde_json::json;

const MUSTANG_SHA256: &str = "731ec37f62048202ca28b0d05c4e66ec96363acd547ae0c39fec1d979a83bb70";

fn verapdf() -> String {
    let v = std::env::var("ERPL_EDI_VERAPDF").unwrap_or_else(|_| "verapdf".into());
    let out = Command::new(&v).arg("--version").output().unwrap_or_else(|e| {
        panic!("veraPDF not found ({v}: {e}); install veraPDF 1.30.4 and set ERPL_EDI_VERAPDF (see rust/check.sh)")
    });
    let s = String::from_utf8_lossy(&out.stdout);
    assert!(s.contains("veraPDF 1.30.4"), "veraPDF 1.30.4 required, {v} reports: {s}");
    v
}

fn mustang() -> PathBuf {
    let jar = std::env::var("ERPL_EDI_MUSTANG_JAR")
        .map(PathBuf::from)
        .unwrap_or_else(|_| Path::new(env!("CARGO_MANIFEST_DIR")).join("../../build/oracle/mustang.jar"));
    let bytes = std::fs::read(&jar).unwrap_or_else(|e| {
        panic!("Mustang jar not found at {} ({e}); run scripts/oracle_tools.sh or set ERPL_EDI_MUSTANG_JAR", jar.display())
    });
    assert_eq!(erpl_edi_rs::helper::sha256_hex(&bytes), MUSTANG_SHA256, "{} is not Mustang-CLI 2.27.0", jar.display());
    tool("java");
    jar
}

/// Every kind of output the writer produces.
fn corpus() -> Vec<(String, Vec<u8>)> {
    let mut out = Vec::new();
    for f in ["01.01a-INVOICE_uncefact.json", "01.17a-INVOICE_ubl.json", "03.01a-INVOICE_uncefact.json", "full.json"] {
        for p in PROFILES {
            out.push((format!("{f}-{p}"), render(&xml_for(p), &json(f), &format!(r#"{{"profile":"{p}"}}"#))));
        }
    }
    for lang in ["en", "fr"] {
        out.push((format!("full-{lang}"), render(&xml_for("en16931"), &json("full.json"), &format!(r#"{{"language":"{lang}"}}"#))));
    }
    let mut cn = json("full.json");
    cn["type_code"] = json!("381");
    out.push(("credit-note".into(), render(&xml_for("en16931"), &cn, r##"{"accent":"#1F4E79","footer":"Muster GmbH · HRB 1234"}"##)));
    for (name, s) in [("cjk", "株式会社テスト 한국어 股份有限公司"), ("arabic", "شركة المثال"), ("emoji", "Café ☕ 🍕"), ("greek-cyrillic", "Ελληνική / ООО «Ромашка»")] {
        let mut inv = json("01.01a-INVOICE_uncefact.json");
        inv["buyer"]["name"] = json!(s);
        inv["lines"][0]["item"]["name"] = json!(s);
        out.push((name.into(), render(&xml_for("en16931"), &inv, "{}")));
    }
    let svg = br##"<svg xmlns="http://www.w3.org/2000/svg" width="200" height="80"><rect width="200" height="80" fill="#1F4E79"/><circle cx="40" cy="40" r="30" fill="#fff"/></svg>"##;
    let mut png = Vec::new();
    image::RgbaImage::from_fn(120, 60, |x, _| image::Rgba([x as u8, 78, 121, 200]))
        .write_to(&mut std::io::Cursor::new(&mut png), image::ImageFormat::Png)
        .unwrap();
    let mut jpg = Vec::new();
    image::RgbImage::from_fn(120, 60, |x, y| image::Rgb([x as u8, y as u8, 121]))
        .write_to(&mut std::io::Cursor::new(&mut jpg), image::ImageFormat::Jpeg)
        .unwrap();
    for (ty, bytes) in [("svg", svg.to_vec()), ("png", png), ("jpeg", jpg)] {
        let pdf = call(&xml_for("en16931"), &data("full.json"), &format!(r#"{{"logo_type":"{ty}"}}"#), b"", &bytes).unwrap();
        out.push((format!("logo-{ty}"), pdf));
    }
    let dir = tmp("oracle-helper");
    let own = "#let inv = json(bytes(sys.inputs.view))\n#set text(font: inv.fonts)\n= #inv.doc_title\n#for l in inv.lines [#l.name \\ ]";
    let pdf = call(&xml_for("xrechnung"), &data("01.01a-INVOICE_uncefact.json"),
        &json!({"profile": "xrechnung", "helper_dir": dir}).to_string(), own.as_bytes(), b"").unwrap();
    out.push(("own-template-xrechnung".into(), pdf));
    out
}

#[test]
fn verapdf_3b_passes_every_output() {
    let v = verapdf();
    let corpus = corpus();
    let paths: Vec<PathBuf> = corpus.iter().map(|(n, pdf)| write_pdf(&format!("oracle-{n}.pdf"), pdf)).collect();
    let out = Command::new(&v).args(["--flavour", "3b", "--format", "text"]).args(&paths).output().unwrap();
    let report = String::from_utf8_lossy(&out.stdout).to_string();
    eprintln!("{report}");
    for p in &paths {
        let line = report.lines().find(|l| l.contains(p.to_str().unwrap())).unwrap_or_else(|| panic!("no verdict for {}", p.display()));
        assert!(line.starts_with("PASS "), "veraPDF: {line}");
    }
    assert_eq!(report.lines().filter(|l| l.starts_with("PASS ")).count(), paths.len());
}

fn mustang_validate(jar: &Path, pdf: &Path) -> (bool, String) {
    let out = Command::new("java")
        .arg("-jar")
        .arg(jar)
        .args(["--action", "validate", "--no-notices", "--source"])
        .arg(pdf)
        .output()
        .unwrap();
    let xml = String::from_utf8_lossy(&out.stdout).to_string();
    // The last <summary> is the overall verdict.
    let overall = xml.rfind("<summary status=\"").map(|i| xml[i..].starts_with("<summary status=\"valid\"")).unwrap_or(false);
    (overall, xml)
}

#[test]
fn mustang_validates_each_profile() {
    let jar = mustang();
    // Real pairs: the en16931 XML (akretion sample, EN 16931) and the KoSIT 01.01a XRechnung with its own JSON.
    let cases = [
        ("en16931", "01.01a-INVOICE_uncefact.json"),
        ("xrechnung", "01.01a-INVOICE_uncefact.json"),
        ("extended", "full.json"),
    ];
    let results: Vec<_> = std::thread::scope(|s| {
        cases
            .iter()
            .map(|(p, f)| {
                let jar = jar.clone();
                s.spawn(move || {
                    let pdf = render(&xml_for(p), &json(f), &format!(r#"{{"profile":"{p}"}}"#));
                    let path = write_pdf(&format!("mustang-{p}.pdf"), &pdf);
                    (p.to_string(), mustang_validate(&jar, &path))
                })
            })
            .collect::<Vec<_>>()
            .into_iter()
            .map(|h| h.join().unwrap())
            .collect()
    });
    for (p, (valid, xml)) in &results {
        let tail: String = xml.chars().rev().take(1500).collect::<Vec<_>>().into_iter().rev().collect();
        eprintln!("Mustang {p}: {}", if *valid { "valid" } else { "INVALID" });
        // extended: the EN 16931 sample with the EXTENDED guideline id (no real EXTENDED pair yet).
        assert!(valid, "Mustang rejects the {p} PDF:\n{tail}");
    }
}
