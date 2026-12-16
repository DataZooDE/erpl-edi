//! Mutation fuzzing of the SVG logo check (N10): seeds from test/fuzz/corpus/svg (hostile and legitimate SVGs),
//! deterministic byte mutations plus SVG-aware splices. logo::check must only ever return Ok or a write.value /
//! write.limit failure at "logo": never panic, never another rule, each call within a time bound.
//! ERPL_EDI_FUZZ_ITERS sets the number of mutations (default 3000); a failing input is written to
//! test/fuzz/crashes/svg/ and named in the panic.

use std::panic::{catch_unwind, AssertUnwindSafe};
use std::path::PathBuf;
use std::time::{Duration, Instant};

use erpl_edi_rs::logo;
use erpl_edi_rs::options::LogoType;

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

const TOKENS: &[&str] = &[
    "<use xlink:href=\"#l1\"/>",
    "<use href=\"#a\"/>",
    " marker-mid=\"url(#m1)\"",
    " fill=\"url(#p)\"",
    "<marker id=\"m9\"><use href=\"#l2\"/></marker>",
    "<pattern id=\"q\"><use href=\"#l3\"/></pattern>",
    "<image href=\"data:image/svg+xml;base64,PHN2Zz48dXNlIGhyZWY9IiNhIi8+PC9zdmc+\"/>",
    "<image href=\"data:image/png;base64,iVBORw0KGgo=\"/>",
    "<image href=\"data:,%3Csvg%3E\"/>",
    "<text>",
    "</g>",
    "<g>",
    "<style>*{clip-path:url(#c)}</style>",
    " l1 0 l1 0 l1 0",
    "<!ENTITY a \"aaaa\">",
    "&a;",
    "\"",
    "<",
    ">",
    "#",
    "\u{0}",
    "\u{FEFF}",
];

fn mutate(seed: &[u8], rng: &mut Rng) -> Vec<u8> {
    let mut b = seed.to_vec();
    for _ in 0..1 + rng.below(4) {
        let n = b.len();
        match rng.below(6) {
            0 if n > 0 => {
                let i = rng.below(n);
                b[i] ^= 1 << rng.below(8);
            }
            1 => {
                let t = TOKENS[rng.below(TOKENS.len())].as_bytes();
                let i = rng.below(n + 1);
                b.splice(i..i, t.iter().copied());
            }
            2 if n > 1 => {
                let i = rng.below(n);
                let len = rng.below((n - i).min(256)) + 1;
                b.drain(i..i + len);
            }
            3 if n > 1 => {
                // Duplicate a range (fan-out amplification).
                let i = rng.below(n);
                let len = rng.below((n - i).min(512)) + 1;
                let chunk: Vec<u8> = b[i..i + len].to_vec();
                let j = rng.below(n + 1);
                for _ in 0..1 + rng.below(8) {
                    b.splice(j..j, chunk.iter().copied());
                }
            }
            4 if n > 0 => {
                let i = rng.below(n);
                b[i] = rng.next() as u8;
            }
            _ => {
                b.truncate(rng.below(n + 1));
            }
        }
    }
    b
}

#[test]
fn mutated_svg_logos_only_ever_fail_cleanly() {
    let mut seeds: Vec<(String, Vec<u8>)> = Vec::new();
    for dir in ["test/fuzz/corpus/svg", "test/data/hostile/zugferd"] {
        let mut files: Vec<PathBuf> = std::fs::read_dir(repo().join(dir)).unwrap().map(|e| e.unwrap().path()).collect();
        files.sort();
        for f in files.into_iter().filter(|f| f.extension().is_some_and(|e| e == "svg")) {
            seeds.push((f.file_name().unwrap().to_string_lossy().to_string(), std::fs::read(&f).unwrap()));
        }
    }
    assert!(seeds.len() >= 5, "seeds: {}", seeds.len());
    // The seeds themselves.
    let mut outcomes = std::collections::BTreeMap::<String, usize>::new();
    let iters: usize = std::env::var("ERPL_EDI_FUZZ_ITERS").ok().and_then(|v| v.parse().ok()).unwrap_or(3000);
    let mut rng = Rng(0x9E37_79B9_7F4A_7C15);
    let started = Instant::now();
    let mut slowest = (Duration::ZERO, String::new());
    for i in 0..seeds.len() + iters {
        let (name, input) = if i < seeds.len() {
            (seeds[i].0.clone(), seeds[i].1.clone())
        } else {
            let s = rng.below(seeds.len());
            (format!("{} mutation {i}", seeds[s].0), mutate(&seeds[s].1, &mut rng))
        };
        let t0 = Instant::now();
        let r = catch_unwind(AssertUnwindSafe(|| logo::check(&input, LogoType::Svg)));
        let took = t0.elapsed();
        let bad = match &r {
            Err(_) => Some("panicked".to_string()),
            Ok(Ok(())) => None,
            Ok(Err(f)) if matches!(f.rule, "write.value" | "write.limit") && f.location == "logo" => None,
            Ok(Err(f)) => Some(format!("unexpected failure {f:?}")),
        };
        let bad = bad.or_else(|| (took > Duration::from_secs(2)).then(|| format!("took {took:?}")));
        if let Some(why) = bad {
            let dir = repo().join("test/fuzz/crashes/svg");
            std::fs::create_dir_all(&dir).unwrap();
            let p = dir.join(format!("crash-{i}.svg"));
            std::fs::write(&p, &input).unwrap();
            panic!("{name}: {why}; input saved to {}", p.display());
        }
        if took > slowest.0 {
            slowest = (took, name.clone());
        }
        let key = match r {
            Ok(Ok(())) => "ok".to_string(),
            Ok(Err(f)) => f.rule.to_string(),
            Err(_) => unreachable!(),
        };
        *outcomes.entry(key).or_default() += 1;
    }
    eprintln!("{} inputs in {:?}: {outcomes:?}; slowest {:?} ({})", seeds.len() + iters, started.elapsed(), slowest.0, slowest.1);
    // The mutations must reach all three outcomes, or they test nothing.
    assert_eq!(outcomes.len(), 3, "{outcomes:?}");
}
