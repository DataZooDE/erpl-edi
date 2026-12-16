//! Shared by the integration tests: calls through the real C ABI, real files, real tools (no mocks).
#![allow(dead_code)]

use std::path::{Path, PathBuf};
use std::process::Command;

use erpl_edi_rs::{erpl_edi_free_buf, erpl_edi_render_pdf, ErplBufIn, ErplBufOut};
use serde_json::Value;

pub fn data_dir() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/data")
}

pub fn data(name: &str) -> Vec<u8> {
    std::fs::read(data_dir().join(name)).unwrap_or_else(|e| panic!("{name}: {e}"))
}

pub fn json(name: &str) -> Value {
    serde_json::from_slice(&data(name)).unwrap()
}

fn inb(b: &[u8]) -> ErplBufIn {
    ErplBufIn { ptr: if b.is_empty() { std::ptr::null() } else { b.as_ptr() }, len: b.len() }
}

/// Status and error JSON of a failed call.
#[derive(Debug)]
pub struct Err {
    pub status: i32,
    pub rule: String,
    pub location: String,
    pub message: String,
}

/// Calls erpl_edi_render_pdf through the C ABI and frees the outputs through erpl_edi_free_buf.
pub fn call(xml: &[u8], inv: &[u8], opts: &str, template: &[u8], logo: &[u8]) -> Result<Vec<u8>, Err> {
    // Outputs start as garbage: the callee must zero them.
    let mut pdf = ErplBufOut { ptr: 0x10 as *mut u8, len: 77 };
    let mut err = ErplBufOut { ptr: 0x20 as *mut u8, len: 88 };
    let status = unsafe {
        erpl_edi_render_pdf(inb(xml), inb(inv), inb(opts.as_bytes()), inb(template), inb(logo), &mut pdf, &mut err)
    };
    let take = |b: &ErplBufOut| -> Vec<u8> {
        if b.ptr.is_null() {
            assert_eq!(b.len, 0);
            Vec::new()
        } else {
            unsafe { std::slice::from_raw_parts(b.ptr, b.len).to_vec() }
        }
    };
    let pdf_bytes = take(&pdf);
    let err_bytes = take(&err);
    unsafe {
        erpl_edi_free_buf(pdf);
        erpl_edi_free_buf(err);
    }
    if status == 0 {
        assert!(err_bytes.is_empty(), "error_json must be empty on success");
        assert!(pdf_bytes.starts_with(b"%PDF-"), "not a PDF");
        Ok(pdf_bytes)
    } else {
        assert!(pdf_bytes.is_empty(), "pdf must be empty on failure");
        let v: Value = serde_json::from_slice(&err_bytes).expect("error_json is JSON");
        Err(Err {
            status,
            rule: v["rule"].as_str().unwrap().to_string(),
            location: v["location"].as_str().unwrap().to_string(),
            message: v["message"].as_str().unwrap().to_string(),
        })
    }
}

pub fn render(xml: &[u8], inv: &Value, opts: &str) -> Vec<u8> {
    call(xml, inv.to_string().as_bytes(), opts, b"", b"").unwrap_or_else(|e| panic!("render failed: {e:?}"))
}

pub fn render_err(xml: &[u8], inv: &Value, opts: &str) -> Err {
    match call(xml, inv.to_string().as_bytes(), opts, b"", b"") {
        Ok(_) => panic!("render succeeded, expected an error"),
        Err(e) => e,
    }
}

/// The XML used with each profile.
pub fn xml_for(profile: &str) -> Vec<u8> {
    match profile {
        "en16931" => data("factur-x-en16931.xml"),
        "xrechnung" => data("01.01a-INVOICE_uncefact.xml"),
        "extended" => data("factur-x-extended.xml"),
        _ => unreachable!(),
    }
}

pub const PROFILES: [&str; 3] = ["en16931", "xrechnung", "extended"];

pub fn tmp(name: &str) -> PathBuf {
    let d = Path::new(env!("CARGO_TARGET_TMPDIR")).join("erpl-edi-rs-tests");
    std::fs::create_dir_all(&d).unwrap();
    d.join(name)
}

/// A required external tool; missing is a failure, not a skip.
pub fn tool(name: &str) -> String {
    let ok = Command::new("sh").arg("-c").arg(format!("command -v {name}")).output().map(|o| o.status.success()).unwrap_or(false);
    assert!(ok, "required tool `{name}` is not installed (poppler-utils / qpdf); this test does not skip");
    name.to_string()
}

pub fn write_pdf(name: &str, pdf: &[u8]) -> PathBuf {
    let p = tmp(name);
    std::fs::write(&p, pdf).unwrap();
    p
}

/// pdftotext -layout of the whole document (or one page): keeps label and value of a row together.
pub fn text(pdf: &[u8], name: &str, page: Option<u32>) -> String {
    text_mode(pdf, name, page, true)
}

/// pdftotext in reading order: keeps a wrapped cell's lines together.
pub fn text_flow(pdf: &[u8], name: &str) -> String {
    text_mode(pdf, name, None, false)
}

fn text_mode(pdf: &[u8], name: &str, page: Option<u32>, layout: bool) -> String {
    let p = write_pdf(name, pdf);
    let mut cmd = Command::new(tool("pdftotext"));
    if layout {
        cmd.arg("-layout");
    }
    cmd.arg("-enc").arg("UTF-8");
    if let Some(n) = page {
        cmd.args(["-f", &n.to_string(), "-l", &n.to_string()]);
    }
    let out = cmd.arg(&p).arg("-").output().unwrap();
    assert!(out.status.success(), "pdftotext: {}", String::from_utf8_lossy(&out.stderr));
    String::from_utf8(out.stdout).unwrap()
}

pub fn pages(pdf: &[u8], name: &str) -> u32 {
    let p = write_pdf(name, pdf);
    let out = Command::new(tool("pdfinfo")).arg(&p).output().unwrap();
    let s = String::from_utf8_lossy(&out.stdout).to_string();
    s.lines().find_map(|l| l.strip_prefix("Pages:")).unwrap().trim().parse().unwrap()
}

/// Attachments as pdfdetach sees them: (name, bytes).
pub fn attachments(pdf: &[u8], name: &str) -> Vec<(String, Vec<u8>)> {
    let p = write_pdf(name, pdf);
    let list = Command::new(tool("pdfdetach")).arg("-list").arg(&p).output().unwrap();
    let listing = String::from_utf8_lossy(&list.stdout).to_string();
    let names: Vec<String> = listing.lines().skip(1).filter_map(|l| l.split_once(": ").map(|(_, n)| n.to_string())).collect();
    names
        .iter()
        .enumerate()
        .map(|(i, n)| {
            let out = tmp(&format!("{name}.att{i}"));
            let st = Command::new("pdfdetach").args(["-save", &(i + 1).to_string(), "-o"]).arg(&out).arg(&p).status().unwrap();
            assert!(st.success());
            (n.clone(), std::fs::read(&out).unwrap())
        })
        .collect()
}

/// pdftotext puts table cells on separate lines and may break inside a long value; compare with runs of
/// whitespace collapsed.
pub fn squash(s: &str) -> String {
    s.split_whitespace().collect::<Vec<_>>().join(" ")
}

pub fn assert_has(text: &str, needle: &str, ctx: &str) {
    let t = squash(text);
    let n = squash(needle);
    assert!(t.contains(&n), "{ctx}: {needle:?} not found in page text:\n{text}");
}
