//! The `text` and `pages` kinds through the guarded helper process and the real C ABI (ADR 0010 decision 7):
//! real files, the hostile battery, the limits, cancellation. No mocks.
//!
//! Expected values were read by hand: `pdftotext` (poppler) for the text, `qpdf --show-npages` for page counts, the
//! MediaBox [0 0 595.2 841.8] of the stripped invoice for the image size (150 dpi: 1240 x 1753).

mod common;

use std::ffi::c_void;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::time::{Duration, Instant};

use common::tmp;
use erpl_edi_rs::pdfread::{ERPL_PDF_CANCELLED, ERPL_PDF_FAILED, ERPL_PDF_INTERNAL, ERPL_PDF_LIMIT, ERPL_PDF_OK};
use erpl_edi_rs::{erpl_edi_free_buf, erpl_edi_pdf_pages, erpl_edi_pdf_text, ErplBufIn, ErplBufOut, ErplCancelFn};
use serde_json::{json, Value};

fn repo(rel: &str) -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../..").join(rel)
}

fn read(rel: &str) -> Vec<u8> {
    std::fs::read(repo(rel)).unwrap_or_else(|e| panic!("{rel}: {e}"))
}

const STRIPPED: &str = "test/data/committed/llm/invoice_EN16931-stripped.pdf";

fn helper_dir() -> PathBuf {
    // Shared by the tests of this file: the helper is written once.
    tmp("pdf-helper")
}

fn opts(extra: Value) -> String {
    let mut o = json!({"helper_dir": helper_dir().to_str().unwrap()});
    if let (Value::Object(m), Value::Object(e)) = (&mut o, extra) {
        m.extend(e);
    }
    o.to_string()
}

#[derive(Debug)]
struct Fail {
    status: i32,
    rule: String,
    cause: String,
    message: String,
}

fn inb(b: &[u8]) -> ErplBufIn {
    ErplBufIn { ptr: if b.is_empty() { std::ptr::null() } else { b.as_ptr() }, len: b.len() }
}

type Entry = unsafe extern "C" fn(ErplBufIn, ErplBufIn, ErplCancelFn, *mut c_void, *mut ErplBufOut, *mut ErplBufOut) -> i32;

/// Calls one of the two entry points through the C ABI, parses the page list as a C++ caller would.
fn call_with(f: Entry, pdf: &[u8], options: &str, cancel: ErplCancelFn, ctx: *mut c_void) -> Result<Vec<Vec<u8>>, Fail> {
    let mut out = ErplBufOut { ptr: 0x10 as *mut u8, len: 77 };
    let mut err = ErplBufOut { ptr: 0x20 as *mut u8, len: 88 };
    let status = unsafe { f(inb(pdf), inb(options.as_bytes()), cancel, ctx, &mut out, &mut err) };
    let take = |b: &ErplBufOut| if b.ptr.is_null() { Vec::new() } else { unsafe { std::slice::from_raw_parts(b.ptr, b.len) }.to_vec() };
    let (o, e) = (take(&out), take(&err));
    unsafe {
        erpl_edi_free_buf(out);
        erpl_edi_free_buf(err);
    }
    if status == ERPL_PDF_OK {
        assert!(e.is_empty());
        // The documented layout: "ERPLP1\n", u32 count, then u64 length + bytes per page.
        assert_eq!(&o[..7], b"ERPLP1\n");
        let n = u32::from_le_bytes(o[7..11].try_into().unwrap()) as usize;
        let mut at = 11;
        let mut items = Vec::new();
        for _ in 0..n {
            let len = u64::from_le_bytes(o[at..at + 8].try_into().unwrap()) as usize;
            items.push(o[at + 8..at + 8 + len].to_vec());
            at += 8 + len;
        }
        assert_eq!(at, o.len());
        Ok(items)
    } else {
        assert!(o.is_empty());
        let v: Value = serde_json::from_slice(&e).expect("error_json is JSON");
        Err(Fail {
            status,
            rule: v["rule"].as_str().unwrap().into(),
            cause: v["cause"].as_str().unwrap().into(),
            message: v["message"].as_str().unwrap().into(),
        })
    }
}

fn text(pdf: &[u8], options: &str) -> Result<Vec<String>, Fail> {
    call_with(erpl_edi_pdf_text, pdf, options, None, std::ptr::null_mut())
        .map(|v| v.into_iter().map(|b| String::from_utf8(b).unwrap()).collect())
}

fn pages(pdf: &[u8], options: &str) -> Result<Vec<Vec<u8>>, Fail> {
    call_with(erpl_edi_pdf_pages, pdf, options, None, std::ptr::null_mut())
}

fn decode(png_bytes: &[u8]) -> (u32, u32) {
    let mut r = png::Decoder::new(std::io::Cursor::new(png_bytes)).read_info().expect("a PNG header");
    let mut buf = vec![0; r.output_buffer_size().unwrap()];
    let info = r.next_frame(&mut buf).expect("the PNG decodes");
    (info.width, info.height)
}

fn qpdf_pages(rel: &str) -> usize {
    let o = std::process::Command::new(common::tool("qpdf")).arg("--show-npages").arg(repo(rel)).output().unwrap();
    String::from_utf8(o.stdout).unwrap().trim().parse().unwrap()
}

#[test]
fn text_of_the_stripped_invoice_through_the_helper() {
    let t = text(&read(STRIPPED), &opts(json!({}))).unwrap_or_else(|e| panic!("{e:?}"));
    assert_eq!(t.len(), qpdf_pages(STRIPPED));
    // pdftotext prints all of these; "104,90" with a decimal comma (and never "104.90").
    for needle in ["F20260023", "LE FOURNISSEUR", "104,90", "NET A PAYER", "FR20 1254 2547 2569 8542 5874 698"] {
        assert!(t[0].contains(needle), "{needle:?} missing:\n{}", t[0]);
    }
    assert!(!t[0].contains("104.90"));
}

#[test]
fn pages_of_the_stripped_invoice_through_the_helper() {
    let p = pages(&read(STRIPPED), &opts(json!({}))).unwrap_or_else(|e| panic!("{e:?}"));
    assert_eq!(p.len(), qpdf_pages(STRIPPED));
    for png in &p {
        let (w, h) = decode(png);
        assert_eq!((w, h), (1240, 1753));
        assert!(w * h <= 4 * 1024 * 1024 && w.max(h) <= 2000);
    }
    // Options reach the helper: 72 dpi gives 595 x 841.
    let p = pages(&read(STRIPPED), &opts(json!({"dpi": 72}))).unwrap();
    assert_eq!(decode(&p[0]), (595, 841));
}

/// The hostile battery: each file ends in its limit, quickly, and the process carries on.
#[test]
fn hostile_pdfs_end_in_their_limit() {
    let cases: [(&str, &str, Option<&str>, Option<&str>); 7] = [
        // (file, expected text outcome, expected pages limit cause or None = Ok)
        ("image_bomb.pdf", "", Some("image"), Some("image")),
        ("smask_bomb.pdf", "", Some("image"), Some("image")),
        ("xobject_recursion.pdf", "", Some("operations"), Some("operations")),
        ("xobject_fanout.pdf", "", Some("operations"), Some("operations")),
        ("huge_mediabox.pdf", "HUGE PAGE 4711", None, Some("page_size")),
        ("many_pages.pdf", "", Some("pages"), Some("pages")),
        ("broken_font.pdf", "Helvetica 0815", None, None),
    ];
    for (file, needle, text_cause, pages_cause) in cases {
        let bytes = read(&format!("test/data/hostile/pdf_render/{file}"));
        let t0 = Instant::now();
        match (text(&bytes, &opts(json!({}))), text_cause) {
            (Ok(t), None) => assert!(t[0].contains(needle), "{file}: {t:?}"),
            (Err(e), Some(c)) => {
                assert_eq!((e.status, e.rule.as_str(), e.cause.as_str()), (ERPL_PDF_LIMIT, "llm.limit", c), "{file}: {e:?}")
            }
            (r, want) => panic!("{file} text: {r:?}, wanted {want:?}"),
        }
        let t1 = Instant::now();
        match (pages(&bytes, &opts(json!({}))), pages_cause) {
            (Ok(p), None) => assert!(!p.is_empty(), "{file}"),
            (Err(e), Some(c)) => {
                assert_eq!((e.status, e.rule.as_str(), e.cause.as_str()), (ERPL_PDF_LIMIT, "llm.limit", c), "{file}: {e:?}")
            }
            (r, want) => panic!("{file} pages: {r:?}, wanted {want:?}"),
        }
        // Well inside the helper's CPU limits (10 s text, 30 s pages).
        eprintln!("{file}: text {:?}, pages {:?}", t1 - t0, t1.elapsed());
        assert!(t1 - t0 < Duration::from_secs(8) && t1.elapsed() < Duration::from_secs(8), "{file} too slow");
    }
}

#[test]
fn limits_from_the_options() {
    let b = read(STRIPPED);
    let e = pages(&b, &opts(json!({"max_total_pixels": 1_000_000}))).unwrap_err();
    assert_eq!((e.status, e.cause.as_str()), (ERPL_PDF_LIMIT, "pixels"), "{e:?}");
    let e = pages(&b, &opts(json!({"max_output_bytes": 1000}))).unwrap_err();
    assert_eq!((e.status, e.cause.as_str()), (ERPL_PDF_LIMIT, "output"), "{e:?}");
    let e = text(&b, &opts(json!({"max_output_bytes": 100}))).unwrap_err();
    assert_eq!((e.status, e.cause.as_str()), (ERPL_PDF_LIMIT, "text"), "{e:?}");
    let many = read("test/data/hostile/pdf_render/many_pages.pdf");
    assert_eq!(text(&many, &opts(json!({"max_pages": 1000}))).unwrap()[999].trim(), "Page 1000");
    let e = text(&many, &opts(json!({"max_pages": 999}))).unwrap_err();
    assert!(e.message.contains("1000 pages, more than the limit of 999"), "{e:?}");
    // Bad options are a bug of the caller.
    for bad in [json!({"max_pages": 0}), json!({"dpi": "150"}), json!({"nope": 1})] {
        let e = text(&b, &opts(bad.clone())).unwrap_err();
        assert_eq!(e.status, ERPL_PDF_INTERNAL, "{bad}: {e:?}");
    }
    let e = text(&b, &json!({"helper_dir": "relative/dir"}).to_string()).unwrap_err();
    assert_eq!((e.status, e.cause.as_str()), (ERPL_PDF_FAILED, "helper"), "{e:?}");
}

#[test]
fn an_oversized_pdf_is_a_limit_before_the_helper_is_needed() {
    // 64 MiB + 1 byte: llm.limit (pdf_size), so it is never sent, also when no helper directory is configured
    // (crew review F1: the size check ran after the options and was skipped without one).
    let big = vec![b' '; (64 << 20) + 1];
    for options in [json!({"helper_dir": ""}).to_string(), opts(json!({}))] {
        let e = text(&big, &options).unwrap_err();
        assert_eq!((e.status, e.cause.as_str()), (ERPL_PDF_LIMIT, "pdf_size"), "{options}: {e:?}");
        assert!(e.message.contains("67108865 bytes, more than the limit of 64 MiB"), "{e:?}");
        let e = pages(&big, &options).unwrap_err();
        assert_eq!((e.status, e.cause.as_str()), (ERPL_PDF_LIMIT, "pdf_size"), "{options}: {e:?}");
    }
}

#[test]
fn unreadable_pdfs_are_llm_render_not_a_crash() {
    for (name, bytes) in [("garbage", b"%PDF-1.7\nthis is not a PDF".to_vec()), ("empty", Vec::new())] {
        for r in [text(&bytes, &opts(json!({}))).map(|_| ()), pages(&bytes, &opts(json!({}))).map(|_| ())] {
            let e = r.unwrap_err();
            assert_eq!((e.status, e.rule.as_str(), e.cause.as_str()), (ERPL_PDF_FAILED, "llm.render", "pdf"), "{name}: {e:?}");
        }
    }
    let enc = repo("test/data/hostile/pdf/encrypted.pdf");
    if enc.exists() {
        let e = text(&std::fs::read(enc).unwrap(), &opts(json!({}))).unwrap_err();
        assert_eq!(e.status, ERPL_PDF_FAILED, "{e:?}");
    }
}

#[test]
fn a_panic_inside_the_call_is_internal() {
    let e = text(&read(STRIPPED), &opts(json!({"test_panic": true}))).unwrap_err();
    assert_eq!(e.status, ERPL_PDF_INTERNAL);
    assert!(e.message.contains("test_panic"), "{e:?}");
}

static POLLS: AtomicUsize = AtomicUsize::new(0);

unsafe extern "C" fn cancel_after_flag(ctx: *mut c_void) -> i32 {
    POLLS.fetch_add(1, Ordering::SeqCst);
    let flag = &*(ctx as *const AtomicBool);
    flag.load(Ordering::SeqCst) as i32
}

/// DuckDB's interrupt: the cancel callback kills the helper within about 100 ms, and the call says so.
#[test]
fn cancel_kills_the_helper() {
    // Pages of a 1000-page PDF at full limits take several seconds in the helper: long enough to interrupt.
    let many = read("test/data/hostile/pdf_render/many_pages.pdf");
    let o = opts(json!({"max_pages": 1000, "max_total_pixels": 10_000_000_000u64, "dpi": 600}));
    let flag = AtomicBool::new(false);
    std::thread::scope(|s| {
        s.spawn(|| {
            std::thread::sleep(Duration::from_millis(700));
            flag.store(true, Ordering::SeqCst);
        });
        let t0 = Instant::now();
        let e = call_with(erpl_edi_pdf_pages, &many, &o, Some(cancel_after_flag), &flag as *const _ as *mut c_void)
            .unwrap_err();
        let took = t0.elapsed();
        assert_eq!((e.status, e.rule.as_str(), e.cause.as_str()), (ERPL_PDF_CANCELLED, "llm.cancelled", "cancelled"), "{e:?}");
        assert!(took < Duration::from_millis(700 + 600), "cancelled after {took:?}");
    });
    assert!(POLLS.load(Ordering::SeqCst) >= 3);
    // The helper does not linger: the next call works.
    assert!(text(&read(STRIPPED), &opts(json!({}))).is_ok());
}
