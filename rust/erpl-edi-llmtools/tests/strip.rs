//! `erpl-edi-llmtools strip` end to end on real Factur-X / ZUGFeRD PDFs (ADR 0010, "Stripping and scans").
//!
//! The binary is run as a process; every check on its output uses an independent tool, never this crate's code:
//! poppler `pdfdetach` (attachments), `pdftotext` (text unchanged), qpdf (`--check`, `--show-npages`, the trailer
//! /ID and a fully uncompressed QDF dump in which no invoice XML or Factur-X XMP namespace may remain).
//! The expected attachment lists were read by hand with `pdfdetach -list` on the inputs.
//! The external fixtures (`make fixtures`) are skipped when absent, unless ERPL_EDI_REQUIRE_FIXTURES=1.

use std::path::{Path, PathBuf};
use std::process::{Command, Output};

use sha2::{Digest, Sha256};

fn repo() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../..")
}

fn scratch(name: &str) -> PathBuf {
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("llmtools-strip");
    std::fs::create_dir_all(&dir).unwrap();
    dir.join(name)
}

fn run(cmd: &str, args: &[&str]) -> Output {
    Command::new(cmd)
        .args(args)
        .output()
        .unwrap_or_else(|e| panic!("required tool {cmd} could not be run ({e}); install poppler-utils and qpdf"))
}

fn stdout_ok(cmd: &str, args: &[&str]) -> String {
    let out = run(cmd, args);
    assert!(out.status.success(), "{cmd} {args:?} failed: {}", String::from_utf8_lossy(&out.stderr));
    String::from_utf8_lossy(&out.stdout).into_owned()
}

fn strip(input: &Path, output: &Path) -> Output {
    Command::new(env!("CARGO_BIN_EXE_erpl-edi-llmtools"))
        .arg("strip")
        .arg(input)
        .arg(output)
        .output()
        .unwrap()
}

/// The names `pdfdetach -list` prints, in its order.
fn attachments(pdf: &Path) -> Vec<String> {
    stdout_ok("pdfdetach", &["-list", pdf.to_str().unwrap()])
        .lines()
        .skip(1) // "N embedded files"
        .filter_map(|l| l.split_once(": ").map(|(_, n)| n.to_string()))
        .collect()
}

fn sha256_hex(bytes: &[u8]) -> String {
    Sha256::digest(bytes).iter().map(|b| format!("{b:02x}")).collect()
}

struct Case {
    rel: &'static str,
    committed: bool,
    before: &'static [&'static str],
    after: &'static [&'static str],
}

const CASES: &[Case] = &[
    Case {
        rel: "test/data/committed/akretion/pdf/invoice_EN16931.pdf",
        committed: true,
        before: &["Bon_de_livraison.pdf", "factur-x.xml"],
        after: &["Bon_de_livraison.pdf"],
    },
    Case {
        rel: "test/data/external/corpus-zf1/correct/Mustangproject/MustangGnuaccountingBeispielRE-20140519_499.pdf",
        committed: false,
        before: &["ZUGFeRD-invoice.xml"],
        after: &[],
    },
    Case {
        rel: "test/data/external/corpus-zf2/correct/Mustangproject/MustangGnuaccountingBeispielRE-20201121_508.pdf",
        committed: false,
        before: &["factur-x.xml"],
        after: &[],
    },
    Case {
        rel: "test/data/external/mustang-zf252/2. BASIC/B03_Taxifahrt/B03_01_Taxifahrt_fx.pdf",
        committed: false,
        before: &["factur-x.xml"],
        after: &[],
    },
];

fn check_case(case: &Case) -> bool {
    let input = repo().join(case.rel);
    if !input.exists() {
        assert!(
            !case.committed && std::env::var("ERPL_EDI_REQUIRE_FIXTURES").as_deref() != Ok("1"),
            "missing fixture {} (run make fixtures)",
            case.rel
        );
        eprintln!("SKIP {} (fixture not fetched)", case.rel);
        return false;
    }
    let stem = input.file_stem().unwrap().to_str().unwrap().to_string();
    let out1 = scratch(&format!("{stem}-1.pdf"));
    let out2 = scratch(&format!("{stem}-2.pdf"));
    let (i, o1, o2) = (input.to_str().unwrap(), out1.to_str().unwrap(), out2.to_str().unwrap());

    assert_eq!(attachments(&input), case.before, "fixture changed: {}", case.rel);

    let r = strip(&input, &out1);
    assert!(r.status.success(), "strip failed on {}: {}", case.rel, String::from_utf8_lossy(&r.stderr));

    // 1. Only the e-invoice is gone; other attachments stay byte-identical.
    assert_eq!(attachments(&out1), case.after, "{}", case.rel);
    for (n, name) in case.after.iter().enumerate() {
        let idx_in = case.before.iter().position(|b| b == name).unwrap() + 1;
        let (a, b) = (scratch(&format!("{stem}-att-in")), scratch(&format!("{stem}-att-out")));
        stdout_ok("pdfdetach", &["-save", &idx_in.to_string(), "-o", a.to_str().unwrap(), i]);
        stdout_ok("pdfdetach", &["-save", &(n + 1).to_string(), "-o", b.to_str().unwrap(), o1]);
        assert!(std::fs::read(&a).unwrap() == std::fs::read(&b).unwrap(), "{name} changed in {}", case.rel);
    }

    // 2. qpdf finds no structural error.
    let check = run("qpdf", &["--check", o1]);
    assert!(
        check.status.success(),
        "qpdf --check failed on stripped {}: {}{}",
        case.rel,
        String::from_utf8_lossy(&check.stdout),
        String::from_utf8_lossy(&check.stderr)
    );

    // 3. Pages and text are unchanged.
    assert_eq!(stdout_ok("qpdf", &["--show-npages", i]), stdout_ok("qpdf", &["--show-npages", o1]), "{}", case.rel);
    assert_eq!(stdout_ok("pdftotext", &[i, "-"]), stdout_ok("pdftotext", &[o1, "-"]), "text changed: {}", case.rel);

    // 4. Nothing of the invoice is left anywhere, uncompressed (embedded XML, XMP extension schema and properties).
    let qdf = scratch(&format!("{stem}-qdf.pdf"));
    stdout_ok("qpdf", &["--qdf", "--object-streams=disable", "--stream-data=uncompress", o1, qdf.to_str().unwrap()]);
    let dump = String::from_utf8_lossy(&std::fs::read(&qdf).unwrap()).into_owned();
    for needle in ["CrossIndustry", "urn:factur-x", "urn:ferd", "urn:zugferd", "DocumentFileName", "<rsm:", "<ram:"] {
        assert!(!dump.contains(needle), "{needle} still in stripped {}", case.rel);
    }

    // 5. Reproducible: /ID is the SHA-256 of the input, and a second run gives the same bytes.
    let trailer = stdout_ok("qpdf", &["--show-object=trailer", o1]);
    let want = sha256_hex(&std::fs::read(&input).unwrap());
    assert!(trailer.contains(&format!("/ID [ <{want}> <{want}> ]")), "trailer of {}: {trailer}", case.rel);
    let r = strip(&input, &out2);
    assert!(r.status.success());
    assert!(std::fs::read(&out1).unwrap() == std::fs::read(&out2).unwrap(), "not reproducible: {}", case.rel);

    // 6. A file without an e-invoice is refused, not passed through silently.
    let r = strip(&out1, &scratch(&format!("{stem}-again.pdf")));
    assert!(!r.status.success(), "stripping twice succeeded on {}", case.rel);
    assert!(String::from_utf8_lossy(&r.stderr).contains("no embedded e-invoice"), "{}", case.rel);
    let _ = o2;
    true
}

#[test]
fn strips_the_committed_akretion_invoice() {
    assert!(check_case(&CASES[0]));
}

#[test]
fn strips_external_zugferd_and_factur_x_samples() {
    for case in &CASES[1..] {
        check_case(case);
    }
}

#[test]
fn refuses_bad_usage_and_unreadable_input() {
    let bin = env!("CARGO_BIN_EXE_erpl-edi-llmtools");
    let r = Command::new(bin).output().unwrap();
    assert_eq!(r.status.code(), Some(2));
    let r = Command::new(bin).args(["strip", "/nonexistent.pdf", scratch("x.pdf").to_str().unwrap()]).output().unwrap();
    assert_eq!(r.status.code(), Some(1));
    let not_pdf = scratch("not.pdf");
    std::fs::write(&not_pdf, b"hello").unwrap();
    let r = strip(&not_pdf, &scratch("y.pdf"));
    assert_eq!(r.status.code(), Some(1));
}
