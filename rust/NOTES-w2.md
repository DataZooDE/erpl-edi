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
