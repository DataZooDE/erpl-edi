# ADR 0006: reading EDIFACT and X12 invoices (E1a), writing them (E1b)

Status: accepted for E1a, 2026-12-15, after the design crew review (run 20261215_185824, all five members
REQUEST_CHANGES on the first draft; every finding is taken over below). E1b: proposed 2026-12-16, crew review pending.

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

## E1b: writing INVOIC and 810 (design, 2026-12-16, for the crew review)

User decisions (2026-12-16): EDIFACT is plain UN/EDIFACT **D96A** INVOIC (not EANCOM), syntax UNOC version 3, option
`directory 'D01B'`; X12 810 **004010**, option `version '005010'`; **one file per invoice**, each its own interchange
with one message; the interchange control number comes **from a column, or by default from the invoice number** where
it fits (EDIFACT only).

### Surface

```sql
COPY (SELECT * FROM billing) TO 'out/edifact' (FORMAT edifact,
      sender '14:4012345000009', receiver '14:4098765000002');            -- control reference = invoice number
COPY (SELECT *, ctrl FROM billing) TO 'out/x12' (FORMAT x12,
      sender 'ZZ:ACMEPUMPS', receiver '01:123456789', control_column 'ctrl', version '005010');
SELECT number, unnest(check_invoice(b, 'edifact')) FROM billing b;      -- content only, no envelope
```

- Files: `{number}.edi` (EDIFACT) and `{number}.x12` (X12) through the W1 sink: staged, renamed, existing files refused
  unless `OVERWRITE`, duplicate names an error, `file_column` as for XML. Nothing is written if one row fails.
- Options of both formats: `sender`, `receiver` (required; `qualifier:id`, the qualifier optional for EDIFACT and
  required for X12), `control_column`, `test` (default false → UNB 0035 absent / ISA15 `P`; true → `1` / `T`),
  `prepared_at` (TIMESTAMP; default the transaction's start time in UTC, so that one COPY has one time),
  `allow_lossy`, `file_column`. EDIFACT only: `directory` (`D96A` default, `D01B`). X12 only: `version` (`004010`
  default, `005010`). An option of the other format, or of the XML/PDF formats, is a bind error naming its format.
- The row's `envelope` column (from `read_invoice`) is never used (decision 10); the bind does not warn about it.
- Scalars `to_edifact`/`to_x12` stay later (Scope); `check_invoice(inv, 'edifact' | 'x12')` exists now.

### Decisions

11. **Control numbers.** `control_column` names a column of the input (VARCHAR or integer). EDIFACT UNB 0020: 1–14
    characters A–Z, a–z, 0–9; X12 ISA13 and GS06: 1–999 999 999, written zero-padded to nine digits. Without the option
    EDIFACT takes the invoice number if it is such a text, else the row fails (`write.usage`, naming `control_column`);
    X12 without the option is a bind error. A NULL control number fails its row. Two rows with the same control number
    in one COPY fail both (`write.usage`, naming the other invoice). Message reference UNH 0062 is `1`, ST02 `0001`;
    GS06 = ISA13. Numbers are never kept by the tool (no state between COPYs).

12. **Envelope values.** EDIFACT: `UNA:+.? '`, `UNB+UNOC:3+id:qualifier+id:qualifier+YYMMDD:HHMM+control'`,
    `UNH+1+INVOIC:D:96A:UN'` (`01B` for D01B), `UNT+n+1'`, `UNZ+1+control'`. X12: ISA with fixed widths (ISA05/07
    qualifier, ISA06/08 padded to 15, ISA09/10 YYMMDD/HHMM, ISA11 `U` (004010) or `^` (005010), ISA12 `00401`/`00501`,
    ISA14 `0`, ISA16 `>`), `GS*IN*sender*receiver*CCYYMMDD*HHMM*control*X*004010`, `ST*810*0001`, `SE`, `GE*1`,
    `IEA*1`. Separators `*`, `>`, `~`; GS02/GS03 are the ISA ids without padding. A sender/receiver id that does not fit
    (EDIFACT an..35 and qualifier an..4; X12 id 1–15, qualifier 2) is a bind error.

13. **Text on the wire.** EDIFACT: UTF-8 → ISO 8859-1; a character outside it fails the row with `write.value` naming
    the field and the code point (`U+20AC`) — no transliteration. `+ : ' ?` are escaped with `?`. X12 has no escape
    character: a value containing `*`, `>`, `~` (and `^` for 005010) fails the row with `write.value`; characters
    outside printable ASCII fail it too. Control characters (line breaks in notes) fail the row in both. No line
    breaks between segments. The file is the bytes as sent (ISO 8859-1 / ASCII).

14. **Lengths.** Each written element has its D96A / X12 maximum length (an..35 for NAD names, an..70 for FTX 4440,
    an..512 → 5 × 70 FTX, X12 N102 60, PID05 80, NTE02 80, REF02 30, BIG02 22, …), kept in one table next to the
    writer. Text that is too long is first spread over the repeats the standard has (C080 5 × 35, C059 4 × 35, FTX 5 ×
    70, IMD 2 × 35, X12 N2 2 × 60, N3 2 × 55, several NTE/PID); what still does not fit is `write.not_carried` naming
    the field and the limit — an error, or with `allow_lossy` a warning and the value cut (listed in `dropped`). The
    reader joins the repeats with a space, so read → write → read keeps text that fits.

15. **Content: exactly what the reader carries.** The writer is the inverse of the appendix table (INVOIC) and of the
    810 paragraph; a field the reader would not read back is not written and is `write.not_carried` (error, or with
    `allow_lossy` a warning). EDIFACT writes: BGM (type, number), DTM 137/35/13/131/263, PAI, FTX, RFF ON/VN/CT/AAK/IV
    (+DTM), NAD SE/BY/DP/PE with C082 id (agency 9 for scheme 0088 GLN, 16 for 0060 D-U-N-S, else the ICD scheme as
    written, which the reader keeps as the scheme; a party's ids after the first are `write.not_carried`),
    C080 name, C059 street, city, subdivision, postcode, country, RFF VA/FC/GN, CTA+COM TE/EM, FII for the payee
    accounts, CUX, PAT+DTM 13, ALC (+PCD, MOA 8/25, TAX), LIN (+PIA SA/BP, IMD F, QTY 47, PRI AAA/AAB, MOA 203, TAX,
    ALC, RFF ON, FTX), UNS S, MOA 79/125/124/77/9/113/165/260/259, TAX+MOA 124/125. X12 writes: BIG (date, number, PO,
    BIG07 `CR` for 381), CUR (always; BY + currency), REF VN/CT (PO in BIG03), N1 SE/BY/ST/RI (+N2, N3, N4, PER, REF
    VX/TJ), ITD (ITD06 due date, ITD12 terms), DTM 011, NTE, IT1 (IT102–IT104 R, IT105 PE/HP/TP from the base quantity,
    IT106.. VP/BP/UP), PID F, line SAC and TXI, TDS01 (N2), summary SAC (N2) and TXI VA, CTT. A type code other than
    380/381 is `write.value` for X12.

16. **What the formats require.** Neither has EN 16931's business rules: `CompleteInvoice` gets a per-target
    policy instead of the `xr`/`peppol` flags. EDI requires number, issue date, currency, seller name and buyer name;
    it does not require VAT categories, a buyer reference or electronic addresses. The arithmetic is the same
    (NULL totals computed from the lines, given ones checked, `write.total` on a mismatch); the VAT breakdown is keyed
    by category and rate, an absent category counts as its own key. Code lists that still apply: currency, country,
    unit (Rec 20) for EDIFACT; X12 IT103 gets Rec 20 too (no mapping to X12 355 codes: a unit X12 partners do not
    know is their check).

17. **Self-check.** Every written interchange is read back with `ParseEdiInterchanges` and checked with the
    `edi-syntax` and `edi-structure` rules before it leaves; any finding is `write.internal` (a bug of ours), as the
    XSD check is for XML.

18. **edi-structure rules** (also in `validate_document` for any file): mandatory segments per message (INVOIC: BGM,
    DTM 137, UNS, MOA; 810: BIG, TDS), order of the groups as in `edi_groups`, CTT01 = number of IT1 (exists),
    UNS present once. Not a full directory check: no generated UNECE tables (Scope).

### Proof (E1b)

- **Stories (SQL, real data):** the billing table of guide 06 → EDIFACT and X12 files → `read_invoice` gives back the
  same number, dates, parties, line amounts, totals (hand-computed in the test); envelope fields as given in the options;
  `test` and `prepared_at` visible in `envelope`; control numbers from a column and from the invoice number; one bad row
  (a `€` in a name for EDIFACT, a `*` for X12, a duplicate control number) → nothing written, the error names row,
  field and remedy.
- **Round trip on the corpus:** every committed INVOIC and 810 sample: read → write → read is equal on the carried
  paths; the exceptions (text over the limits, qualifiers the reader maps to the same field) are listed with a reason.
- **Oracle (`make oracle`):** stupidedi 004010 IN810 (structure, codes, lengths) for the X12 files; for EDIFACT a
  third-party D96A INVOIC structure check if one runs offline (Smooks EDIFACT D96A schemas; otherwise only StAEDI's
  envelope and syntax validation, and the ADR says so); 005010 gets the envelope check only.
- **Hostile input:** names of 10 000 characters, all separators in every text field, NULL and empty in every column,
  10 000 lines — rows fail or are written, never a crash, under `ulimit -v`.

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
