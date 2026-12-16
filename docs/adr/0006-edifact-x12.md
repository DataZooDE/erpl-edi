# ADR 0006: reading EDIFACT and X12 invoices (E1a), writing them (E1b)

Status: accepted for E1a, 2026-12-15, after the design crew review (run 20261215_185824, all five members
REQUEST_CHANGES on the first draft; every finding is taken over below). E1b is sketched and gets its own review.

## Context
Many suppliers and retailers still send invoices as EDIFACT INVOIC (Europe; EANCOM in retail) or ANSI X12 810 (North
America). An accounts payable team that reads XRechnung with `read_invoice` wants the same columns from an EDI inbox.
The users are data engineers and AP staff with SQL, not EDI specialists. EDI files are terse, positional, often
mis-declared, and version-dependent. The failure we must avoid is a value read from the wrong place, or a number read
wrongly, without a word.

The design is checked against real, openly licensed files (`docs/dev/FIXTURE-SOURCES.md`, section EDI): staedi
(Apache-2.0), smooks (Apache-2.0), stupidedi (BSD-3-Clause), EDI.Net (MIT) and others. Expected values in the tests
are read by hand from those files; the segment each value comes from is quoted in the test.

## Scope
- **E1a (this PR):** both tokenisers, `edi_segments()`, `read_invoice`/`read_document` for INVOIC and 810, the
  `edi-syntax` rows of `validate_document`.
- **E1b (next PR):** writing INVOIC and 810 through COPY, the `edi-structure` rules, the syntax oracle.
- **Later:** `to_edifact`/`to_x12` scalars, control-number sequences kept by the tool, 997/CONTRL (E2), generated UNECE
  directories.

## Surface (E1a)

```text
-- an EDI inbox next to the XML one: same columns, one row per message
SELECT filename, document_index, format, version, number, issue_date, seller.name, totals.payable, status
FROM read_invoice('inbox/edi/**', ignore_errors := true);

-- the segments as written, for looking into a partner's file
SELECT document_index, segment_index, tag, elements FROM edi_segments('inbox/edi/x.edi');

-- envelope checks, the same rows as for XML
SELECT rule, location, message FROM validate_document('inbox/edi/**') WHERE kind = 'edi-syntax';
```

- `format` and `syntax`: `edifact` or `x12`; `container`: `edi`; `version`: the directory (`D96A`) or the X12 version
  (`004010`); `profile`: the association code (`EAN008`) or the X12 implementation reference (`X348`);
  `document_class`: from UNH 0065 / ST01; `schema` in `validate_document`: `edifact-invoic`, `x12-810`.
- `document_index` is 0-based and counts messages across all interchanges of a file, as for XML (one document = 0).
- `edi_segments` returns `filename, document_index, segment_index, byte_offset, tag, elements` with
  `elements LIST<LIST<LIST<VARCHAR>>>` (element → repetition → component), empty positions kept as `''`. Envelope
  segments have `document_index` NULL. `raw` for EDI is `{"envelope": [...], "segments": [...]}` with the same nesting.

## Decisions

1. **Flat segments, read through accessors.** `edi_segments.hpp` holds `Interchange {syntax, separators,
   decimal_mark, charset, envelope, messages}`; a `Message` owns one text buffer and flat spans
   `(segment, element, repetition, component, offset, length)`. Code reads values through `Segment::Get(e, c, r)`,
   `Count`, `Has`, `Qualifier` only; nobody sees separators or release characters.

2. **Bounded work.** One node is charged per component, not per segment. Caps checked before the allocation they
   guard: 99 elements per segment, 99 components per element, 999 repetitions, `max_segment_bytes` (1 MiB). Cancellation
   is polled per node and every 64 KiB scanned. Diagnostics kept per document are capped. Hostile fixtures: a 60 MB
   segment of `:`, the same of `*`, a release character at the end, no terminator, an ISA under 106 bytes, a BOM
   before ISA; core and SQL under `ulimit -v`, fuzz seeds from every sample.

3. **Text is never rewritten.** The tokeniser keeps the decimal mark of UNA as metadata. One helper, `EdiNumber(text,
   mark)` on top of `edi_decimal`, reads numbers only where the mapper expects one and accepts `.` and `,`. raw and
   `edi_segments` show `19,9`; the model shows 19.90. X12 elements of type N2 (TDS01, SAC05) are scaled by
   `ImpliedDecimal(text, 2)` (`TDS*28566` = 285.66); R elements (IT104, TXI02) are read as written.

4. **Character sets: valid UTF-8 wins.** The tokeniser works on bytes (all separators are ASCII), then decodes text.
   For every single-byte set (UNOA, UNOB, UNOC, UNOD…, X12): if the bytes are valid UTF-8 and contain non-ASCII, they are
   read as UTF-8 with the warning `edi.syntax.charset_mismatch` naming UNB 0001 and the first offset; otherwise the
   declared set is decoded (UNOC as ISO 8859-1, X12 as Windows-1252). UNOW/UNOY are UTF-8. Sets that are not ASCII
   supersets (UNOX) are a file error.

5. **Quirks of real files** (strict unless listed):

   | Input | Handling |
   |---|---|
   | UTF-8 BOM before UNA/UNB/ISA | stripped before the fixed-width ISA is read |
   | CR/LF after a terminator, or hard wraps inside the text | dropped if not released; warning `edi.syntax.line_breaks` |
   | X12 newline as the only terminator; CRLF | CRLF counts as one terminator |
   | ISA11 equal to another separator | no repetition separator; warning |
   | U+2019 instead of `'` | not a terminator; the UNT count mismatch says that a U+2019 may be meant |
   | No UNB, starts at UNH | read with default separators; warning `edi.syntax.no_envelope` |
   | UNG and UNH disagree | UNH wins; warning |
   | GS08 `004010X348` | version 004010, profile X348 |
   | UNT/SE count or reference wrong | warning on read (the message is mapped), error row in `validate_document`; counts are inclusive (UNH..UNT, ST..SE) |

6. **Errors per message.** `ParsedDocument` gets `error` (a Diagnostic) and keeps detection and `document_index` for a
   failed message. File-level errors: bad UNA/ISA, a tokeniser failure before message boundaries are known, a lost
   envelope. Message-level errors: anything inside UNH..UNT or ST..SE; the tokeniser resynchronises at the next UNH/ST
   (bounded). With `ignore_errors := false` the error names the file and the message index. `format :=` filters per
   message.

7. **One group table for mapper and checks.** `edi_groups.{hpp,cpp}`: per message type a declarative table of trigger
   segments (stable from D93A to D20B), and `BuildGroups(message, table)` → a tree the mapper and the later
   `edi-structure` rules both use. X12 810: header, detail from the first IT1, summary from TDS.

8. **Mapping by segment and qualifier, from the samples.** The appendix table names context, qualifier, model path,
   precedence and the sample it was taken from. Two codes for one field that disagree keep the first by precedence and
   warn `map.repeated` (`TakeOnce`). A MOA/DTM/NAD/TAX/RFF that is present but not used is one
   `map.not_carried` warning per tag and qualifier per message, with a count. Totals are never corrected: if the lines
   do not add up to the stated total, the warning `map.totals` says so and both are kept. Dates (`map.value` and NULL if
   invalid): EDIFACT 102 CCYYMMDD, 101 YYMMDD (pivot: 00–69 → 20xx), 203/204 with time (day kept), 718 range
   → period start and end; X12 CCYYMMDD in DTM/BIG, YYMMDD in ISA.

9. **Names as the code has them.** Kinds `edi-syntax` and `edi-structure` (`ToString`). Rules
   `edi.syntax.count`, `.reference`, `.separator`, `.charset_mismatch`, `.truncated`, `.line_breaks`,
   `.no_envelope`, `.limit`; mapping warnings as for XML. `FORMATS` accepts `edifact` and `x12`. Guide snippets run on
   the committed samples so that drift fails `check_docs`.

10. **Envelope.** On read, `envelope` (sender, receiver, control reference, prepared at, test flag) is filled from
    UNB/ISA as for XML transport headers. On write (E1b) it is never taken from the row: COPY options are the only
    source, so a read → write flow cannot address the file back to the sender.

## E1b sketch (own review)
`WriteFormat::Edifact` and `::X12` with a per-target required-field policy (an 810 line needs no VAT category), a
post-write self-check per syntax (re-tokenise + edi-syntax/edi-structure), `Written::text`, the W1 sink with suffix and
serialiser per format, `control_column` (per row) or `control_number` (single file) checked at bind time, sender and
receiver options listed together when missing. The oracle checks syntax only; the semantic oracle stays the hand-read
values and a read → write → read comparison on the carried paths.

## Proof (E1a), as user stories
1. **AP inbox, EDIFACT:**
   - staedi D97B: 342459, issued 2006-05-15, seller "BÜTTNER WIDGET COMPANY" with `edi.syntax.charset_mismatch`, lines
     1202.58 and 410, charge 525, payable 2137.58.
   - staedi D93A (decimal comma): 9908001, line 2 19.90 (raw `19,9`), tax 124.38 at 16 %, total 901.78, and a
     `map.value` warning for `DTM+4:19999715`.
   - smooks D03B: 539602, line 1 description with "Tolkien's" (released apostrophe), line 49.15.
2. **AP inbox, X12:** stupidedi IN810 payable 285.66; staedi simple810 gives two rows, the second warns that its lines
   add up to 1851.00 while TDS says 2554.38, and keeps 2554.38.
3. **Mixed inbox:** XML and EDI in one `read_invoice`, `GROUP BY format`.
4. **One broken message** between two good ones: two invoice rows and one error row with its `document_index`.
5. **validate_document** on the EDI.Net ORDRSP: exactly its UNT count and reference rows.
6. **Hostile files** under `ulimit -v` and the fuzz run: rows or `EdiError`, never a crash or a hang.

## Appendix: INVOIC mapping (E1a)

| Context | Segment / qualifier | Model | Precedence | Seen in |
|---|---|---|---|---|
| header | BGM 1001 / 1004 | type_code / number | — | all |
| header | DTM 137, else 3 | issue_date | 137 > 3 | smooks / staedi D97B |
| header | DTM 35 | delivery.date | — | |
| header | DTM 13 | due_date | — | |
| header | DTM 263 (718) | invoice period start/end | — | |
| header | RFF ON / VN / CT / IV | purchase_order_reference / sales_order_reference / contract_reference / preceding invoice | — | staedi |
| header | CUX 1 | currency | — | staedi |
| header | FTX | notes | — | |
| party | NAD SU, else SE | seller | SU > SE | staedi D97B (SE) |
| party | NAD BY / IV / DP / PE | buyer / buyer (invoicee if no BY) / delivery.party / payee | BY > IV for buyer | |
| party | RFF VA / FC / GN under NAD | vat_id / tax registration / legal id | — | |
| party | CTA + COM TE / EM | contact phone / email | — | |
| payment | PAT + DTM 13 + PCD 12 | payment terms text, due date, discount | — | |
| payment | FII RB / BF | payee account IBAN / BIC | — | |
| line | LIN 7140 (+ 7143) | item.standard_id (EN → GTIN) or seller_item_id | — | all |
| line | PIA 5 SA / BP | item.seller_item_id / buyer_item_id | — | |
| line | IMD F / A (7008) | item.name, then description | — | smooks |
| line | QTY 47 (6060, 6411) | quantity, unit | — | all |
| line | PRI AAA, else INV, else AAB | price.net (AAB → price.gross) | AAA > INV | staedi / smooks |
| line | MOA 203, else 66 | net_amount | 203 > 66 | staedi D97B / D93A |
| line | TAX 7 VAT + rate | vat.category, vat.rate | — | staedi D93A |
| line | ALC + MOA 8/204 | line allowances and charges | — | |
| header | ALC A/C + MOA 8 / 204 / 23 | document allowances and charges | — | staedi D97B |
| summary (after UNS S) | MOA 79, else 66 | totals.line_net | 79 > 66 | staedi D93A |
| summary | MOA 125, else 389 | totals.tax_exclusive | | |
| summary | MOA 124, else 176 | totals.tax (VAT amount) | 124 > 176 | staedi D93A |
| summary | MOA 77, else 128, else 39, else 86 | totals.tax_inclusive and payable | 77 > 128 > 39 > 86 | staedi D97B (39), D93A (128) |
| summary | MOA 9 | totals.payable if it differs from the inclusive total | | |
| summary | MOA 113 / 165 | totals.prepaid / rounding | | |
| summary | MOA 64 | read into `raw` only; `map.not_carried` (an EANCOM gross sub-total) | — | smooks |
| summary | TAX + MOA 124/125 | vat_breakdown rows | | |

X12 810: BIG (date, number, PO number), CUR, REF, N1 SE/RI → seller, BT/BY/ST → buyer/delivery, N2/N3/N4, PER, ITD
(terms text, discount), DTM 011 (delivery), IT1 (quantity, unit, unit price R, product ids by qualifier VP/BP/UP/IN),
PID F (item name), TXI (tax), SAC (N2) allowances/charges, TDS01 (N2) payable, CTT (line count, checked).
