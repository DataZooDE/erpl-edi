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
