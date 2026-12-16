# ADR 0006: reading EDIFACT and X12 invoices (E1a), writing them (E1b)

Status: accepted for E1a, 2026-12-15, after the design crew review (run 20261215_185824, all five members
REQUEST_CHANGES on the first draft; every finding is taken over below). E1b: accepted 2026-12-16 after its design crew review (section E1b).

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

## E1b: writing INVOIC and 810

Accepted 2026-12-16 after the design crew review (run 20261216_105231: five members, REQUEST_CHANGES, findings F1–F18
taken over below) and the user's decisions.

User decisions (2026-12-16): EDIFACT is plain UN/EDIFACT **D96A** INVOIC (not EANCOM), syntax UNOC version 3, option
`version 'D01B'`; X12 810 **004010**, option `version '005010'`; **one file per invoice**, each its own interchange
with one message; the interchange control number comes **from a column, or by default from the invoice number** where
it fits (EDIFACT only). **Routing and format metadata are skipped, content is strict** (decision 15). **X12 units go
through a closed Rec 20 ↔ X12 355 map in both directions** (decision 16). **Characters the wire cannot carry are always
an error**; `allow_lossy` only ever cuts text that is too long (decision 13).

### Surface

```sql
COPY (SELECT * EXCLUDE (buyer_reference) FROM billing) TO 'out/edifact' (FORMAT edifact,
      sender '4012345000009', sender_scheme '14', receiver '4098765000002', receiver_scheme '14');
CREATE SEQUENCE isa_ctrl;
COPY (SELECT *, nextval('isa_ctrl') AS ctrl FROM us_billing) TO 'out/x12' (FORMAT x12,
      sender 'ACMEPUMPS', sender_scheme 'ZZ', receiver '123456789', receiver_scheme '01', control_column 'ctrl');
SELECT number, unnest(check_invoice(b, 'edifact')) FROM billing b;      -- content only, no envelope
```

- Files `{number}.edi` (EDIFACT) and `{number}.x12` through the W1 sink: staged, renamed, existing files refused
  unless `OVERWRITE`, duplicate names an error, `file_column` as for XML. Nothing is written if one row fails.
- Options: `sender`, `receiver` (required), `sender_scheme`, `receiver_scheme` (the code list of the id: EDIFACT
  0007 an..4, optional; X12 ISA05/07, 2 characters, required) — separate options, so a value copied from a UNB cannot
  be swapped without a word; `control_column`; `version` (EDIFACT `D96A` | `D01B`, X12 `004010` | `005010`; the same
  word as the `version` column of `read_invoice`); `test_indicator` (default false: UNB 0035 absent / ISA15 `P`;
  true: `1` / `T`); `acknowledgement` (default false: UNB 0031 absent / ISA14 `0`; true: `1` / `1`; reading the
  CONTRL, TA1 or 997 that comes back is E2's); X12 only `group_sender`, `group_receiver` (GS02, GS03, 2–15 characters;
  default the ISA ids); `prepared_at` (local time, as UNB S004 and ISA09/10, GS04/05 carry it without a zone: a
  TIMESTAMP or DATE as given, a TIMESTAMPTZ or a text (with or without offset) in the session `TimeZone`, through the
  ICU-aware cast to VARCHAR; written to the minute; default the transaction's start time in that zone, so one COPY has
  one time; user decision 2026-12-16); `allow_lossy`; `file_column`. Qualifiers are codes and must be upper case.
  Envelope ids and references are printable ASCII also for UNOC: VAN routers match them byte for byte. An option of
  another format is a bind error naming the formats it belongs to; one static option table (formats as bits) drives
  parsing and these errors.
- The input's `control_column` is not an invoice column (`CheckShape` skips it as it skips `file_column`). The row's
  `envelope` column (from `read_invoice`) is never used (decision 10).
- Scalars `to_edifact`/`to_x12` stay later (Scope); `check_invoice(inv, 'edifact' | 'x12')` exists now and checks the
  content only (no envelope).

### Decisions

11. **Control numbers.** `control_column` names a VARCHAR or integer column. EDIFACT UNB 0020: 1–14 characters of
    UNOC other than the service characters `+ : ' ?` and space; X12 ISA13 = GS06: 1–999 999 999, ISA13 zero-padded to
    nine digits; GE02 = GS06, IEA02 = ISA13. Without the option EDIFACT takes the invoice number if it is such a text
    (`RE-2026-0101` is), else the row fails (`write.envelope`, location `number`, naming `control_column` as the
    remedy); X12 without the option is a bind error that shows the `CREATE SEQUENCE` recipe. A NULL
    control number fails its row; the second row with a control number already used in this COPY fails and names the
    first (`write.envelope`, location `control_column`; X12 numbers compare as numbers, `042` is `42`). A row's content
    is checked first and only a written row takes its number, so a row with content errors names them whatever its
    number and never takes a number from a valid row (of two valid rows with one number, the first to arrive keeps
    it). Numbers are never kept by the tool:
    uniqueness across COPYs is the user's (guide, example 08 and skill show a sequence in a database file, numbering
    only rows that pass `check_invoice`, and a new reference for a re-sent invoice). Message
    reference UNH 0062 `1`, ST02 `0001`. Envelope problems are listed in the COPY error without the `check_invoice`
    hint, which cannot see them.

12. **Envelope values.** EDIFACT: `UNA:+.? '`, `UNB+UNOC:3+id[:scheme]+id[:scheme]+YYMMDD:HHMM+control[++++++1]'`,
    `UNH+1+INVOIC:D:96A:UN'` (`01B`), `UNT+n+1'`, `UNZ+1+control'`. X12: ISA fixed width (ISA01/03 `00`, ISA02/04
    ten spaces, ISA05/07 scheme, ISA06/08 id padded to 15, ISA09/10 YYMMDD/HHMM, ISA11 `U` (004010) or `^` (005010),
    ISA12 `00401`/`00501`, ISA14 `0`, ISA15, ISA16 `>`; 106 bytes), `GS*IN*id*id*CCYYMMDD*HHMM*n*X*004010` (GS08
    `005010` for that version), `ST*810*0001`, `SE`, `GE*1*n`, `IEA*1*n`. Separators `*`, `>`, `~`. Ids: EDIFACT an..35,
    X12 2–15 characters (the ISA and GS limits together); anything else is a bind error. Trailing empty elements and
    components are left off.

13. **Text on the wire.** EDIFACT: UTF-8 → ISO 8859-1; a character outside it fails the row with `write.value` naming
    the field and the code point (`U+20AC`). If the non-ASCII bytes of the message would be valid UTF-8 (`MÃ¼ller`),
    the row fails too: receivers that sniff the encoding — our reader among them (decision 4) — would read other text.
    `+ : ' ?` are escaped with `?`. X12 has no escape character: a value with `*`, `>`, `~` or `^` (in both versions)
    fails the row; characters outside printable ASCII too. Control characters (a line break in a note) fail the row in
    both; their message shows the repair `regexp_replace(<text>, '\s+', ' ', 'g')`, since line breaks and tabs in XML
    notes and addresses are the most common case. No transliteration, also not under `allow_lossy`; the guide shows
    `replace()`/`strip_accents()`. No line
    breaks between segments. The file holds the bytes as sent (ISO 8859-1 / ASCII), so the writer's result is bytes,
    not a VARCHAR (`Written.payload`).

14. **Lengths and splitting.** One table next to the writer gives each written element `{min, max, kind}` with kind
    text, code or number (D96A EDED and the X12 004010 element dictionary; the same table for D01B and 005010). Codes
    and numbers never shrink: too long is `write.value`. EDIFACT numbers count digits only (sign and decimal mark do
    not count); X12 R and N2 count digits. Text is split only over the component repeats inside one segment — C080
    name 5 × 35, FTX C108 5 × 70, IMD 7008 2 × 35, X12 N1/N2 name — and only at a single space, which the reader's
    join restores. Address lines map one to one (C059 4 × 35; X12 N3 2 × 55 in up to two N3). One note is one FTX or
    one NTE (80). What does not fit is `write.not_carried` naming the field and the limit: an error, or with
    `allow_lossy` a warning and the text cut at the limit (listed in `dropped`).

    As built (crew review E1b): there is no separate table. Each element is written once, by one ledger call that
    carries its limits next to the segment it builds (`Text(path, value, max, repeats)`, `Code(path, value, max, min)`,
    `Number(path, value, digits)`); a table would repeat every call site. The limits are chosen to hold in both
    versions of a target (X12 REF02 30, though 005010 allows 50). Minimums that user data can miss are enforced: X12
    N104 2, N402 2, N403 3, N404 2. A run of spaces survives a split (the extra spaces end a component; the reader does
    not trim; a partner's translator may). Repeat limits of the message (from the D96A/D01B directories as Smooks
    ships them and the oracle's 810 definition): D96A 10 header FTX with the terms (D01B 99), 5 FTX per line (D01B
    99), 99 NAD, 99 header RFF, 5 FII, 10 summary TAX, 15 ALC per line (D01B 30); X12 100 NTE, 200 N1 loops, 10 summary
    TXI, 25 SAC per line and per invoice. Lists written in full are checked before writing (`Limits()`); notes,
    parties and references count the segments actually written (an empty note, an absent main party, a role left out
    do not count). A longer list is `write.value` on the list.

15. **What is written: one path table.** A table in code gives every model path, per target, one class:
    - *written*: segment, element and position (below);
    - *derived*: completion computes it and the reader recomputes or does not need it (X12 `totals.line_net`,
      `totals.tax_exclusive`, allowance and charge sums): compared by value after the re-read where the reader has it,
      otherwise not reported;
    - *routing*: format or routing metadata with no meaning in the message — `specification_id`, `business_process`,
      `electronic_address` of every party, `envelope`: an Info note, never an error;
    - *not carried*: content without a place (`buyer_reference`; X12: VAT categories, payment means and accounts,
      attached files (their bytes too), …): `write.not_carried`, an error, or with `allow_lossy` a warning and listed in
    `dropped`;
    - *refused*: X12 `prepaid` and `rounding` when not zero are `write.value` even with `allow_lossy`, because TDS01 is
      read as the amount due and dropping them would ask for more than is due (user decision 2026-12-16); a sub-line
      (`parent_line_id`) in both, because readers add every line to the line total while completion adds the
      top-level ones (found by the property test).
    The writer check, the self-check (17) and the round-trip tests use this one table.

    Parties as built (crew review E1b): the reader takes the first of each role pair as the column (EDIFACT SU before
    SE, BY before IV, DP before ST; X12 SE before SU, RI before RE, BY before SO before BT) and keeps the others in
    `other_parties`, after the roles it does not know. The writer mirrors it: an `other_parties` SE moves the seller to
    `NAD+SU`; IV and ST stand beside BY and DP; X12 writes SU, RE, SO and BT as N1 loops beside the main roles. A role
    the reader would take as a main party, a repeated role, or a role without a party is not written and is named.
    The reader's order is what the self-check expects (`EdiWritten::moved` maps each list entry that reads back at
    another index, also notes that are not written as FTX). An X12 line with quantity or price needs its unit (IT102 to
    IT104 come together), and its VAT rate is a TXI after the IT1.

    EDIFACT order: `UNH BGM DTM(137,35,13,131,263) PAI FTX* (RFF+DTM)* (NAD FII* RFF* (CTA COM*)*)* CUX
    (ALC PCD? MOA* TAX?)* (LIN PIA* IMD* QTY FTX* MOA PRI* RFF* TAX? (ALC PCD? MOA* TAX?)*)* UNS MOA* (TAX MOA*)*
    UNT`: NAD SE/BY/DP/PE plus `other_parties` with their role (the reader keeps unknown roles there; SU/SE and BY/IV
    pairs from a read are written as read), C082 with agency 9 for scheme 0088 and 16 for 0060 (other schemes: not
    carried), FII under the seller's NAD for the payee accounts, PRI AAA (net) and AAB (gross) with base quantity and
    unit, LIN 7143 `EN` for a GTIN, PIA SA/BP, MOA 79/125/124/77/9/113/165/260/259 after UNS. X12 order: `ST BIG NTE*
    CUR REF* (N1 N2? N3* N4? REF* PER?)* ITD? DTM? (IT1 TXI? PID* SAC*)* TDS TXI* SAC* CTT SE`: BIG01 date, BIG02
    number, BIG04 purchase order (BIG03 is the order date), BIG07 `CR` for 381 (other type codes: `write.value`), CUR
    always, REF VN/CT, N1 SE/BY/ST/RI and other roles, N103 `UL` for 0088 and `1` for 0060, IT106 qualifier by GTIN
    length (12 `UP`, 13 `EN`, 14 `UK`), VP/BP for seller and buyer ids, PID F, SAC02 only for an X12 1300 code (four
    characters) else `ZZZZ` with the reason in SAC15 (the reader reads `ZZZZ` as no code), TXI VA with amount and rate.
    X12 constraints (`write.value` naming line and values): a line amount must equal the reader's formula
    `round(quantity × price × basis, 2) ± SAC`; the price base must be 1, 100 or 1000 (IT105 PE/HP/TP); N2 amounts
    (TDS01, SAC05) have at most two decimals.

16. **What the formats require.** Neither has EN 16931's business rules: `CompleteInvoice` takes a per-target policy
    (one struct, `CompletionPolicy`, built from the request) instead of the `xr`/`peppol` flags. EDI requires number, issue date, currency, seller name and buyer
    name, and nothing of EN 16931's VAT categories, buyer reference or electronic addresses. The arithmetic stays (NULL
    totals computed from the lines, given ones checked, `write.total`); the VAT breakdown is keyed by category and rate,
    an absent category counts as its own key (a line with a rate and no category is taxed and grouped under its rate). Code lists: currency, country, unit (Rec 20). X12 units go through one
    closed Rec 20 ↔ X12 355 table used by writer and reader (C62/H87 ↔ EA, KGM ↔ KG, HUR ↔ HR, LTR ↔ LT, MTR ↔ MR,
    …): the `unit` column is Rec 20 for X12 invoices too; an unmapped unit fails the row (`write.code`) and reads back
    as written with `map.value`. Party id schemes go through one shared map too (0088 ↔ 9 / UL, 0060 ↔ 16 / 1).

    As built: the EN 16931 business rules (BR-…) are not applied to EDI at all — an allowance or charge needs no reason
    (ALC and SAC carry none), a VAT id needs no country prefix, a party id scheme need not be ISO 6523 (only 0088 and
    0060 have a place; any other is `write.not_carried`), and there is no due-date warning (BR-CO-25). The partner
    files of the corpus showed all four (staedi INVOIC D97B, stupidedi 810).

17. **Self-check.** Every written interchange is read back with the E1a reader: tokenised, checked with the
    `edi-syntax` and `edi-structure` rules, mapped, and compared with the completed invoice under the path table. Any
    difference is `write.internal` (our bug); user data that would read back differently is caught before, by 13.
    As built (crew review E1b): carried numbers (`Number()`, `Amount()`) are compared by value (`10.000` is `10`),
    every other carried value as text (`00042` is not `42`, an item name `007` is not `7`); a *derived* path is
    compared by value with the read-back invoice completed again as the writer's was, after the values `allow_lossy`
    dropped are put back (they went into the writer's sums), where that has a value; an error in that completion is
    `write.internal` (a wrong `Derived()` claim is caught); list
    entries are followed to the index they read back at. A property test throws hostile values into random fields
    of real invoices (`ERPL_EDI_PROPERTY_SEED`, `_ROUNDS`): every row is written or fails with named problems, never
    an exception and never `write.internal`.

18. **edi-structure rules** (also in `validate_document`): INVOIC has BGM, a DTM, UNS and a MOA after it; 810 has BIG
    and TDS; CTT01 = number of IT1 (exists; a Warning in `validate_document`, an error in the self-check). No group
    order rule: `edi_groups` is permissive on purpose and would flag valid EANCOM files.

19. **Code lists (as built, user decision 2026-12-16 "write current codes").** The model's codes are EN 16931's
    (UNTDID as of today); D96A's code lists are older. The writer writes the codes as given and does not map them back:
    D96A lacks EN codes in 1001 (25 document types), 4451 (213 note subjects), 4461 (19 payment means), 5305 (4 VAT
    categories), 5189 (17 allowance reasons) and 7161 (54 charge reasons); D01B lacks fewer. Currency and country are
    not enumerated in either. The Smooks oracle therefore may swap a value in exactly these six elements (BGM 1001,
    FTX 4451, PAI 4461, TAX 5305, ALC C552 5189, ALC C214 7161) for one the directory lists, and only when the file
    fails with it: each swapped value is put back once and kept if the file still passes, so its output names exactly
    the codes the directory does not list (for the corpus: PAI `58`, SEPA credit transfer, and ALC `95`, discount).
    Everything else is validated in full. Two placements follow from the D96A schema (Smooks found both): payment terms go in **FTX+AAB**
    (5 × 70; PAT's C110 4277 is mandatory and a 1–6 draft code in D96A, which the model does not have), and the
    reader reads FTX+AAB as `payment.terms`; an allowance's reason code goes in **ALC C552 5189** (component 2), a
    charge's in C214 7161. A note without a subject is written with `AAI` (general information) and reads back with
    that subject. X12 SAC02 takes a 1300 code of four characters, else `ZZZZ` with the reason in SAC15; the reader reads
    `ZZZZ` as no code.

    Normalisation a round trip shows (test/sql/write_edi_roundtrip.test): `price.discount` is not repeated when gross
    and net are written (completion checks net = gross − discount first), and totals that are 0 (allowances, charges,
    prepaid, rounding) are left out; the totals a read file left out are filled in by completion, and a line without an
    id gets its position (LIN 1082 is mandatory; X12 the same, for one rule); a note without a subject comes back as
    `AAI`. The test compares every leaf value and excuses only the paths `check_invoice` reported and what is under
    them.

### Code
First a refactor commit: `Written.xml` becomes `payload` (bytes) and each format has its suffix; the self-check is
chosen by format. As built, `src/edi/edi_write_edi.{hpp,cpp}` holds `EdiOut` (a segment builder: escaping or
rejecting, repertoire, trailing-empty suppression, UNT/SE counting), the ledger (path table, element limits at the
ledger calls, repeat limits), both writers next to the ledger they share, the envelope struct `EdiWriteEnvelope` (the
reader has an `EdiEnvelope`) and the read-back self-check; the unit and scheme maps are shared with the reader in
`src/edi/edi_map_edi.cpp`. The writers take the invoice and the envelope, never `WriteRequest` or `inv.envelope`. The
tokeniser is not touched. The COPY options come from one table in `register_write.cpp` (name, formats, type).

### Proof (E1b)

- **Stories (SQL):** the guide 05 billing view → EDIFACT (with `EXCLUDE (buyer_reference)`, the realistic EDI
  customer) and a US billing table (ASCII) → X12; `read_invoice` gives back number, dates, parties, line amounts and
  totals (hand-computed in the test), the envelope as given, `test_indicator` and `prepared_at`, control numbers from a
  column, from the invoice number and from a sequence. The guide 05 view with `buyer_reference` fails without
  `allow_lossy` and names the field; one line with SAC, TXI and PID together, one INVOIC line with ALC, RFF and FTX
  together. One bad row (`€`, `MÃ¼ller`, `*` for X12, a duplicate control number) → nothing written; the error names
  row, field and remedy.
- **Golden files:** one `.edi` and one `.x12` written by hand from the standards for one billing row; the writer must
  produce them byte for byte (with `prepared_at` fixed).
- **Independent oracles (`make oracle`):** Smooks' EDIFACT D96A and D01B schemas (Apache Daffodil, full validation;
  a message parsed into `BadMessage` counts as a failure) — checked to reject a missing BGM, a swapped DTM, an 80
  character name and letters in QTY; stupidedi with a 004010 810 definition completed from the published 004010 810
  segment table (stupidedi's own lacks NTE, CUR, DTM, line SAC and CTT) for order, element types and lengths, also
  for 005010 content; the X12 envelope by stupidedi's interchange editor.
- **Round trips:** every committed INVOIC and 810 sample is lossless, an expected rejection (exact rule), or listed
  lossy; the XML corpus → EDI → read changes exactly the columns listed in `dropped` (`* EXCLUDE` deny-list, a floor
  on the number of documents).
- **Boundaries and hostile input (Catch2 and SQL):** 35/36 and 70/71 characters, `a  b` at a cut, a word longer than
  35, 5 × 35 + 1; GTIN of 12, 13, 14 digits; a price base of 10; 0.333 × 3; a three-decimal TDS amount; an 18- and a
  19-digit amount; a negative TDS01; ids of 1, 2, 15, 16 characters; period start only; names of 10 000 characters,
  every separator in every text field, NULL and empty in every column, 10 000 lines — rows fail or are written, never
  a crash, under `ulimit -v`.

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
