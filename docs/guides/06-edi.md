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
  invoices. `document_index` counts them from 0, across all interchanges of the file.
- `format` and `syntax` are `edifact` or `x12`, `container` is `edi`.
- `version` is the directory (`D97B`) or the X12 version (`004010`).
- `profile` is the association code (`EAN008`) or the X12 implementation reference (`X348`), when the file has one.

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
| `seller` | `NAD+SU`, else `NAD+SE` | `N1*SE`, else `N1*RI` (remit-to) |
| `buyer` | `NAD+BY`, else `NAD+IV` | `N1*BY`, else `N1*BT` |
| party ids | `NAD` C082 with agency `9` → GLN (`0088`), `16` → D-U-N-S (`0060`) | `N103` `UL` → GLN, `1`/`9` → D-U-N-S |
| `purchase_order_reference` | `RFF+ON` (or `RFF+CO`) | `BIG04`, `REF*PO` |
| lines | `LIN`, `IMD`, `QTY+47`, `PRI+AAA` (net) or `PRI+INV`, `MOA+203` | `IT1`, `PID`; the line amount is quantity × price, to the cent |
| `totals.payable` | `MOA+9`, else the invoice total (`MOA+77`, `128`, `39`, `86`) | `TDS01`, two implied decimals (`28566` → 285.66) |
| `vat_breakdown` | `TAX` with its `MOA+124` after `UNS` | `TXI*VA` |

What the model has no column for is reported once per tag and qualifier as `map.not_carried` (for example `ALI` or
`MOA+64`). It is still in `raw` and in `edi_segments()`.

### Numbers and dates

- **Decimal mark.** A file with `UNA:+,? '` writes `19,9`; the reader returns 19.9. Thousands separators are not
  allowed in EDI and are not read.
- **Stated totals are kept.** When the lines do not add up to the stated total, the total is kept as written and the
  warning `map.totals` says what the lines add up to.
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
| UTF-8 bytes under `UNOA`/`UNOB`/`UNOC` (an `Ü` in a UNOA file) | read as UTF-8, warning `edi.syntax.charset_mismatch` |
| bytes that are not UTF-8 | decoded as the declared set (ISO 8859-1 for UNOA..UNOC; Windows-1252 for X12) |
| line breaks after each segment | ignored |
| line breaks inside segments (a file wrapped at 80 characters) | dropped, warning `edi.syntax.line_breaks` |
| UNT/SE, UNZ/IEA or GE counts or references that do not match | the message is read, warning `edi.syntax.count` / `edi.syntax.reference` |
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

`validate_document` reports what the reader read through. Counts, references and cut-off messages are errors, since
a partner's translator rejects them; quirks such as line breaks are warnings. `kind` is `edi-syntax`, `schema` is
`edifact-<message>` or `x12-<transaction set>`.

```sql
SELECT document_index, schema, severity, rule, message
FROM validate_document('test/data/committed/edinet/edifact.ORDRSP.edi');
```

The order of segments and the mandatory segments of each message are not checked yet (`edi-structure`, planned).

## Limits

The reader refuses input no partner sends: more than 99 elements in an EDIFACT segment (999 in X12), 99 components
in an element, 999 repetitions, or a segment over 1 MiB (`limit.edi_elements`, `limit.edi_components`,
`limit.edi_repetitions`, `limit.edi_segment`). These are file errors, like the other limits in
[03 Errors and warnings](03-errors.md#limits-error-rows).
