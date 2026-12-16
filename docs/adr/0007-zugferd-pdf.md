# ADR 0007: writing ZUGFeRD / Factur-X PDFs (W2)

Status: proposed, 2026-12-15. Revised after the design crew (12 findings) and the template-bounding spike; the template
guard is the user's decision of 2026-12-15.

## Context
Many German recipients, above all small businesses, still want a PDF they can read. ZUGFeRD 2.x / Factur-X is a PDF/A-3
whose embedded CII XML is the legal invoice, so one file serves both. W1 writes the XML; W2 puts a readable page around
it. The first spike showed that Typst 0.15 renders a PDF/A-3b with the XML attached, and that one lopdf step adding the
Factur-X XMP makes it pass veraPDF (3b) and Mustang 2.27.0. The user decided that the writer ships inside erpl_edi,
accepting ~27 MB more binary and Rust in the build.

The second spike (scratchpad `w2-bound-spike/REPORT.md`, Linux) measured what a template can do to the process:
Typst 0.15.1 has no cancellation, fuel or memory hook anywhere (the review's assumption that `World::file`/`font` is
polled for cancellation is wrong: they are called once or twice per render). A three-line template overflows the
stack and kills the process; string doubling reaches 6 GB; 20 000 pages are laid out before any page cap applies;
100 000 invoice lines take 34 s and 5.5 GB. A watchdog thread cannot stop the render, and a counting allocator can only
abort. In-process bounding needs a patched Typst and still aborts on one huge allocation.

## The surface

```text
COPY (SELECT * FROM billing) TO 'out/pdf' (FORMAT zugferd);                         -- EN 16931, German labels
COPY (SELECT * FROM billing) TO 'out/pdf' (FORMAT zugferd, profile 'xrechnung', language 'en',
                                           logo 'assets/logo.png', accent '#1F4E79', footer 'Muster GmbH · HRB 1234');
COPY (SELECT * FROM billing) TO 'out/pdf' (FORMAT zugferd, template 'templates/invoice.typ');   -- in the guard
SELECT number, to_zugferd_pdf(b, profile := 'en16931') AS pdf FROM billing b;      -- BLOB
SELECT check_invoice(b, 'zugferd') FROM billing b;                                   -- the cii checks; no rendering
```

## Decisions

1. **The XML is W1's, and the page shows the XML.** `zugferd` = `complete` (ADR 0005) for the profile + the CII writer
   + the PDF around it; every rule, message and lossy check of `cii` applies, and `check_invoice(b, 'zugferd')` equals
   `check_invoice(b, 'cii')` for the profile (it does not render). The W1 path returns a `PreparedInvoice` — the
   completed `Invoice`, the XML bytes, and the paths dropped under `allow_lossy` — and the page is rendered from that
   completed model with the dropped paths removed, so computed totals and defaults appear and nothing the XML lost is
   shown. Profiles: `en16931` (default), `xrechnung`, `extended`. MINIMUM and BASIC WL are not invoices under German law
   since 2025; BASIC gains nothing for a writer.

2. **Packaging is trusted code, per profile.** Templates produce page content only. Rust code (not the template)
   attaches the XML, writes the XMP and the PDF/A options, and checks the result before it leaves: exactly one invoice
   XML, its name, `AFRelationship` and the XMP agreeing with the profile table below. The table is pinned to one
   revision of ZUGFeRD / Factur-X (2.3.x / 1.07.x, to be confirmed from the specification PDF before the code, with
   section numbers in the table):

   | Profile | GuidelineID (BT-24) | Attachment `/F` `/UF`, `fx:DocumentFileName` | `fx:ConformanceLevel` | AFRelationship |
   |---|---|---|---|---|
   | en16931 | `urn:cen.eu:en16931:2017` | `factur-x.xml` | `EN 16931` | Alternative |
   | xrechnung | `urn:cen.eu:en16931:2017#compliant#urn:xeinkauf.de:kosit:xrechnung_3.0` | `xrechnung.xml` (as Mustang writes it, `ZUGFeRDExporterFromA3.getFilenameForVersion`) | `XRECHNUNG` | Alternative |
   | extended | `urn:cen.eu:en16931:2017#conformant#urn:factur-x.eu:1p0:extended` | `factur-x.xml` | `EXTENDED` | Alternative |

   A BT-24 in the row that disagrees with the profile is an error naming both, not a silent choice.

3. **One Rust crate behind an explicit C ABI.** `rust/erpl-edi-rs` (staticlib via corrosion, as ADR 0001, but with
   `panic = "unwind"`, overriding ADR 0001 for this crate: a Typst, krilla, lopdf or image-decoder panic must not kill
   DuckDB). The header `src/include/erpl_edi_rs.h`:

   ```c
   typedef struct { const uint8_t *ptr; size_t len; } erpl_buf_in;   /* borrowed, not retained */
   typedef struct { uint8_t *ptr; size_t len; } erpl_buf_out;        /* owned by Rust */
   int erpl_edi_render_pdf(erpl_buf_in xml, erpl_buf_in invoice_json, erpl_buf_in options_json,
                           erpl_buf_in template_src, erpl_buf_in logo,
                           erpl_buf_out *pdf, erpl_buf_out *error_json);  /* 0 ok, else a status */
   void erpl_edi_free_buf(erpl_buf_out buf);
   ```

   Every export runs inside `catch_unwind`; a panic becomes a status and an error message. Outputs are zeroed on entry
   and on failure, released only through `erpl_edi_free_buf` (no allocator crosses the boundary, which matters on
   Windows), and held in an RAII wrapper on the C++ side. The function is reentrant. Out-of-memory and `abort` are not
   recoverable in-process, which is why own templates do not run in-process (decision 5). A test-only option forces a
   panic; the test checks the process survives and LSan reports no leak. Rust never sees DuckDB.

4. **The default template** is one Typst file compiled into the binary, labels in German, English and French
   (`language`), a logo (PNG/JPEG/SVG from a path or a BLOB column via `logo_column`), an accent colour and a footer.
   It prints what the XML holds and nothing it does not: seller and buyer with addresses and VAT ids, the references
   (order, contract, buyer reference / Leitweg-ID), lines with sub-lines indented, allowances and charges, the VAT
   breakdown per category with exemption reasons, totals, payment terms with IBAN, notes. Invoice strings reach Typst
   only as data (`sys.inputs`), never as markup or `eval`; an item named `#import "x"` prints literally. The bundled
   template runs in-process, bounded by its input: at most 5 000 lines per invoice (measured: 1.4 s, 315 MB), decoded
   logo at most 4096 × 4096 px and 5 MB, output at most 50 MB; beyond that `write.limit` names the cap. **Look (user decision 2026-12-16, from three
   renderings):** DIN 5008 form B letter: sender line and address window, a key-value block for number, dates,
   references and Leitweg-ID, thin rules, Noto Sans in black and grey, VAT breakdown and totals side by side, payment
   block with IBAN, three-column footer with the seller's legal details. Logo, accent colour and footer text are
   options. All dates in the label language's format (including the service period).

5. **Own templates run in a guarded helper process (user decision).** OS resource limits apply per process, so a
   `template` render runs in a child: the extension carries a small renderer executable inside itself, writes it once
   to a cache directory (`~/.cache/erpl_edi/` or the DuckDB home, file name with its SHA-256, checked before every
   start), and runs it with the limits set before the render:
   - Linux and macOS: `setrlimit` RLIMIT_AS (1 GiB), RLIMIT_CPU (10 s), RLIMIT_STACK (256 MiB), RLIMIT_FSIZE (output
     cap), RLIMIT_NOFILE (small), plus a wall-time kill from the parent (15 s);
   - Windows: a Job Object with the process memory limit, the CPU time limit and kill-on-close, plus the same wall
     timer.

   The helper reads the template, the invoice JSON and the logo from stdin and writes the page content to stdout
   (bounded reads on both sides); packaging (decision 2) stays in the extension. Its Typst World has no file or network
   access beyond the bundled fonts. A helper that exceeds a limit, crashes or times out gives `write.template` with the
   cause (time, memory, stack, crash) and writes nothing. Where the cache directory cannot run programs (noexec,
   policy), `template` fails with `write.template` saying so; the bundled template still works. Template sources are
   capped at 256 KB (the spike measured 12.6 s of layout for a 200 KB nested template). DuckDB-Wasm cannot start
   processes: there `template` is refused at bind.

6. **Fonts are bundled**, not taken from the system, for reproducible output: one OFL sans family (regular, bold;
   Latin, Latin Extended, Greek, Cyrillic) with its licence in `THIRD_PARTY_NOTICES`. **Fallbacks (user decision
   2026-12-16, after the glyph spike):** Noto Sans Arabic Regular (0.27 MB), Noto Emoji monochrome (1.98 MB) and Noto
   Sans CJK SC Regular (16.4 MB, stored xz-compressed at about 10.7 MB); about 20 MB of fonts. Typst falls back by
   coverage, so templates name no fonts. Before rendering, every string is checked against the cmaps of the bundled
   fonts: an uncovered character (Hebrew, Thai, …) is `write.value` naming the field and the code point (`U+05D0`).
   krilla's own refusal under PDF/A-3b ("could not be displayed with font") is the backstop and maps to the same rule.
   Never a `.notdef` box: that breaks PDF/A (veraPDF 6.2.11.8). Spike: Noto Sans alone fails CJK, emoji and Arabic in
   krilla's export without any Typst warning; with the fallbacks all five test cases pass veraPDF 3b; the German PDF is
   byte-identical with or without the fallback fonts present.

7. **Reproducible for identical inputs.** Same row, profile, options, template, logo and renderer version give the same
   bytes: the PDF creation date is the issue date, the document id is a hash of the XML bytes (not the invoice number,
   which collides across sellers). Tested: `to_zugferd_pdf(b) = to_zugferd_pdf(b)`, COPY at `threads = 1` and `8` and
   in two fresh processes give the same MD5; the release pipeline prints one SHA per platform for a fixed sample.

8. **COPY reuses the W1 sink, with ADR 0005's guarantee:** a validation or render failure publishes nothing; a failure
   while publishing may leave the files published so far (the sink reports "after N of M files"). The PDF bytes and
   the `.pdf` extension go through their own sink fields, not the XML ones. Assets (logo, template) are read through
   DuckDB's file system, so `enable_external_access` and remote paths behave as for any read, once per statement and
   size-capped. SVG logos with external `href`s (file://, http://) are refused.

9. **Typst's memoisation is bounded**: `comemo::evict` after each in-process render; a process test renders 5 000
   invoices and checks that RSS stays flat.

## Proof
- **Independent extraction.** For every PDF written from the committed samples in every profile: `qpdf`/`pdfdetach`
  extracts the attachment, which must be byte-equal to `to_cii(b, profile)` and pass `golden_write.py`; `read_invoice`
  on the PDF is a separate, second assertion.
- **The visible page.** `pdftotext` finds number, dates, seller and buyer, every line, the VAT breakdown, the totals,
  the credit-note label for 381, and lines on page 2 of a long invoice. A blank page fails.
- **Package per profile.** `qpdf --json` checks `/AF`, `/F`, `/UF`, AFRelationship and the XMP values against the
  profile table; negative cases (wrong level, wrong name, two attachments, no XML) are rejected by the package check.
- **Oracles.** veraPDF 1.30.4 (`--flavour 3b`) and Mustang 2.27.0, pinned by SHA-256 in `scripts/oracle_tools.sh`;
  KoSIT on the extracted XML of the xrechnung profile. `make oracle` runs them, and `make gate` runs a fast subset.
- **Hostile.** `test/data/hostile/zugferd/`: markup-like item names (render literally), SVG with file:// and http://
  hrefs, a 50 000 × 50 000 PNG header, a truncated JPEG, and the spike's hostile templates (nested loops, string and
  array doubling, 20 000 pages, deep `emph` recursion, a 200 KB nested source): each ends in `write.template` or
  `write.limit` within the limits, the process survives, and a normal invoice renders afterwards. Fuzz seeds from the
  same set.
- **Distribution, early.** Before the template is polished, one real PDF render (including the helper) is linked and
  run through the platform pipeline (`full-ci`) on all four platforms; build time, peak memory and the extension size
  per platform are recorded. `make size` fails above a threshold set from that measurement.
- **CI wiring.** The oracle trigger in `.github/workflows/ci.yml` also matches `^rust/`, `zugferd`, `templates/`,
  `fonts/` and the helper; `cargo test` runs in the core job.
- **SQL stories.** A billing table with a logo and footer becomes PDFs (DE/EN/FR); a render failure on row 2 of 3
  writes nothing; a hostile template fails with `write.template` and writes nothing.
- The binary size before and after is reported in the PR.

## Decided during the implementation (2026-12-16)
- **Size** (user): ship all of it, CJK fonts and the helper: linux_amd64 grows from 70 to ~146 MiB on disk, from
  25 to ~67 MB download. `make size` gates at 165 MiB.
- **macOS** (user): own templates stay available with the CPU and wall-clock limits only; macOS does not enforce
  RLIMIT_AS. Documented in guide 07.
- **BT-24 under a profile**: another CIUS or profile is `write.not_carried` naming both (warning with `allow_lossy`);
  EN 16931 under EXTENDED and the XRechnung extension under xrechnung are the same profile; a smaller Factur-X profile
  (BASIC, BASIC WL, MINIMUM) is a warning, its content fits.
- **The helper directory** is the setting `erpl_edi_helper_dir`, else the per-user cache directory; never a shared
  temp directory. On Unix every ancestor must be root- or user-owned and not writable by others unless sticky; Linux
  hashes and starts the helper through one file descriptor. On Windows the helper is hashed before every start and
  only links are refused; a configured directory must be private.
- **The GuidelineIDs** exist twice (C++ `SPEC_*`, Rust `package::guideline`); the SQL stories render every profile from
  XML the C++ side writes, so a change on one side alone fails `write_zugferd.test`.
- **The SVG cost estimator** (`logo.rs`) models how usvg resolves `<use>`, markers and patterns: re-audit it on every
  usvg, typst or krilla bump (seeds in `test/fuzz/corpus/svg`).

- **Measured on macOS 15 (arm64, 2026-12-16):** `setrlimit(RLIMIT_AS)` fails with EINVAL, so the helper does not
  set it there. The 17 hostile templates end as on Linux (time, page cap, Typst's depth limits), except that the
  memory-hungry ones (b1–b4, d_recursion_loop, f1_big_table) may finish within the CPU and wall-clock limits.
  Windows: the own-template SQL stories pass under the Job Object in full-ci.
