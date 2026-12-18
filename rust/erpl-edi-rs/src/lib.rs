//! Rust side of erpl_edi: the ZUGFeRD / Factur-X PDF writer behind the C ABI in `include/erpl_edi_rs.h`
//! (ADR 0007). Rust never sees DuckDB.
//!
//! Flow of `erpl_edi_render_pdf`: options → invoice JSON less the `dropped` paths → logo check → line limit → view
//! model (labels and formatting in Rust) → glyph pre-check over every invoice string → render (bundled template
//! in-process, own template in the guarded helper) → package (XML attachment + Factur-X XMP) → package check.

pub mod bounds;
pub mod fmt;
pub mod fonts;
pub mod helper;
pub mod labels;
pub mod logo;
pub mod model;
pub mod options;
pub mod package;
pub mod pdfread;
pub mod view;

use std::panic::{catch_unwind, AssertUnwindSafe};
use std::path::Path;

use erpl_edi_render::frame::Request;
use erpl_edi_render::{Page, RenderError};
use serde_json::{json, Value};
use typst::foundations::Bytes;

/// Version of the C ABI between the C++ shell and this crate. 2: erpl_edi_render_pdf. 3: erpl_edi_pdf_text,
/// erpl_edi_pdf_pages (ADR 0010 decision 7).
pub const ABI_VERSION: u32 = 3;

pub const ERPL_RENDER_OK: i32 = 0;
pub const ERPL_RENDER_INVOICE: i32 = 1;
pub const ERPL_RENDER_USAGE: i32 = 2;
pub const ERPL_RENDER_INTERNAL: i32 = 3;

/// Limits of the bundled template (ADR 0007 decision 4).
pub const MAX_LINES: usize = 5000;
pub const MAX_OUTPUT: usize = 50 * 1024 * 1024;
/// Own templates: source size (decision 5) and pages.
pub const MAX_TEMPLATE: usize = 256 * 1024;
pub const MAX_TEMPLATE_PAGES: usize = 1000;

const BUNDLED_TEMPLATE: &str = include_str!("../templates/invoice.typ");

/// A failed render: status, rule, model path and message (the error_json of the header).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Failure {
    pub status: i32,
    pub rule: &'static str,
    pub location: String,
    pub message: String,
}

impl Failure {
    pub fn usage(msg: impl Into<String>) -> Failure {
        Failure { status: ERPL_RENDER_USAGE, rule: "write.usage", location: String::new(), message: msg.into() }
    }
    pub fn value(loc: impl Into<String>, msg: impl Into<String>) -> Failure {
        Failure { status: ERPL_RENDER_INVOICE, rule: "write.value", location: loc.into(), message: msg.into() }
    }
    pub fn limit(loc: impl Into<String>, msg: impl Into<String>) -> Failure {
        Failure { status: ERPL_RENDER_INVOICE, rule: "write.limit", location: loc.into(), message: msg.into() }
    }
    pub fn template(msg: impl Into<String>) -> Failure {
        Failure { status: ERPL_RENDER_INVOICE, rule: "write.template", location: "template".into(), message: msg.into() }
    }
    pub fn internal(msg: impl Into<String>) -> Failure {
        Failure { status: ERPL_RENDER_INTERNAL, rule: "write.internal", location: String::new(), message: msg.into() }
    }
    pub fn to_json(&self) -> String {
        json!({"rule": self.rule, "location": self.location, "message": self.message}).to_string()
    }
}

/// Renders one ZUGFeRD / Factur-X PDF (the safe Rust entry point behind `erpl_edi_render_pdf`).
pub fn render_pdf(xml: &[u8], invoice_json: &[u8], options_json: &[u8], template: &[u8], logo: &[u8]) -> Result<Vec<u8>, Failure> {
    let opts = options::parse(options_json)?;
    if opts.test_panic {
        panic!("test_panic: a panic forced inside erpl_edi_render_pdf");
    }
    // The checks below are the C++ side's contract (it writes the XML, the logo type and the dropped paths): a
    // violation is a bug, write.internal. write.usage is only for the options a user chose.
    if xml.is_empty() {
        return Err(Failure::internal("xml is empty: the CII invoice to embed is required"));
    }
    if std::str::from_utf8(xml).is_err() {
        return Err(Failure::internal("xml is not UTF-8"));
    }
    // The C++ side writes the XML for the profile; a GuidelineID of another profile is a bug (backstop, decision 2).
    package::guideline(xml, opts.profile).map_err(|e| Failure::internal(format!("package check: {e}")))?;
    if !logo.is_empty() && opts.logo_type.is_none() {
        return Err(Failure::internal("logo_type (png, jpeg or svg) is required when a logo is given"));
    }
    if !template.is_empty() && opts.helper_dir.as_deref().unwrap_or("").is_empty() {
        // The C++ side always passes one (erpl_edi_helper_dir or the per-user cache directory).
        return Err(Failure::template(format!(
            "no helper directory: own templates run in a helper program written to a private directory; {}",
            helper::SET_HELPER_DIR
        )));
    }
    if let Some(d) = opts.helper_dir.as_deref().filter(|d| !template.is_empty() && !Path::new(d).is_absolute()) {
        return Err(Failure::usage(format!("helper_dir {d} is not an absolute path; {}", helper::SET_HELPER_DIR)));
    }

    let mut inv: Value =
        serde_json::from_slice(invoice_json).map_err(|e| Failure::internal(format!("invoice_json is not valid JSON: {e}")))?;
    if !inv.is_object() {
        return Err(Failure::internal("invoice_json is not a JSON object"));
    }
    let bad = model::remove_dropped(&mut inv, &opts.dropped);
    if !bad.is_empty() {
        return Err(Failure::internal(format!("dropped holds paths that are not model paths: {}", bad.join(", "))));
    }

    let logo_file = match (opts.logo_type, logo.is_empty()) {
        (Some(t), false) => {
            logo::check(logo, t)?;
            Some((logo::virtual_path(t), logo))
        }
        _ => None,
    };

    let lines = inv.get("lines").and_then(Value::as_array).map_or(0, Vec::len);
    if lines > MAX_LINES {
        return Err(Failure::limit(
            "lines",
            format!("the invoice has {lines} lines, more than the limit of {MAX_LINES} lines for one PDF"),
        ));
    }

    bounds::check(&inv)?;

    let vo = view::ViewOptions {
        lang: opts.lang,
        profile: opts.profile,
        accent: opts.accent.as_deref(),
        footer: opts.footer.as_deref(),
        logo_path: logo_file.map(|(p, _)| p),
    };
    let mut view = view::build(&inv, &vo);
    let date = view.issue_date.ok_or_else(|| {
        Failure::value("issue_date", "the invoice has no valid issue date (YYYY-MM-DD); the PDF is dated with it")
    })?;
    bounds::check_words(&view.sources)?;
    let mut need = fonts::precheck(&view.sources)?;
    let template_src = if template.is_empty() {
        None
    } else {
        if template.len() > MAX_TEMPLATE {
            return Err(Failure::limit(
                "template",
                format!("the template has {} bytes, more than the limit of 256 KB", template.len()),
            ));
        }
        let s = std::str::from_utf8(template).map_err(|_| Failure::template("the template is not UTF-8"))?;
        if let Some((c, line)) = fonts::first_uncovered(s) {
            return Err(Failure::value(
                "template",
                format!(
                    "the template contains U+{:04X} '{c}' (line {line}), which none of the bundled fonts can display",
                    c as u32
                ),
            ));
        }
        need.cjk |= fonts::needs_cjk(s);
        Some(s)
    };
    if let Value::Object(m) = &mut view.json {
        m.insert("fonts".into(), json!(fonts::families(need.cjk)));
    }
    let view_json = view.json.to_string();
    bounds::check_view(&view_json)?;
    let ident = helper::sha256_hex(xml)[..32].to_string();

    let page_pdf = match template_src {
        None => {
            let page = Page {
                template: BUNDLED_TEMPLATE,
                inputs: vec![("view".into(), view_json)],
                files: logo_file.map(|(p, b)| vec![(p.to_string(), Bytes::new(b.to_vec()))]).unwrap_or_default(),
                fonts: fonts::world_fonts(need.cjk),
                ident,
                date,
            };
            let result = erpl_edi_render::render(page);
            // Decision 9: bound Typst's memoisation after every in-process render.
            erpl_edi_render::comemo::evict(0);
            match result {
                Ok(r) => r.pdf,
                Err(RenderError::Glyph { text, message }) => return Err(glyph_failure(&view.sources, &text, &message)),
                Err(RenderError::Template(m)) | Err(RenderError::Export(m)) => {
                    return Err(Failure::internal(format!("the bundled template failed: {m}")))
                }
            }
        }
        Some(src) => {
            let mut fonts_raw: Vec<Vec<u8>> = fonts::base_files().iter().map(|b| b.to_vec()).collect();
            if need.cjk {
                fonts_raw.push(fonts::cjk_bytes().to_vec());
            }
            let req = Request {
                template: src.to_string(),
                inputs: vec![("view".into(), view_json)],
                files: logo_file.map(|(p, b)| vec![(p.to_string(), b.to_vec())]).unwrap_or_default(),
                fonts: fonts_raw,
                ident,
                date,
            };
            let dir = opts.helper_dir.as_deref().unwrap_or_default();
            let pdf = match helper::render(Path::new(dir), &req, MAX_OUTPUT as u64)? {
                helper::Outcome::Pdf(p) => p,
                helper::Outcome::Glyph(text, message) => {
                    let mut f = glyph_failure(&view.sources, &text, &message);
                    if f.location.is_empty() {
                        f.location = "template".into();
                    }
                    return Err(f);
                }
            };
            let pages = lopdf::Document::load_mem(&pdf)
                .map_err(|e| Failure::template(format!("the template's PDF cannot be read: {e}")))?
                .get_pages()
                .len();
            if pages > MAX_TEMPLATE_PAGES {
                return Err(Failure::limit(
                    "template",
                    format!("the template produced {pages} pages, more than the limit of {MAX_TEMPLATE_PAGES}"),
                ));
            }
            pdf
        }
    };
    if page_pdf.len() > MAX_OUTPUT {
        return Err(Failure::limit("", format!("the PDF would have {} bytes, more than the limit of 50 MB", page_pdf.len())));
    }
    let own = template_src.is_some();
    let pdf = package::package(&page_pdf, xml, opts.profile, date).map_err(|e| {
        if own {
            Failure::template(format!("the template's PDF cannot be packaged: {e}"))
        } else {
            Failure::internal(e)
        }
    })?;
    package::check(&pdf, opts.profile, xml).map_err(|e| {
        if own {
            Failure::template(format!("the packaged PDF fails the package check: {e}"))
        } else {
            Failure::internal(format!("package check: {e}"))
        }
    })?;
    if pdf.len() > MAX_OUTPUT {
        return Err(Failure::limit("", format!("the PDF has {} bytes, more than the limit of 50 MB", pdf.len())));
    }
    Ok(pdf)
}

/// krilla's PDF/A refusal (backstop of the pre-check): name the field whose text holds the character.
fn glyph_failure(sources: &[(String, String)], text: &str, message: &str) -> Failure {
    let ch = text.chars().next();
    let location = sources
        .iter()
        .find(|(_, s)| !text.is_empty() && (s.contains(text) || ch.is_some_and(|c| s.contains(c))))
        .map(|(p, _)| p.clone())
        .unwrap_or_default();
    let cp = ch.map(|c| format!(" U+{:04X}", c as u32)).unwrap_or_default();
    Failure::value(location, format!("a character{cp} cannot be displayed with the bundled fonts: {message}"))
}

// ------------------------------------------------------------------------------------------------------ C ABI ----

/// Borrowed by the callee for the duration of the call. ptr may be NULL when len is 0.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct ErplBufIn {
    pub ptr: *const u8,
    pub len: usize,
}

/// Owned by Rust; released only through erpl_edi_free_buf.
#[repr(C)]
pub struct ErplBufOut {
    pub ptr: *mut u8,
    pub len: usize,
}

impl ErplBufIn {
    /// # Safety
    /// ptr must be valid for len bytes, or len 0.
    unsafe fn slice<'a>(self) -> &'a [u8] {
        if self.len == 0 || self.ptr.is_null() {
            &[]
        } else {
            std::slice::from_raw_parts(self.ptr, self.len)
        }
    }
}

fn give(v: Vec<u8>) -> ErplBufOut {
    let b = v.into_boxed_slice();
    let len = b.len();
    if len == 0 {
        return ErplBufOut { ptr: std::ptr::null_mut(), len: 0 };
    }
    ErplBufOut { ptr: Box::into_raw(b) as *mut u8, len }
}

/// Version of the C ABI. 2: erpl_edi_render_pdf. 3: erpl_edi_pdf_text, erpl_edi_pdf_pages.
#[no_mangle]
pub extern "C" fn erpl_edi_rs_abi_version() -> u32 {
    ABI_VERSION
}

fn panic_message(p: &(dyn std::any::Any + Send)) -> String {
    if let Some(s) = p.downcast_ref::<&str>() {
        s.to_string()
    } else if let Some(s) = p.downcast_ref::<String>() {
        s.clone()
    } else {
        "a panic without a message".into()
    }
}

/// See include/erpl_edi_rs.h.
///
/// # Safety
/// Every input buffer must be valid for its length; `pdf` and `error_json` must be NULL or valid for writes.
#[no_mangle]
pub unsafe extern "C" fn erpl_edi_render_pdf(
    xml: ErplBufIn,
    invoice_json: ErplBufIn,
    options_json: ErplBufIn,
    template_src: ErplBufIn,
    logo: ErplBufIn,
    pdf: *mut ErplBufOut,
    error_json: *mut ErplBufOut,
) -> i32 {
    if !pdf.is_null() {
        pdf.write(ErplBufOut { ptr: std::ptr::null_mut(), len: 0 });
    }
    if !error_json.is_null() {
        error_json.write(ErplBufOut { ptr: std::ptr::null_mut(), len: 0 });
    }
    if pdf.is_null() || error_json.is_null() {
        return ERPL_RENDER_USAGE;
    }
    let result = catch_unwind(AssertUnwindSafe(|| {
        render_pdf(xml.slice(), invoice_json.slice(), options_json.slice(), template_src.slice(), logo.slice())
    }));
    let outcome = match result {
        Ok(r) => r,
        Err(p) => {
            // A panic may leave Typst's caches half-filled; drop them.
            let _ = catch_unwind(|| erpl_edi_render::comemo::evict(0));
            Err(Failure::internal(format!("panic inside erpl_edi_render_pdf: {}", panic_message(p.as_ref()))))
        }
    };
    // Building the outputs must not unwind into C either.
    let written = catch_unwind(AssertUnwindSafe(|| match outcome {
        Ok(bytes) => {
            pdf.write(give(bytes));
            ERPL_RENDER_OK
        }
        Err(f) => {
            error_json.write(give(f.to_json().into_bytes()));
            f.status
        }
    }));
    written.unwrap_or(ERPL_RENDER_INTERNAL)
}

/// The cancel callback of the PDF calls: non-zero = stop. Called from the calling thread, every 100 ms.
pub type ErplCancelFn = Option<unsafe extern "C" fn(ctx: *mut std::ffi::c_void) -> i32>;

/// Shared by erpl_edi_pdf_text and erpl_edi_pdf_pages.
unsafe fn pdf_call(
    kind: erpl_edi_render::frame::PdfKind,
    pdf: ErplBufIn,
    options_json: ErplBufIn,
    cancel: ErplCancelFn,
    cancel_ctx: *mut std::ffi::c_void,
    result: *mut ErplBufOut,
    error_json: *mut ErplBufOut,
) -> i32 {
    use erpl_edi_render::frame::PdfKind;
    use pdfread::{PdfFailure, ERPL_PDF_INTERNAL, ERPL_PDF_OK};
    if !result.is_null() {
        result.write(ErplBufOut { ptr: std::ptr::null_mut(), len: 0 });
    }
    if !error_json.is_null() {
        error_json.write(ErplBufOut { ptr: std::ptr::null_mut(), len: 0 });
    }
    if result.is_null() || error_json.is_null() {
        return ERPL_PDF_INTERNAL;
    }
    let mut poll = || match cancel {
        Some(f) => f(cancel_ctx) != 0,
        None => false,
    };
    let outcome = catch_unwind(AssertUnwindSafe(|| {
        let items = match kind {
            PdfKind::Text => pdfread::pdf_text(pdf.slice(), options_json.slice(), &mut poll)
                .map(|t| t.into_iter().map(String::into_bytes).collect()),
            PdfKind::Pages => pdfread::pdf_pages(pdf.slice(), options_json.slice(), &mut poll),
        }?;
        let mut out = Vec::new();
        erpl_edi_render::frame::write_items(&mut out, &items).map_err(|e| PdfFailure::internal(e.to_string()))?;
        Ok(out)
    }))
    .unwrap_or_else(|p| {
        Err(PdfFailure::internal(format!("panic inside erpl_edi_pdf_{}: {}", kind.name(), panic_message(p.as_ref()))))
    });
    let written = catch_unwind(AssertUnwindSafe(|| match outcome {
        Ok(bytes) => {
            result.write(give(bytes));
            ERPL_PDF_OK
        }
        Err(f) => {
            error_json.write(give(f.to_json().into_bytes()));
            f.status
        }
    }));
    written.unwrap_or(ERPL_PDF_INTERNAL)
}

/// See include/erpl_edi_rs.h.
///
/// # Safety
/// Every input buffer must be valid for its length; `result` and `error_json` must be NULL or valid for writes;
/// `cancel` (if not NULL) must be callable with `cancel_ctx` from this thread for the duration of the call.
#[no_mangle]
pub unsafe extern "C" fn erpl_edi_pdf_text(
    pdf: ErplBufIn,
    options_json: ErplBufIn,
    cancel: ErplCancelFn,
    cancel_ctx: *mut std::ffi::c_void,
    result: *mut ErplBufOut,
    error_json: *mut ErplBufOut,
) -> i32 {
    pdf_call(erpl_edi_render::frame::PdfKind::Text, pdf, options_json, cancel, cancel_ctx, result, error_json)
}

/// See include/erpl_edi_rs.h.
///
/// # Safety
/// As erpl_edi_pdf_text.
#[no_mangle]
pub unsafe extern "C" fn erpl_edi_pdf_pages(
    pdf: ErplBufIn,
    options_json: ErplBufIn,
    cancel: ErplCancelFn,
    cancel_ctx: *mut std::ffi::c_void,
    result: *mut ErplBufOut,
    error_json: *mut ErplBufOut,
) -> i32 {
    pdf_call(erpl_edi_render::frame::PdfKind::Pages, pdf, options_json, cancel, cancel_ctx, result, error_json)
}

/// Releases a buffer returned by this crate. A zeroed buffer is fine.
///
/// # Safety
/// `buf` must come from this crate and be released once.
#[no_mangle]
pub unsafe extern "C" fn erpl_edi_free_buf(buf: ErplBufOut) {
    if buf.ptr.is_null() || buf.len == 0 {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| {
        drop(Box::from_raw(std::ptr::slice_from_raw_parts_mut(buf.ptr, buf.len)));
    }));
}
