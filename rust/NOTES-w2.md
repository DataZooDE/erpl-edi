# W2 Rust side: running log (not polished)

2026-12-16
- Layout: workspace rust/ with three crates
  - erpl-edi-render: Typst world (main source + given fonts + given virtual files, nothing else; today() None;
    file/source outside the list = AccessDenied) and render -> PDF/A-3b page PDF without attachment. Also the
    length-framed helper request (frame.rs, bounded reads).
  - erpl-edi-render-helper: bin, reads one request on stdin, renders on a 256 MiB-stack thread, rayon pool 2 threads.
  - erpl-edi-rs: staticlib + rlib (rlib only so tests/ can link). C ABI, options, dropped paths, view model, labels,
    fonts + pre-check, logo checks, packaging (lopdf), package check, helper runner.
- CJK compression measured: xz -9e 10.72 MB / lzma-rs 0.85 s; zstd -22 11.90 MB / ruzstd 0.13-0.16 s -> zstd.
- Helper size (helper profile, x86_64 glibc, stripped): 27.1 MB; zstd -1 11.9 MB, -19 8.8 MB, xz -9 8.2 MB.
  Embedded with ruzstd Fastest at build time (pure Rust build-dep; the only level ruzstd 0.9 implements).
- Packaging: attachment added by lopdf in trusted code for both paths (bundled + helper), not via the template's
  pdf.attach (helper never sees the XML). Same structure krilla wrote in the spike: Filespec /F /UF /Desc
  /AFRelationship /Alternative /EF{F,UF}, EmbeddedFile /Subtype text/xml /Params{ModDate, Size}, catalog /AF +
  /Names/EmbeddedFiles. A template that attaches files itself -> 2 attachments -> package check -> write.template.
- Typst gotchas: a template variable named `v` shadows `v()` (renamed to inv). Info block absolute placement
  overlapped the table with many references -> address window + info block now one flow grid from 45 mm, body
  starts at >= 100 mm. hyphenate: false (no invented hyphens in ids). pdftotext maps U+202F to a plain space and
  dehyphenates at line ends; tests use -layout for label/value rows and reading order for wrapped cells.
- PNG dimension check reads IHDR directly (a 50000x50000 header with a broken CRC is still write.limit).
- JPEG decoder (zune) accepts truncated scans silently -> own check: EOI marker after the first SOS (segments before
  the scan skipped by length, so an EXIF thumbnail's EOI does not count).
- Coordinator contract change: options "dropped" (1-based model paths, removed highest position first). Implemented
  in model::remove_dropped with unit tests (nested key, list entry, two entries of one list, missing path,
  numeric not textual order) + integration test dropped_paths_are_not_shown.
- Helper hostile run (17 bound-spike templates, all in parallel, Linux x86_64): total 10.6 s.
  time (CPU 10 s, SIGXCPU): a_nested_for, c2_flow_pages, h2_content_nesting (200 KB);
  memory (RLIMIT_AS 1 GiB, Rust alloc failure + SIGABRT): b1, b2, b3, b4 (40 GB single alloc), d_recursion_loop,
  f1_big_table, f3_text_blowup; page cap 1000 (write.limit): c_20000_pages, f2_nested_tree; source cap (write.limit):
  h_parse_nesting 400 KB; Typst's own errors: d2 call depth, e2 regex size, k1 show-rule depth, k2 layout depth
  (k1/k2 no longer kill anything: separate process, 256 MiB render-thread stack).
- Own templates: Typst silently DROPS text no font covers when the template's family is not bundled (default
  Libertinus): the Hebrew test PDF had no text and passed veraPDF. Fix: the template source is pre-checked like the
  data (write.value, location template, line N). krilla backstop still tested with str.from-unicode at run time.
- Real noexec test: unprivileged `unshare -rm` + tmpfs noexec works here; the test re-runs itself inside. Where user
  namespaces are not allowed (Ubuntu 24.04 AppArmor default) it prints a NOTE and passes; the permission-bit test
  (helper file mode 0600 -> EACCES, same errno and path as noexec) runs everywhere.
- Oracles: veraPDF 1.30.4 3b PASS on 23 outputs; Mustang 2.27.0 valid for en16931 (01.01a JSON + akretion XML),
  xrechnung (KoSIT 01.01a pair), extended (full.json + akretion XML with EXTENDED guideline id).
- RSS: 34 MB after 30 renders, 34 MB after 330 (comemo::evict(0) after each render).
- First CJK render incl. one-time decode ~0.23 s (debug test build, deps opt-level 2).
- Size (release, lto, opt-level s, x86_64-linux-gnu): liberpl_edi_rs.a is 576 MB on disk (LLVM bitcode + debug
  sections of all deps); what a consumer links is the number that counts: a C probe linking it, stripped = 85.0 MB
  (.rodata 45.3 MB, .text 26.1 MB, .eh_frame 5.2 MB). Of that: fonts 15.8 MB (CJK zst 11.9 MB, Noto Sans R+B 1.66 MB,
  Arabic 0.27 MB, Emoji 1.98 MB) = 19 %; embedded helper (zstd Fastest) 14.5 MB = 17 %; Typst/krilla/image code and
  data the rest. Helper at zstd -19 would be 8.8 MB (needs the zstd C lib or a prebuilt blob; ruzstd only encodes
  Fastest).
- C probe through the header: status 0, two runs byte-equal, test_panic -> status 3 write.internal (the default panic
  hook prints the message to stderr once; harmless, the host may install its own hook).
- Cross-compile checks (cargo clippy, no link, C deps psm/stacker stubbed by a fake cc): x86_64-pc-windows-msvc and
  aarch64-apple-darwin compile clean incl. the Job Object code. Not run on Windows/macOS yet.
- rlimits now only ever lower the host's hard limit (macOS hard RLIMIT_STACK 64 MiB would otherwise fail the start).
  macOS does not enforce RLIMIT_AS: there the memory class is bounded only by CPU 10 s + wall 15 s (open).
- Gate: rust/check.sh = cargo test --workspace (64 tests: 33 unit, 31 integration incl. oracles).

2026-12-16 (crew review fixes, Rust side: F2, F3, F4, F7, F9, F12, F15)
- F3, measured before the fix (release probe, in-process bundled template, own process under RLIMIT_AS 8 GB):
  - SVG with a data: PNG 40000 x 40000 (1-bit grey, 281 KB): rendered, 5.3 s, 1.55 GB RSS. typst/usvg/krilla do
    NOT bound embedded raster decode. Same inside a data: SVG: same result.
  - 10 levels x 10 <use> (10^10): usvg's own svgtree limit (1 000 000 nodes) stops it at parse, 0.2 s / 117 MB, but
    reported as write.internal "the bundled template failed". 10^5 rects via <use>: renders, 0.8 s / 161 MB.
  - Nested data: SVG of 10^5 nodes used 20 times through <use>: renders, 16 s / 2.3 GB (each <image> use parses the
    nested SVG again; every nested document has its own 1M limit: multiplicative).
  - NEW (not in the crew report): a 17 KB SVG with a marker of 10^4 nodes on a 2000-vertex path: process aborted
    ("memory allocation of 240 bytes failed") at 6 GB after 35 s. usvg instantiates marker content per vertex
    and allows nested markers (only the same marker is not repeated in its own chain).
  - Deep nesting (100 000 / 2 000 nested <g>): usvg's roxmltree rejects (nodes limit), no stack overflow.
  - Billion laughs (DTD entities): roxmltree refuses ("entity reference loop"), write.value.
- F3 fix (logo.rs): own expansion estimate over roxmltree, iterative (no recursion on document depth): <use>/href
  and url(#id) references with multiplicity, style-sheet url() targets on every rendered element, every <marker>
  charged per vertex (numbers + commands of d/points) to every shape and every <pattern> once per shape, computed
  in levels (markers nest; a chain cannot be longer than the number of markers + patterns, at most 8 allowed),
  text characters, nested data: SVGs (max 3 deep) recursively with every check. data: rasters: PNG/JPEG only
  (decoded with the data-url crate usvg uses; anything else, GIF/WebP/garbage, write.value), the raster logo checks
  (4096 px, decodable, JPEG complete), pixels summed per use against 4096 x 4096. Caps: 50 000 elements; at
  49 000 rects the render takes 0.4 s / 80 MB RSS. Then usvg parses it (usvg/data-url added as direct deps at the
  versions already in the tree, no new crates): a usvg error is write.value at logo.
  After the fix every bomb above is write.limit in < 20 ms.
- F4, measured before the fix: 200 000 notes rendered in-process (debug test build) in 20 s with 3.0 GB RSS.
- F4 caps (bounds.rs, before view::build; attachments[].content is not counted, it never reaches the page):
  one field 64 KB, one word (run without whitespace) 1000 characters, all text 2 MB, all list entries 20 000,
  view JSON 8 MB (backstop; 3.1 MB is the most measured at the caps). Measured at the caps (release probe, in-process,
  peak RSS of the whole process incl. fonts):
    5000 rich lines (15 016 list entries, 0.8 MB text)          4.8 s  718 MB  view 1.9 MB  8.8 MB PDF
    5000 lines + 2 MB text (descriptions)                       5.5 s  829 MB  view 3.1 MB  10.5 MB PDF
    1 line + 19 970 notes (20 000 entries)                      2.0 s  359 MB  view 0.9 MB
    31 notes x 64 KB words                                      2.1 s  432 MB
    31 line descriptions x 64 KB                                3.9 s  579 MB
    31 x 64 KB of 1000-character words (notes / descriptions)   1.5 / 1.9 s  370 / 358 MB
  So the bundled template is bounded by about 6 s and 0.85 GB per call (the 5000-line cap dominates).
- NEW (found while measuring): a word over 32 767 characters (e.g. a 64 KB field without a space) made krilla's
  PDF/A check fail ("a PDF string is longer than 32767 characters") -> was write.internal. Now the word cap
  (1000 characters) makes it write.limit naming the field.
- Hostile tests: 200 000 notes -> write.limit "notes"; 50 MB description -> "lines[1].item.description" (64 KB);
  20 001 allowances -> "allowances_charges"; 40 x 60 KB notes -> the note where 2 MB is crossed; each < 5 s.
- F2 (helper.rs): helper_dir always comes from the C++ side; empty -> write.template "no helper directory",
  relative -> write.usage. Unix: lstat the directory; refused (write.template, naming the directory, the reason and
  "SET erpl_edi_helper_dir = '<a directory only you can write>'") when it is a symlink, not a directory, not owned
  by the euid, or group/other-writable; created 0700 if missing (parents created, not checked). Windows: refused
  if a symlink/junction (reparse point). The helper is opened (O_NOFOLLOW, O_CLOEXEC), hashed from that fd, and on
  Linux executed as /proc/self/fd/N (the kernel opens it before close-on-exec drops N; falls back to the path
  without /proc); macOS/Windows exec the path in the private directory. Verified (path, dev, ino, size, mtime,
  ctime) cached per process: the 27 MB hash runs once; an in-place rewrite with the old size and mtime is caught
  by the ctime (tested). Stale erpl-edi-render-<other sha> files are deleted when a new helper is written.
  Tests: 0777 and 0770 dir, symlinked dir, "/" (owned by root), a regular file, a 0700 dir, a fresh nested dir.
  The real noexec tmpfs test now mounts with mode=0700 (tmpfs defaults to 1777, which is now refused).
- F9: pre_exec marks every fd >= 3 close-on-exec (close_range(CLOSE_RANGE_CLOEXEC), else fcntl loop up to the soft
  NOFILE limit, at most 2^20); marking instead of closing keeps std's exec-error pipe (closing it would turn a
  failed exec into a silent success). Before: the helper saw a host fd without FD_CLOEXEC (test: /proc/<pid>/fd of
  the running helper was 0 1 2 12, now 0 1 2). Counting semaphore (Mutex + Condvar) of 4 helpers per process; the
  15 s wall clock starts when a slot is taken. 16 parallel renders: all OK, peak 4. The hostile battery (17 in
  parallel) now takes ~15 s instead of ~11 s; its per-call bound is 45 s (queueing).
- F15: the helper is reaped with wait4; SIGKILL counts as the CPU limit only with >= 9 s CPU (90 % of 10 s),
  otherwise "killed (memory or wall-clock limit, or by the system)" (unit test). The template glyph pre-check skips
  // and nested /* */ comments (strings, raw, escapes, markup still checked; a URL's :// is not a comment).
- F7: package::guideline checks BT-24 against the profile (en16931 exact, extended exact, xrechnung = the KoSIT
  CIUS id, optionally followed by the extension id); before the render (write.internal) and in package::check.
- F12: neg() negates the decimal string (10.00 -> -10.00, -10.00 -> 10.00, zero unchanged), before formatting.
- Cross-checks: cargo clippy for x86_64-pc-windows-msvc and aarch64-apple-darwin (no helper, fake cc) clean.
- Header contract unchanged. Gate: 83 tests (40 unit, 43 integration incl. oracles).

2026-12-16 (follow-up crew: N1, N2, N3, N5, N8, N9, N10)
- N1: the word cap moved from every invoice string to the page text (view.sources, after view::build); the memory
  caps (64 KB field, 2 MB text, 20 000 entries) stay on the input. A word = a run without a UAX #14 line-break
  opportunity, found with icu_segmenter 2.4 new_lstm (the segmenter typst-layout uses; already in the tree):
  CJK/kana/Hangul break per character, NBSP/NNBSP/FIGURE SPACE/WORD JOINER do not break. Run (not reasoned): at the
  previous commit both a 40k-char note of "x " and one of "x<NBSP>" RENDERED (OK, 162 KB / 141 KB PDF) - the crew's
  "NBSP reaches write.internal" did not reproduce; "X" x 40000 (no separator at all) was the write.internal case.
  Now: "x " x 20000 renders; "x" + NBSP/NNBSP/FIGURE SPACE/WJ x 10000 -> write.limit notes[1].text; 1200 CJK chars
  in a note and a 1200-char attachment uri render.
- N2/N8: remove_stale only after a new helper was written; deletes other-version helpers and .erpl-edi-render-*.tmp
  only when not modified for 7 days. install is serialised per process (Mutex); temp names carry an atomic
  counter. Found by the new test (8 parallel first installs into one fresh dir, before the Mutex): one install
  failed "does not match its SHA-256 right after it was written" - a sibling's rename unlinked the inode being
  verified, which changes its ctime. Now: one write; the final verification is also retried 3 times, for the same
  race between processes.
- N3: Unix: every ancestor of helper_dir, as written and canonicalised, must be owned by root or the euid and not
  group/other-writable unless sticky (/tmp passes); symlinks on the way must be owned by root or the euid. Test:
  0700 leaf under a 0777 parent -> write.template naming the parent; the parent with 1777 -> renders. Windows: no
  verified-stamp cache any more (hash before every start; std has no file index there); the reparse-point check stays.
  The real noexec test had to change: inside an unprivileged user namespace root-owned directories show as the
  overflow uid 65534, which the ancestor check refuses, so the inner run now chroots into a namespace-owned tmpfs
  (bind-mounting /usr, /etc, /dev, /proc and the workspace) with /h as the noexec helper_dir. Runs here.
- N9: the cloexec fallback loop goes up to the HARD NOFILE limit (capped at 2^20); unit test: an fd at 4000 with the
  soft limit lowered to 64 is marked. Note: on macOS the hard limit is often unlimited, so the fallback (no
  close_range there) makes up to 2^20 fcntl calls per helper start (not measured on a Mac).
- N10: seeds under test/fuzz/corpus/svg (the two hostile fixtures, a 20000 x 20000 data: PNG bomb (100 KB),
  nested <use> in a data: SVG used 10 times, nested markers, a recursive <use> pair, a legitimate SVG with
  gradient/pattern/clipPath/marker/symbol/text/embedded PNG). tests/fuzz_svg.rs: deterministic mutations (bit
  flips, SVG token splices, deletions, range duplication, truncation); logo::check must return Ok or write.value /
  write.limit at "logo", never panic, each call < 2 s; a failure is saved to test/fuzz/crashes/svg/. Default 3000
  mutations (0.5 s, in the gate); ran 200 000 here: 34 s, no failure (1036 ok, 16 672 limit, 182 301 value;
  slowest 50 ms). ERPL_EDI_FUZZ_ITERS sets the count.
- The SVG cost estimator mirrors what usvg 0.47 instantiates (<use>, markers per vertex and nested, patterns,
  nested data: SVGs, its own 1M-node limit): it must be re-audited on every usvg (or typst/krilla-svg) bump.
