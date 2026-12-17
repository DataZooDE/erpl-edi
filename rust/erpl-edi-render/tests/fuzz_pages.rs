//! Mutation fuzzing of the `text` and `pages` kinds (ADR 0010 decision 7), in-process: seeds from
//! test/fuzz/corpus/helper_pages (the hostile PDFs of scripts/gen_hostile_pdf_render.py and a real invoice page),
//! deterministic byte mutations plus PDF-aware splices. pdf::text and pdf::pages must only ever return Ok, a limit or
//! Unreadable: a caught hayro panic (PdfError::Panic) fails the test, as does a call slower than 9 s (the helper's
//! own budget stops `text` at 9 s, `pages` at 29 s).
//! ERPL_EDI_FUZZ_ITERS sets the number of mutations (default 100, ~15 s); a failing input is written to
//! test/fuzz/crashes/helper_pages/ and named in the panic.

use std::path::PathBuf;
use std::time::{Duration, Instant};

use erpl_edi_render::frame::PdfLimits;
use erpl_edi_render::pdf::{self, PdfError};

fn repo() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../..")
}

/// xorshift64*: deterministic, so a failure reproduces from the iteration number.
struct Rng(u64);
impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 >> 12;
        self.0 ^= self.0 << 25;
        self.0 ^= self.0 >> 27;
        self.0.wrapping_mul(0x2545_F491_4F6C_DD1D)
    }
    fn below(&mut self, n: usize) -> usize {
        if n == 0 {
            0
        } else {
            (self.next() % n as u64) as usize
        }
    }
}

const TOKENS: &[&[u8]] = &[
    b" /X Do",
    b" q 1 0 0 1 0 0 cm",
    b" Q",
    b" BT /F1 9999 Tf (A) Tj ET",
    b" 0 0 1 1 re W n",
    b"/Width 99999 ",
    b"/Height 0 ",
    b"/BitsPerComponent 16 ",
    b"/MediaBox [0 0 1e30 -5] ",
    b"/Rotate 90 ",
    b"/Filter /DCTDecode ",
    b"/Filter /JBIG2Decode ",
    b"/Filter /JPXDecode ",
    b"/Filter /CCITTFaxDecode ",
    b"/Length 99999999 ",
    b"/SMask 6 0 R ",
    b"/ColorSpace /DeviceN ",
    b"/Subtype /Type3 ",
    b"endstream",
    b"endobj",
    b"<<",
    b">>",
    b"[",
    b"]",
    b"(",
    b"\\",
];

fn mutate(rng: &mut Rng, seed: &[u8]) -> Vec<u8> {
    let mut b = seed.to_vec();
    for _ in 0..1 + rng.below(4) {
        let at = rng.below(b.len() + 1);
        match rng.below(4) {
            0 if !b.is_empty() => {
                let i = rng.below(b.len());
                b[i] = rng.next() as u8;
            }
            1 => {
                let t = TOKENS[rng.below(TOKENS.len())];
                b.splice(at..at, t.iter().copied());
            }
            2 if !b.is_empty() => {
                let end = (at + rng.below(64)).min(b.len());
                b.drain(at..end);
            }
            _ => {
                // Replace a number with an extreme one.
                let n: &[u8] = [&b"0"[..], b"-1", b"4294967296", b"1e308", b"65536"][rng.below(5)];
                b.splice(at..at, n.iter().copied());
            }
        }
    }
    b
}

#[test]
fn mutated_pdfs_never_panic_hayro() {
    let dir = repo().join("test/fuzz/corpus/helper_pages");
    let mut seeds: Vec<(String, Vec<u8>)> = std::fs::read_dir(&dir)
        .unwrap_or_else(|e| panic!("{}: {e}", dir.display()))
        .map(|e| e.unwrap().path())
        .map(|p| (p.file_name().unwrap().to_string_lossy().to_string(), std::fs::read(&p).unwrap()))
        .collect();
    seeds.sort();
    assert!(seeds.len() >= 7, "seeds: {}", seeds.len());
    // Limit stops unwind with pdf::LimitHit; keep them quiet as the helper does.
    let default_hook = std::panic::take_hook();
    std::panic::set_hook(Box::new(move |info| {
        if !pdf::is_limit_hit(info.payload()) {
            default_hook(info);
        }
    }));
    let iters: usize = std::env::var("ERPL_EDI_FUZZ_ITERS").ok().and_then(|v| v.parse().ok()).unwrap_or(100);
    // Small pages keep the run short; every other limit is the default.
    let lim = PdfLimits { dpi: 36, ..PdfLimits::default() };
    let mut rng = Rng(0x5eed_1234_abcd_ef01);
    let mut outcomes = [0usize; 3];
    for i in 0..seeds.len() + iters {
        let (name, input) = if i < seeds.len() {
            (seeds[i].0.clone(), seeds[i].1.clone())
        } else {
            let (n, s) = &seeds[rng.below(seeds.len())];
            (format!("{n}#{i}"), mutate(&mut rng, s))
        };
        for kind in ["text", "pages"] {
            let t0 = Instant::now();
            let r = if kind == "text" { pdf::text(&input, &lim).map(|_| ()) } else { pdf::pages(&input, &lim).map(|_| ()) };
            let took = t0.elapsed();
            let bad = match &r {
                Ok(()) => {
                    outcomes[0] += 1;
                    None
                }
                Err(PdfError::Limit(..)) | Err(PdfError::Unreadable(_)) => {
                    outcomes[if matches!(r, Err(PdfError::Limit(..))) { 1 } else { 2 }] += 1;
                    None
                }
                Err(PdfError::Panic(m)) => Some(format!("hayro panicked: {m}")),
            };
            let bad = bad.or_else(|| (took > Duration::from_secs(9)).then(|| format!("took {took:?}")));
            if let Some(why) = bad {
                let out = repo().join("test/fuzz/crashes/helper_pages");
                std::fs::create_dir_all(&out).unwrap();
                let file = out.join(format!("{}.pdf", name.replace(['#', '/'], "_")));
                std::fs::write(&file, &input).unwrap();
                panic!("{kind} on {name}: {why}; input saved to {}", file.display());
            }
        }
    }
    eprintln!("fuzz_pages: ok {}, limit {}, unreadable {}", outcomes[0], outcomes[1], outcomes[2]);
}
