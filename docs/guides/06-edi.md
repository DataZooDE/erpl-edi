# 06 EDIFACT and X12 invoices

`read_invoice` reads EDIFACT INVOIC and X12 810 next to ZUGFeRD, XRechnung and Peppol. Each message becomes a row
in the same invoice model, so one query covers an inbox that holds all of them. This guide shows what comes out,
how the values are found, and what to do when a partner's file is not quite right.

What works today:

| Message | Directories and versions | Read | Write |
|---|---|---|---|
| EDIFACT INVOIC | D93A to D20B, EANCOM; tested on D93A, D96A, D97B, D01B, D03B | ✅ | planned |
| X12 810 | 003010 to 008010; tested on 004010 | ✅ | planned |
| EDIFACT ORDERS, ORDRSP, DESADV, …, X12 850, 855, 856, … | any | detected, `raw` and `edi_segments()` only (`map.not_yet`) | planned |

The test files are real files from public projects (staedi, smooks, stupidedi, EDI.Net; see
[fixture sources](../dev/FIXTURE-SOURCES.md)), not files we wrote ourselves.

## Read an EDI inbox

```sql
SELECT filename, document_index, format, version, number, issue_date, seller.name, totals.payable, status
FROM read_invoice(['test/data/committed/staedi/invoic_d97b.edi',
                   'test/data/committed/staedi/simple810.edi',
                   'test/data/committed/stupidedi/004010__IN810__pass__1.edi'])
ORDER BY filename, document_index;
```

- One row per **message**: an EDIFACT interchange (UNB..UNZ) or an X12 interchange (ISA..IEA) can hold several
  invoices. `document_index` counts them from 0, across all interchanges of the file. One file may hold EDIFACT and
  X12 interchanges one after the other; both are read.
- `format` and `syntax` are `edifact` or `x12`, `container` is `edi`.
- `version` is the directory (`D97B`) or the X12 version (`004010`).
- `profile` is the association code (`EAN008`) or the X12 implementation reference (`X348`), when the file has one.
- `format := 'edifact'` or `format := 'x12'` keeps only that syntax's messages; `document_index` stays the position in
  the file. A file with no such message fails with `detect.format_mismatch`, as for XML formats.
- Messages other than invoices (ORDERS, 850, …) are rows of `read_document` with their `class` (`order`, …) and the
  info `map.not_yet`; `read_invoice` returns them with status `not_an_invoice`.

XML, PDF and EDI files can share one call:

```sql
SELECT format, count(*) AS invoices, sum(totals.payable) AS payable
FROM read_invoice(['test/data/committed/staedi/invoic_d97b.edi',
                   'test/data/committed/staedi/simple810.edi',
                   'test/data/committed/kosit/standard/01.01a-INVOICE_ubl.xml'])
GROUP BY format ORDER BY format;
```

## How the values are found

Values are found by segment group and qualifier, never by directory version: `DTM+137` is the document date in every
directory, and `NAD+SU` the supplier. So D93A and D20B files map the same way. The main rules:

| Field | EDIFACT INVOIC | X12 810 |
|---|---|---|
| `number`, `type_code` | `BGM` 1004, 1001 | `BIG02`; `381` when `BIG07` is `CR` |
| `issue_date` | `DTM+137`, else `DTM+3` | `BIG01` |
| `seller` | `NAD+SU`, else `NAD+SE` | `N1*SE`, else `N1*SU`, else `N1*RI`/`RE` (remit-to). `N1*SF` (ship from) is not the seller |
| `payee` | `NAD+PE` | `N1*RI`/`RE` when a seller is named too |
| `buyer` | `NAD+BY`, else `NAD+IV` | `N1*BY`, else `N1*SO` (sold to), else `N1*BT` (bill to) |
| `delivery.party` | `NAD+DP`, else `NAD+ST` | `N1*ST` |
| `payment.accounts` | `FII+RB`/`FII+BF` under `PAT` or under `NAD+SU`/`SE`/`PE`; never another party's bank | — |
| `currency` | `CUX` | `CUR02`; without `CUR`, `USD` with the info `map.assumed` |
| party ids | `NAD` C082 with agency `9` → GLN (`0088`), `16` → D-U-N-S (`0060`) | `N103` `UL` → GLN, `1`/`9` → D-U-N-S |
| `purchase_order_reference` | `RFF+ON` or `RFF+CO`, also on lines | `BIG04`, `REF*PO` |
| lines | `LIN`, `IMD`, `QTY+47`, `PRI+AAA` (net) or else `PRI+INV`, with the base quantity of the same `PRI` (a `PRI+AAB` gross price on another base quantity or unit is left out with `map.value`; no quantity means 1); `MOA+203`, else `MOA+66` | `IT1`, `PID`, `SAC` (`A`, `C`; `N` is information only), `TXI`; the line amount is quantity × price (per `IT105`: each, or `HP`/`TP`, which also set the base quantity 100/1000) ± the line's `SAC`, to the cent |
| `totals.line_net` | `MOA+79`, else `MOA+66` | — |
| `totals.payable` | `MOA+9`; without it and without prepaid or rounding, the total with tax (`MOA+77`, `128`, `39`, `86`) | `TDS01`, two implied decimals (`28566` → 285.66) |
| `totals.tax`, `vat_breakdown` | `MOA+124`; `TAX` with its `MOA+124` after `UNS` | the sum of `TXI*VA`, one row each; other taxes (`TXI*ST`, …) give `map.other_tax` and count only in the totals check |

What the model has no column for is reported once per tag and qualifier as `map.not_carried` (for example `ALI` or
`MOA+64`; X12 segments whose first value is not a code, such as `N3`, by tag only). It is still in `raw` and in
`edi_segments()`. A value the model holds once (the number, a date, the seller) that occurs again with a different
value keeps the first and gives `map.repeated`. Warning locations read `segment 4 DTM+4`, counted from 0 like
`edi_segments().segment_index`.

### Numbers and dates

- **Decimal mark.** A file with `UNA:+,? '` writes `19,9`; the reader returns 19.9. EDIFACT allows either mark in
  data, so a mark other than the declared one is read too, with `map.value` (`1,234` could be a thousands separator).
  X12 has no decimal comma: `1,5` is not a number there. An X12 N2 amount that is not digits (`12.34` in `TDS`) is
  NULL with `map.value`.
- **Stated totals are kept and checked.** Each relationship is checked on its own: the lines against the line total,
  the line total − allowances + charges + tax against the total with tax (the tax is the stated total, else the sum
  of the VAT breakdown; it is used for the check, not filled in), and that − prepaid + rounding against the amount
  due. Each of the three is checked on its own. A mismatch keeps the stated values and gives `map.totals` with both
  sides. When a check cannot be made (a line without an amount, a stated total that is not a number, which is never
  read as 0), the info `map.totals_unchecked` says why. A summary `ALC` that repeats a header `ALC` (same kind,
  reason and amount) is counted once, with the info `map.repeated`.
- **Impossible dates.** `DTM+4:19999715:102` (month 97) gives `map.value`, even for a date the model has no column
  for, because nobody would look for it in `raw`.

```sql
SELECT document_index, totals.payable, [w.message FOR w IN warnings IF w.rule = 'map.totals'] AS totals_check
FROM read_invoice('test/data/committed/staedi/simple810.edi')
ORDER BY document_index;
```

## Look at the segments

`edi_segments()` shows a file as the reader sees it: one row per segment, in file order. Envelope segments (UNB,
UNZ, ISA, GS, …) have a NULL `document_index`. `elements` is element → repetition → component, with empty
positions kept as `''`, release characters removed and numbers as written.

```sql
SELECT segment_index, tag, elements
FROM edi_segments('test/data/committed/staedi/invoic_d97b.edi')
WHERE document_index = 0 AND tag IN ('BGM', 'DTM', 'MOA')
ORDER BY segment_index;
```

Reach a value the invoice columns leave out, here the country of origin of each line (`ALI`):

```sql
SELECT segment_index, elements[1][1][1] AS origin
FROM edi_segments('test/data/committed/staedi/invoic_d97b.edi')
WHERE tag = 'ALI';
```

`raw` holds the same, per message, as `{"envelope": [...], "segments": [{"tag": ..., "elements": ...}]}`.

## When a partner's file is not quite right

The reader takes what partners send in practice and says what it did:

| What the file does | What you get |
|---|---|
| UTF-8 bytes under `UNOA`/`UNOB`/`UNOC` (an `Ü` in a UNOA file) | read as UTF-8, info `edi.syntax.charset_mismatch` (real files nearly always do it) |
| X12 bytes that are not UTF-8 | decoded as Windows-1252, warning `edi.syntax.charset` |
| bytes that are not UTF-8 | decoded as the declared set (ISO 8859-1 for UNOA..UNOC; Windows-1252 for X12) |
| line breaks after each segment | ignored |
| line breaks inside segments (a file wrapped at 80 characters) | dropped, warning `edi.syntax.line_breaks` |
| UNT/SE, UNZ/IEA or GE counts or references that do not match | the message is read, warning `edi.syntax.count` / `edi.syntax.reference` (an envelope's on every message of the interchange) |
| `CTT01` that is not the number of `IT1` lines | warning `edi.structure.line_count` |
| a file that starts at UNH, without UNB | read with default separators, warning `edi.syntax.no_envelope` |
| a message cut off before UNT/SE | an error row for that message; the other messages are read |
| `UNOX` (ISO 2022) | a file error, `edi.syntax.charset` |

A message that cannot be read is an error row that keeps its `document_index`, so you can see which one it was:

```sql
SELECT document_index, status, number, error.rule
FROM read_invoice('test/data/edi_edge/broken_middle.edi', ignore_errors := true)
ORDER BY document_index;
```

Without `ignore_errors` the query fails and names the file and the message.

## Check the envelope

`validate_document` reports what the reader read through. Counts, references, cut-off messages, unknown tags,
segments outside a message and a wrong `CTT` line count are errors, since a partner's translator rejects them; quirks
such as line breaks or a charset mismatch are warnings. `kind` is `edi-syntax` (`edi-structure` for `CTT`), `schema`
is `edifact-<message>` or `x12-<transaction set>`. A finding about the interchange itself (a wrong UNZ count) is one
row with a NULL `document_index`, not one per message. `schema :=` does not apply to EDI and is an error row.

```sql
SELECT document_index, schema, severity, rule, message
FROM validate_document('test/data/committed/edinet/edifact.ORDRSP.edi');
```

The order of segments and the mandatory segments of each message are not checked yet (`edi-structure`, planned).

## Limits

The reader refuses input no partner sends: more than 99 elements in an EDIFACT segment (999 in X12), 99 components
in an element, 999 repetitions, or a segment over 1 MiB (`limit.edi_elements`, `limit.edi_components`,
`limit.edi_repetitions`, `limit.edi_segment`), with the same rule names in both syntaxes. Inside a message they fail
that message only (an error row that keeps its `document_index`); the other messages are read. In the envelope, or
for the file-wide limits in [03 Errors and warnings](03-errors.md#limits-error-rows), they are file errors.

In a file with several interchanges, a later one that cannot be read leaves the ones before it as they are, with a
warning on the last of them. Known limit: an X12 `ISA` whose separators cannot be told apart, after an EDIFACT
interchange and followed by more than 1 MiB, is read as part of the EDIFACT segment before it and fails the file
with `limit.edi_segment`.
