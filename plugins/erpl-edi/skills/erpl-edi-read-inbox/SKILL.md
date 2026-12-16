---
name: erpl-edi-read-inbox
description: >
  Read a folder of e-invoices (ZUGFeRD/Factur-X PDFs, XRechnung CII or UBL, Peppol BIS Billing 3, EDIFACT
  INVOIC, X12 810) into DuckDB with the erpl_edi extension: one typed row per invoice in the EN 16931 model
  with a status, format
  and profile detection, line items, totals checks, error rows for files that do not read, a scheduled
  inbox job, and the raw source tree for fields outside the model. Use when the user wants to load,
  inspect, reconcile or export supplier invoices, build a daily inbox job, asks what format or profile an
  e-invoice file is, why an e-invoice will not read, or what is in an EDIFACT or X12 file.
---

# Read an e-invoice inbox with erpl_edi

## Setup

```text
-- get.erpl.io builds are not DuckDB-signed: start `duckdb -unsigned` (Python: config={'allow_unsigned_extensions': 'true'})
INSTALL erpl_edi FROM 'https://get.erpl.io';
LOAD erpl_edi;
```

## Pick the function

| Need | Use |
|---|---|
| Invoices as typed rows: number, dates, parties, totals, lines | `read_invoice(files)` |
| Despatch advices (ASN, DESADV, 856): packages, SSCCs and lines (preview) | `read_despatch_advice(files)`, see guide 08 |
| Purchase orders (ORDERS, 850, UBL Order): buyer, seller, lines (preview) | `read_order(files)`, see guide 08 |
| Order changes (UBL OrderChange): sequence number, line status (preview) | `read_order_change(files)` |
| Order confirmations (855, UBL OrderResponse): response and line status (preview) | `read_order_response(files)` |
| Forecasts and schedules (X12 830): demand per article and period (preview) | `read_delivery_schedule(files)`, week recipe in guide 08 |
| Any document, with what was detected, the canonical document and the raw tree as VARIANT | `read_document(files)` |
| Bytes that are not files (BLOB columns, mail attachments) | `document_detect(content)`, `document_parse(content)`, `pdf_attachments(content)` |
| EDIFACT or X12 segments as rows, for values the model has no column for | `edi_segments(files)` |
| Which field holds what (path, type, EN 16931 terms, description) | `erpl_edi_model()`; search it before guessing a field name: `WHERE description ILIKE '%delivery note%'` |

`files` takes a path, a glob or a list of paths; local files, `s3://` and `https://` all work. The format
is detected from the content, never from the file name. Three habits for real inboxes:
- glob the folder (`'inbox/**'`), not an extension: globs are case-sensitive, `*.pdf` misses `RECHNUNG.PDF`;
- pass `ignore_errors := true`: a stray file becomes a row with `status = 'error'` instead of failing
  the query;
- in a scheduled job pass `allow_empty := true`: an empty folder gives zero rows, not `read.no_files`.

## The `status` column

| `status` | Means |
|---|---|
| `ok` | an invoice, read and mapped, no warnings; number, issue date, currency and amount due are there (parsed, not approved) |
| `warning` | read and mapped, with warnings (a value that did not fit its column is NULL; see `warnings`) |
| `unmapped` | recognised but not mapped yet (ZUGFeRD 1.0, KSeF FA(2); in `read_document` also orders); use `raw` |
| `not_an_invoice` | `read_invoice` only: another document class (an Order-X order) |
| `not_a_<class>` | the other class readers: `not_an_order`, `not_an_order_change`, `not_an_order_response`, `not_a_despatch_advice`, `not_a_delivery_schedule` |
| `unrecognised` | readable, but no business document: a PDF without an e-invoice, other XML |
| `error` | the file could not be read; `error.rule` and `error.message` say why |

## Recipes

What is in the folder:

```sql
SELECT status, format, profile, count(*) AS files
FROM read_invoice('test/data/committed/akretion/**', ignore_errors := true)
GROUP BY ALL ORDER BY ALL;
```

Header fields across formats:

```sql
SELECT format, number, issue_date, seller.name AS seller, seller.vat_id, totals.payable, currency
FROM read_invoice('test/data/committed/kosit/standard/01.0*a-INVOICE_*.xml')
ORDER BY number, format;
```

Lines, one row each:

```sql
SELECT number, l.id, l.item.name, l.quantity, l.unit, l.price.net, l.net_amount, l.vat.category, l.vat.rate
FROM read_invoice('test/data/committed/corpus/CII/EN16931_Einfach.cii.xml'), UNNEST(lines) AS t(l);
```

Arithmetic plausibility, which needs no validator (`IS DISTINCT FROM` also catches a NULL total):

```sql
SELECT filename, totals.tax_exclusive + totals.tax AS computed, totals.tax_inclusive
FROM read_invoice('test/data/committed/corpus/CII/*.xml')
WHERE totals.tax_exclusive + totals.tax IS DISTINCT FROM totals.tax_inclusive;
```

Files that do not read, grouped by what is wrong:

```sql
SELECT error.rule, count(*) AS files, any_value(error.message) AS example
FROM read_invoice('test/data/hostile/**', ignore_errors := true)
WHERE status = 'error'
GROUP BY ALL ORDER BY files DESC;
```

The daily job: every file a row, nothing fails the job, then book `ok`, review `warning`, route `error`:

```sql
CREATE OR REPLACE TABLE inbox_run AS
SELECT filename, document_index, status, format, number, issue_date, seller.name AS seller, totals.payable,
       warnings, error
FROM read_invoice('test/data/committed/kosit/**', ignore_errors := true, allow_empty := true);

SELECT status, count(*) FROM inbox_run GROUP BY ALL ORDER BY ALL;
```

`status = 'ok'` means read, not approved. Before booking, check per invoice (guide 01 §6 has the query):
no `validate_document` finding with `severity = 'error'` (join on `filename` and `document_index`, and hold every
invoice of a file that has an error row with a NULL `document_index`: the file or an EDI envelope is broken); lines, VAT and payable add
up (`payable = tax_inclusive - prepaid + rounding`); and no duplicate (same `coalesce(seller.vat_id,
seller.name)`, `number`, `currency`: the same invoice often arrives as PDF and XML). A NULL check holds
the invoice. Credit notes (`type_code` 381 and other credit codes) carry positive amounts: negate them
when netting per supplier. `due_date` is often NULL with the terms only in `payment.terms`: route those to
review instead of dropping them. Export with `COPY`: Parquet keeps the nested types, CSV needs flat columns
(include `type_code`, `currency`, `due_date`, `payment.terms`).

For a nightly job that reads only new files: `SET VARIABLE new_files = (SELECT list(file) FROM glob(...)
WHERE file NOT IN (SELECT filename FROM ingested))`, then `INSERT INTO ingested BY NAME SELECT * FROM
read_invoice(getvariable('new_files'), ignore_errors := true, allow_empty := true)`; a NULL list with
`allow_empty` reads nothing.

## Orders, ASNs and forecasts (preview)

Each class has its own reader with the arguments and fixed columns of `read_invoice`. Units are UN/ECE Rec 20,
with the code as written in `unit_source` (X12 EA becomes C62, CA becomes XCS). Order confirmations: `response`
is accepted, rejected or conditionally_accepted; an X12 855 line without ACK has `line_status` NULL (silence is
not acceptance), so filter with `IS DISTINCT FROM 'accepted'`. `unnest(lines)` drops a confirmation without lines,
and a rejection often has none: ask `WHERE response IS DISTINCT FROM 'accepted'` at the header first. Forecasts keep
quantities as written: never sum `period_total`, and use guide 08's week recipe, which leaves monthly, flexible and
cumulative periods out; for what it left out use `eligible IS NOT TRUE`, never `NOT (...)`, which loses the lines
whose condition is NULL.

```sql
SELECT order_reference, response, l.order_line_id, l.line_status, l.status_detail
FROM read_order_response('test/data/committed/stupidedi/004010__X358__po-ack-minor-changes.edi'), unnest(lines) AS u(l)
WHERE l.line_status IS DISTINCT FROM 'accepted';
```

## EDIFACT and X12

`read_invoice` gives one row per message, so an EDI file with three invoices gives three rows (`document_index` 0,
1, 2). A file may mix EDIFACT and X12; `format := 'x12'` keeps one syntax. INVOIC and 810 map into the same
columns as XML; other messages are `not_an_invoice` in `read_invoice` (`unmapped` in `read_document`). Stated totals
are kept and checked: a mismatch gives `map.totals`, a check that could not be made the info `map.totals_unchecked`.
A message cut off before UNT/SE, or over a limit, is an error row that keeps its `document_index`, and the file's
other messages are still read. An X12 810 without `CUR` is in USD (info `map.assumed`).

```sql
SELECT document_index, number, totals.payable, status,
       [w.rule FOR w IN warnings] AS rules
FROM read_invoice('test/data/committed/staedi/simple810.edi')
ORDER BY document_index;
```

A value the model leaves out (reported as `map.not_carried`) is in `edi_segments()`. `elements` is element →
repetition → component, 1-based in SQL:

```sql
SELECT tag, elements[1][1][1] AS qualifier, elements[1][1][2] AS value
FROM edi_segments('test/data/committed/staedi/invoic_d97b.edi')
WHERE tag = 'MOA';
```

`validate_document` on an EDI file reports envelope problems (`kind = 'edi-syntax'`): wrong counts and references
are errors that a partner's translator would reject. Guide 06 (docs/guides/06-edi.md) has the mapping table and
every partner quirk.

## Fields outside the model: `raw`

`raw` is the source tree as VARIANT, built only when selected. `read_document` has the column by
default; `read_invoice` only with `include_raw := true` (otherwise selecting `raw` is a binder error):
- keys are `prefix:Name`, with the canonical prefixes `rsm`, `ram`, `udt`, `qdt` for CII and `ubl` (the
  document root), `cac`, `cbc` for UBL;
- an attribute becomes `@name`; an element with attributes keeps its text as `#text`;
- an element that repeats becomes a list, one that occurs once is an object: check
  `variant_typeof(...)` before indexing `[1]`, or a one-line invoice gives NULL;
- read a value out with a cast (`::VARCHAR`); the JSON operators do not apply to VARIANT.

```sql
SELECT raw."ubl:Invoice"."cbc:CustomizationID"::VARCHAR AS customization
FROM read_document('test/data/committed/kosit/standard/01.01a-INVOICE_ubl.xml');
```

## Reading the detection columns

- **`format`**: `zugferd`, `xrechnung`, `peppol`, `cii`, `ubl`, `order-x`, `ksef`, `unknown` (XML that is
  no business document) or `none` (a PDF without an e-invoice).
  - A CII invoice inside a PDF is always `zugferd`; an XRechnung-profile one has `profile = 'XRECHNUNG'`.
  - An XRechnung is recognised by its specification identifier (BT-24), not by the file name.
  - `format := '…'` is an assertion that fails on other files (`detect.format_mismatch`), not a filter:
    filter with `WHERE format = '…'`.
  - `ksef` with `version = 'FA(3)'` is a Polish KSeF invoice, mapped like the others; what EN 16931 has no term
    for is in the `ksef` column (NULL for other formats): `ksef.kind` (VAT, KOR, ZAL, ROZ), `ksef.annotations.*`
    as booleans, `ksef.remaining` (ROZ), `ksef.vat_pln`. A KOR that reduces is type 381 with positive amounts.
    The KSeF number is not in the file: take it from the filename. Guide: docs/guides/08-ksef.md.
- **`profile`**: `MINIMUM`, `BASIC WL`, `BASIC`, `EN16931`, `EXTENDED`, `XRECHNUNG`, `BIS Billing 3.0`.

## Rules: errors and warnings

`error` and each `warnings` element are STRUCT(kind, severity, rule, location, message). Match on
`rule`. The query error without `ignore_errors` reads
`read_invoice: <file>: <message> [rule] (use ignore_errors := true to get an error row instead)`.

Usage mistakes (always a failed query):

| Rule | Meaning | Next step |
|---|---|---|
| `read.no_files` | the path or glob matches no file | check the path; `allow_empty := true` for scheduled jobs |
| `read.directory` | the path is a folder | `'folder/*'` or `'folder/**'` |
| `read.files`, `read.option`, `read.pattern_limit`, `read.glob` | a NULL or empty path, a bad option value, an over-long `{a,b}` pattern, an unlistable pattern (HTTP) | the message says what is allowed |

Files that do not read (error rows with `ignore_errors := true`):

| Rule | Meaning | Next step |
|---|---|---|
| `read.io` | cannot open or read (missing, no permission, network) | check path and access |
| `read.empty` | 0 bytes | the upload or copy failed: fetch again |
| `detect.unknown` | neither an e-invoice PDF nor XML; the message says what it looks like | nothing to read |
| `detect.format_mismatch` | `format :=` was given and the file is something else | filter with `WHERE format = …` instead |
| `xml.malformed` | broken XML; "ends unexpectedly" = truncated | ask the sender again |
| `xml.doctype` | a DTD, refused for safety | reject the file |
| `xml.namespace` | an undeclared prefix | ask the sender |
| `pdf.malformed`, `pdf.cycle`, `pdf.absurd_size`, `pdf.unsupported_filter`, `pdf.too_large` | a broken or hostile PDF | ask the sender for a new copy |
| `pdf.damaged` | truncated, and no invoice left in it | fetch again (incomplete download) |
| `pdf.encrypted` | encrypted | ask for an unencrypted PDF/A-3 |
| `limit.input_bytes` | larger than `maximum_object_size` (16 MiB) | raise `maximum_object_size` if genuine |
| `limit.decoded_bytes` | decompresses to more than allowed, typically a bomb | reject; only for a trusted file `SET erpl_edi_max_decompressed_size = <bytes>` |
| `limit.nodes`, `limit.depth`, `limit.namespaces`, `limit.attachments`, `limit.work` | a fixed safety limit | not a legitimate invoice |
| `limit.memory` | out of memory | raise `memory_limit` or read fewer files at once |

Warnings (the file reads; `status = 'warning'` unless the note is `info`):

| Rule | Meaning |
|---|---|
| `map.missing` | no number, issue date, currency or amount due: `location` names the column; the row is `warning` |
| `map.value` | a value does not fit its column (not a number, too large, impossible date): NULL, `location` names the column (`totals.payable`); extra decimals are rounded with this warning |
| `map.repeated` | a value EN 16931 allows once occurs again with another value: the first is kept, the rest is in `raw` |
| `map.due_date` | several dates, or one with a cash discount; `due_date` is the first and may be the discount deadline: read `payment.terms` |
| `map.other_tax` | a tax other than VAT: not in the VAT fields, read it from `raw` |
| `map.card_number` | a card number that was not masked was cut to the last four digits |
| `map.base64` | an attachment is not valid base64: its content is NULL |
| `map.not_yet` | recognised, no mapping yet: use `raw` |
| `read.not_an_invoice` | `read_invoice` got a non-invoice: invoice columns NULL |
| `read.not_a_<class>` | `read_order`, `read_despatch_advice`, … got another class: class columns NULL; `read_document` shows the class |
| `xml.encoding` | bytes invalid for the declared encoding replaced by U+FFFD (Latin-1 declared as UTF-8) |
| `pdf.damaged` | truncated PDF, but the invoice was recovered |
| `pdf.multiple_candidates` | more than one e-invoice attachment; the best-ranked one was read |
| `pdf.attachment_skipped` | one candidate could not be decoded; another was used |
| `pdf.xmp_profile` | the PDF metadata names another profile than the XML |
| `pdf.hybrid_override` | a hybrid-reference PDF read as PDF 1.5 readers do; older viewers see another file |

`internal` means a bug in erpl_edi: report it with the file. A cancelled query (Ctrl-C) stops; it is
never an error row. PDFs without XML need extraction from the page, which is planned for a later
release.
