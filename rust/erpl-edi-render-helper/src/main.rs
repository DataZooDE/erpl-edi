//! erpl-edi-render-helper: renders an own Typst template in a separate, resource-limited process
//! (ADR 0007 decision 5). The parent (erpl-edi-rs) sets the OS limits before this process runs any template code.
//!
//! It also serves the `text` and `pages` kinds of ADR 0010 decision 7 (a PDF's text layer and page images, hayro).
//!
//! stdin: one framed request (erpl_edi_render::frame), bounded reads.
//! stdout: `render`: the page PDF (PDF/A-3b, not packaged) on success, exit code 0. `text` / `pages`: the page list
//! (frame::write_items: UTF-8 texts or PNGs).
//! stderr + exit code on failure: 2 template error, 3 missing glyph, 4 export error, 5 bad request; for `text` /
//! `pages` 6 limit ("cause\tmessage"), 7 unreadable PDF, 8 caught panic, 9 the time budget ran out.
//! Crashes (stack overflow, out of memory, CPU limit) end the process by signal or abort; the parent classifies them.

use std::io::{Read, Write};

use erpl_edi_render::frame::{self, Job, PdfJob, PdfKind, Request};
use erpl_edi_render::pdf::{self, PdfError};
use erpl_edi_render::{fonts_from, render, Page, RenderError, TypstBytes};

/// Stack of the render thread: deep but legal content nesting needs it (bound-spike k1/k2), and making it explicit
/// keeps the behaviour the same on Linux, macOS and Windows (whose main-thread stacks differ).
const RENDER_STACK: usize = 256 * 1024 * 1024;

fn fail(code: i32, msg: &str) -> ! {
    let _ = writeln!(std::io::stderr(), "{msg}");
    std::process::exit(code)
}

fn main() {
    // Layout parallelism: few threads, so CPU time and address space stay within the parent's limits.
    let _ = rayon::ThreadPoolBuilder::new().num_threads(2).stack_size(16 * 1024 * 1024).build_global();

    let mut stdin = std::io::stdin().lock();
    let job = Job::read_from(&mut stdin).unwrap_or_else(|e| fail(frame::EXIT_REQUEST, &e));
    // Nothing more may come; do not keep reading.
    let mut probe = [0u8; 1];
    if matches!(stdin.read(&mut probe), Ok(n) if n > 0) {
        fail(frame::EXIT_REQUEST, "trailing bytes after the request");
    }
    match job {
        Job::Render(req) => render_job(req),
        Job::Pdf(job) => pdf_job(job),
    }
}

/// `text` / `pages`: hayro on a worker thread under catch_unwind (erpl_edi_render::pdf), plus the helper's own time
/// budget, so a slow PDF ends with EXIT_TIME before the parent's CPU and wall-clock limits kill it.
fn pdf_job(job: PdfJob) -> ! {
    // A limit stops hayro by unwinding with pdf::LimitHit; that is not worth a panic message on stderr.
    let default_hook = std::panic::take_hook();
    std::panic::set_hook(Box::new(move |info| {
        if !pdf::is_limit_hit(info.payload()) {
            default_hook(info);
        }
    }));
    if job.limits.time_budget_ms > 0 {
        let budget = std::time::Duration::from_millis(job.limits.time_budget_ms);
        let _ = std::thread::Builder::new().name("budget".into()).stack_size(64 * 1024).spawn(move || {
            std::thread::sleep(budget);
            fail(frame::EXIT_TIME, &format!("time\tthe PDF took longer than {} ms", budget.as_millis()))
        });
    }
    let worker = std::thread::Builder::new()
        .name(job.kind.name().into())
        .stack_size(RENDER_STACK)
        .spawn(move || match job.kind {
            PdfKind::Text => pdf::text(&job.pdf, &job.limits).map(|t| t.into_iter().map(String::into_bytes).collect()),
            PdfKind::Pages => pdf::pages(&job.pdf, &job.limits),
        })
        .unwrap_or_else(|e| fail(frame::EXIT_PANIC, &format!("cannot start the {} thread: {e}", "pdf")));
    match worker.join() {
        Ok(Ok(items)) => {
            let mut out = std::io::stdout().lock();
            if frame::write_items(&mut out, &items).is_err() {
                fail(frame::EXIT_PANIC, "cannot write the page list to stdout");
            }
            std::process::exit(0)
        }
        Ok(Err(PdfError::Limit(cause, m))) => fail(frame::EXIT_LIMIT, &format!("{cause}\t{m}")),
        Ok(Err(PdfError::Unreadable(m))) => fail(frame::EXIT_PDF, &m),
        Ok(Err(PdfError::Panic(m))) => fail(frame::EXIT_PANIC, &m),
        Err(_) => fail(frame::EXIT_PANIC, "the PDF reader panicked outside its guard"),
    }
}

fn render_job(req: Request) {
    let worker = std::thread::Builder::new()
        .name("render".into())
        .stack_size(RENDER_STACK)
        .spawn(move || {
            let fonts = req.fonts.into_iter().flat_map(|f| fonts_from(TypstBytes::new(f))).collect();
            let page = Page {
                template: &req.template,
                inputs: req.inputs,
                files: req.files.into_iter().map(|(p, b)| (p, TypstBytes::new(b))).collect(),
                fonts,
                ident: req.ident,
                date: req.date,
            };
            render(page)
        })
        .unwrap_or_else(|e| fail(frame::EXIT_EXPORT, &format!("cannot start the render thread: {e}")));
    match worker.join() {
        Ok(Ok(r)) => {
            let mut out = std::io::stdout().lock();
            if out.write_all(&r.pdf).and_then(|_| out.flush()).is_err() {
                fail(frame::EXIT_EXPORT, "cannot write the PDF to stdout");
            }
        }
        Ok(Err(RenderError::Template(m))) => fail(frame::EXIT_TEMPLATE, &m),
        Ok(Err(RenderError::Glyph { text, message })) => fail(frame::EXIT_GLYPH, &format!("{text}\t{message}")),
        Ok(Err(RenderError::Export(m))) => fail(frame::EXIT_EXPORT, &m),
        Err(_) => std::process::abort(),
    }
}
