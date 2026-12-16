//! erpl-edi-render-helper: renders an own Typst template in a separate, resource-limited process
//! (ADR 0007 decision 5). The parent (erpl-edi-rs) sets the OS limits before this process runs any template code.
//!
//! stdin: one framed request (erpl_edi_render::frame), bounded reads.
//! stdout: the page PDF (PDF/A-3b, not packaged) on success, exit code 0.
//! stderr + exit code on failure: 2 template error, 3 missing glyph, 4 export error, 5 bad request.
//! Crashes (stack overflow, out of memory, CPU limit) end the process by signal or abort; the parent classifies them.

use std::io::{Read, Write};

use erpl_edi_render::frame::{self, Request};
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
    let req = Request::read_from(&mut stdin).unwrap_or_else(|e| fail(frame::EXIT_REQUEST, &e));
    // Nothing more may come; do not keep reading.
    let mut probe = [0u8; 1];
    if matches!(stdin.read(&mut probe), Ok(n) if n > 0) {
        fail(frame::EXIT_REQUEST, "trailing bytes after the request");
    }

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
