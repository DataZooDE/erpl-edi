//! A PDF's text layer and page images for the LLM fallback (ADR 0010 decision 7), read with hayro in the guarded
//! helper process, never in-process. The safe entry points behind `erpl_edi_pdf_text` / `erpl_edi_pdf_pages`.

use std::path::Path;

use erpl_edi_render::frame::{PdfJob, PdfKind, PdfLimits};
use serde_json::{json, Value};

use crate::helper;
use crate::Failure;

pub const ERPL_PDF_OK: i32 = 0;
/// A limit of the request (pages, pixels, output, text, image, operations, page_size, pdf_size): `llm.limit`.
pub const ERPL_PDF_LIMIT: i32 = 1;
/// The helper could not read the PDF (pdf: damaged or encrypted; time, memory, stack, crash, noexec, helper):
/// `llm.render`. A PDF without pages is ERPL_PDF_LIMIT cause pages.
pub const ERPL_PDF_FAILED: i32 = 2;
/// A bug (bad options, a malformed answer, a panic in this crate): `llm.internal`.
pub const ERPL_PDF_INTERNAL: i32 = 3;
/// The cancel callback asked to stop; the helper was killed.
pub const ERPL_PDF_CANCELLED: i32 = 4;

/// A failed `text` / `pages` call: the error_json of the header.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PdfFailure {
    pub status: i32,
    pub rule: &'static str,
    pub cause: &'static str,
    pub message: String,
}

impl PdfFailure {
    pub const LIMIT_CAUSES: [&'static str; 8] =
        ["pages", "pixels", "output", "text", "image", "operations", "page_size", "pdf_size"];

    pub fn limit(cause: &'static str, msg: impl Into<String>) -> PdfFailure {
        PdfFailure { status: ERPL_PDF_LIMIT, rule: "llm.limit", cause, message: msg.into() }
    }
    pub fn failed(cause: &'static str, msg: impl Into<String>) -> PdfFailure {
        PdfFailure { status: ERPL_PDF_FAILED, rule: "llm.render", cause, message: msg.into() }
    }
    pub fn internal(msg: impl Into<String>) -> PdfFailure {
        PdfFailure { status: ERPL_PDF_INTERNAL, rule: "llm.internal", cause: "internal", message: msg.into() }
    }
    pub fn cancelled() -> PdfFailure {
        PdfFailure {
            status: ERPL_PDF_CANCELLED,
            rule: "llm.cancelled",
            cause: "cancelled",
            message: "cancelled; the helper was stopped".into(),
        }
    }
    /// A helper that cannot be installed or started.
    pub fn from_install(f: Failure) -> PdfFailure {
        if f.status == crate::ERPL_RENDER_INTERNAL {
            PdfFailure::internal(f.message)
        } else if f.message.contains("cannot run programs") {
            PdfFailure::failed("noexec", f.message)
        } else {
            PdfFailure::failed("helper", f.message)
        }
    }
    pub fn to_json(&self) -> String {
        json!({"rule": self.rule, "cause": self.cause, "message": self.message}).to_string()
    }
}

/// The options of a call: the helper directory and the limits.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PdfOptions {
    pub helper_dir: String,
    pub limits: PdfLimits,
    pub test_panic: bool,
}

const LIMIT_KEYS: [&str; 10] = [
    "max_pages",
    "dpi",
    "max_edge_px",
    "max_page_pixels",
    "max_total_pixels",
    "max_output_bytes",
    "max_image_pixels",
    "max_drawn_image_pixels",
    "max_operations",
    "max_page_pt",
];

pub fn parse_options(options_json: &[u8]) -> Result<PdfOptions, PdfFailure> {
    let v: Value = serde_json::from_slice(options_json)
        .map_err(|e| PdfFailure::internal(format!("options_json is not valid JSON: {e}")))?;
    let Value::Object(m) = v else { return Err(PdfFailure::internal("options_json is not a JSON object")) };
    let mut o = PdfOptions { helper_dir: String::new(), limits: PdfLimits::default(), test_panic: false };
    for (k, v) in &m {
        match k.as_str() {
            "helper_dir" => {
                o.helper_dir = v.as_str().ok_or_else(|| PdfFailure::internal("helper_dir is not a string"))?.to_string()
            }
            "test_panic" => o.test_panic = v.as_bool().ok_or_else(|| PdfFailure::internal("test_panic is not a boolean"))?,
            k if LIMIT_KEYS.contains(&k) => {
                let n = v.as_u64().ok_or_else(|| PdfFailure::internal(format!("{k} is not a positive integer")))?;
                o.limits.set(k, n).map_err(PdfFailure::internal)?;
            }
            k => return Err(PdfFailure::internal(format!("unknown option {k}"))),
        }
    }
    if o.helper_dir.is_empty() {
        return Err(PdfFailure::failed(
            "helper",
            format!("no helper directory: the PDF is read in a helper program in a private directory; {}", helper::SET_HELPER_DIR),
        ));
    }
    if !Path::new(&o.helper_dir).is_absolute() {
        return Err(PdfFailure::failed(
            "helper",
            format!("helper_dir {} is not an absolute path; {}", o.helper_dir, helper::SET_HELPER_DIR),
        ));
    }
    Ok(o)
}

fn read(kind: PdfKind, pdf: &[u8], options_json: &[u8], cancel: &mut dyn FnMut() -> bool) -> Result<Vec<Vec<u8>>, PdfFailure> {
    // The size first: a PDF over the limit is llm.limit (never sent) also when there is no helper directory.
    if pdf.len() as u64 > erpl_edi_render::frame::MAX_PDF {
        return Err(PdfFailure::limit(
            "pdf_size",
            format!("the PDF has {} bytes, more than the limit of {} MiB", pdf.len(), erpl_edi_render::frame::MAX_PDF >> 20),
        ));
    }
    let o = parse_options(options_json)?;
    if o.test_panic {
        panic!("test_panic: a panic forced inside erpl_edi_pdf_{}", kind.name());
    }
    let job = PdfJob { kind, limits: o.limits, pdf: pdf.to_vec() };
    helper::pdf(Path::new(&o.helper_dir), &job, cancel)
}

/// The text layer of every page (UTF-8, lines separated by '\n').
pub fn pdf_text(pdf: &[u8], options_json: &[u8], cancel: &mut dyn FnMut() -> bool) -> Result<Vec<String>, PdfFailure> {
    let items = read(PdfKind::Text, pdf, options_json, cancel)?;
    // The helper checked UTF-8 already (helper::pdf); a second check costs nothing.
    items
        .into_iter()
        .map(|b| String::from_utf8(b).map_err(|_| PdfFailure::internal("a page text is not UTF-8")))
        .collect()
}

/// Every page as a PNG.
pub fn pdf_pages(pdf: &[u8], options_json: &[u8], cancel: &mut dyn FnMut() -> bool) -> Result<Vec<Vec<u8>>, PdfFailure> {
    read(PdfKind::Pages, pdf, options_json, cancel)
}
