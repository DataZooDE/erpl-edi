# P1 hardening and release review, December 2026

Two reviews ran on P1. Their finding IDs appear in test names, commit messages and ADRs.

- **Mid-phase parser review (2026-12-11):** `F1`…`F14` in the PDF/XML hardening commits and
  in `test/cpp/test_pdf.cpp` and `test/cpp/test_xml_hostile.cpp`.
- **Phase-end release review (2026-12-11):** round 1 `F1`…`F20` and round 2 `S1`…`S16` in the
  commits after the hardening merge ("crew F1" there means the release review's F1). Below they
  are written `R-F1` and `R-S1`.

## Mid-phase parser review

| ID | Finding | Fix | Test | Status |
|---|---|---|---|---|
| F1 | Unbounded recursion through PDF object references overflows the stack | `Get` throws `limit.depth` beyond 32 nested loads; inflate buffer on the heap | `length_chain.pdf`, `objstm_chain.pdf` | fixed |
| F2 | Namespace URIs copied per node, `xmlns` never charged, slow prefix lookup | interned URIs, O(1) lookup, charged declarations, `limit.namespaces` (256 in scope) | `ns_flood.xml`, `long_ns_uri.xml` | fixed |
| F3 | Quadratic XMP scanning | bounded windows; XMP over 1 MiB ignored | `xmp_amp.pdf`, `xmp_xmlns.pdf` | fixed |
| F4 | Cancellation never reached the parser | `ParseContext::SetCancelCheck` polls the query's interrupt state | core cancel test | fixed |
| F5 | Scan fallback re-parses the same bytes | work budget `limit.work`, at most 16 EOF candidates | `scan_trailer_string.pdf` | fixed |
| F6 | pugixml builds the DOM before limits; `bad_alloc` escapes | markup pre-count before parsing; `limit.memory`, `xml.internal` | core tests, `many_nodes.xml` | fixed |
| F7 | Invalid UTF-8 reaches DuckDB | U+FFFD repair in XML and PDF text; guard before every DuckDB value | `bad_utf8_note.xml`, `utf8_names.pdf` | fixed |
| F8 | Hybrid xref: free table entries hide `/XRefStm` entries | `/XRefStm` overrides free entries of the same section (ADR 0002) | `hybrid_xref.pdf`, `hybrid_gap.pdf` | fixed |
| F9 | Fuzz harness keeps only caught exceptions | input written before each run; corpus replayed in the core tests | `test/fuzz/corpus/pdf` | fixed |
| F10 | Every attachment decoded before one is chosen | `decode_if` selector; only invoice candidates are decoded | `lazy_big.pdf` | fixed |
| F11 | Diagnostics echo unbounded document text | `BoundedSnippet` (32 printable chars) | core tests | fixed |
| F12 | Filespecs without `/EF` count toward the attachment limit | only `/EF` counts | `many_nonef.pdf` | fixed |
| F13 | `pdf.cycle` in one candidate aborts catalogue recovery | skipped like `pdf.malformed` | `cycle_skip.pdf` | fixed |
| F14 | Indirect xref-stream filters resolved during xref load | `pdf.malformed`, then scan fallback | `xref_indirect_filter.pdf` | fixed |

## Phase-end release review

| ID | Finding | Status |
|---|---|---|
| R-F1 | `read_invoice` silently dropped non-invoices | fixed: a row with `read.not_an_invoice` |
| R-F2, R-S7 | `pdf_attachments` failed on a large unrelated attachment | fixed: listed with NULL size and content |
| R-F3 | Hostile battery could not detect a broken selector | fixed: core `lazy_big` tests through `ParseDocuments` and decode-all |
| R-F4, R-S3 | One undecodable candidate lost the invoice | fixed: ranked candidates, `pdf.attachment_skipped`; budget rollbacks capped at one budget (`shared_bombs.pdf`: 66 s → 2 s) |
| R-F5 | Cancellation became an error row | fixed: `InterruptException` |
| R-F6 | No end-to-end interrupt test | fixed: `scripts/test_interrupt.py` in `process_tests` |
| R-F7, R-S6 | Broken catalogue example | fixed; every catalogue example is parsed in `surface_contract.test` |
| R-F8 | Rule table in the skill wrong and incomplete | fixed |
| R-F9 | "Please report it" footer on expected errors | fixed: `EDI_GUARD` drops it for errors with an input rule |
| R-F10 | Errors named `read_document` for `read_invoice` calls | fixed |
| R-F11 | `document_parse` unmapped error without a rule | fixed: `[document.unmapped]` |
| R-F12 | Tautological XMP warning test | fixed (mutation-checked) |
| R-F13, R-S8 | Gate scripts asserted nothing; offline `sql_tests` needed network | fixed: `process_tests` |
| R-F14 | `document_detect` runs the full mapping | follow-up |
| R-F15 | `pdf_attachments` failed on non-PDF rows | fixed: NULL |
| R-F16, R-S5 | `document_detect` gave no reason for unknown XML | fixed: `[detect.unknown]` |
| R-F17 | Internal functions in the `edi` category | fixed |
| R-F18 | Wall-clock assertions | fixed: generous hang guards only |
| R-F19 | Doc check passed zero-row results | fixed: `empty_results.txt` allowlist |
| R-F20 | Small nits | fixed (U+FFFD everywhere, comment); NULL `version` for Factur-X PDFs is a P1b follow-up |
| R-S1, R-S2 | Telemetry opt-out could not stop the load event; docs incomplete | fixed: `DO_NOT_TRACK`, `DATAZOO_DISABLE_TELEMETRY`, sentinel test |
| R-S4 | Markup pre-count counted `=` in text | fixed: start tags and their attributes only |
| R-S9 | Internal review transcript in the repo | fixed: replaced by this file |
| R-S10 | Rules and fixed caps undocumented | fixed: CONTRACTS §2 |
| R-S11 | Decoded budget per file, no SQL knob | follow-up |
| R-S12 | Three UTF-8 repair rules | fixed: one `edi::ToValidUtf8`, one U+FFFD per maximal invalid subpart |
| R-S13 | Scalars lacked the `bad_alloc` safety net | fixed |
| R-S14 | MAC fallback for the machine id | documented in TELEMETRY.md |
| R-S15 | Hybrid-xref override is silent | fixed: `pdf.hybrid_override` warning |
| R-S16 | Small cleanups | (a) (b) (d) (g) fixed; (c) `ReadPdf` overloads, (e) `NsUri` conversion and (f) the generator newline are deferred refactors |
