---
name: erpl-edi-read-inbox
description: >
  Read a folder of e-invoices (ZUGFeRD/Factur-X PDFs and XML incl. ZUGFeRD 1.0, XRechnung CII or UBL, Peppol BIS
  Billing 3, KSeF FA(3), EDIFACT INVOIC, X12 810) into DuckDB with the erpl_edi extension: one typed row per invoice in the EN 16931 model
  with a status, format
  and profile detection, line items, totals checks, error rows for files that do not read, a scheduled
  inbox job, and the raw source tree for fields outside the model. Use when the user wants to load,
  inspect, reconcile or export supplier invoices, build a daily inbox job, asks what format or profile an
  e-invoice file is, why an e-invoice will not read, or what is in an EDIFACT or X12 file. For orders, despatch
  advices (ASN) and forecasts use the erpl-edi-orders-despatch skill.
---

# Read an e-invoice inbox with erpl_edi

## Setup

```text
-- get.erpl.io builds are not DuckDB-signed: start `duckdb -unsigned` (Python: config={'allow_unsigned_extensions': 'true'})
INSTALL erpl_edi FROM 'https://get.erpl.io';
LOAD erpl_edi;
```

If a function or column from these docs is missing, the installed build may be older: `SELECT erpl_edi_version()`
shows it; `FORCE INSTALL erpl_edi FROM 'https://get.erpl.io'` updates it.

## Pick the function

| Need | Use |
|---|---|
| Invoices as typed rows: number, dates, parties, totals, lines | `read_invoice(files)` |
| Orders, order confirmations, despatch advices (ASN), X12 830 forecasts (preview) | the erpl-edi-orders-despatch skill |
| Any document, with what was detected, the canonical document and the raw tree as VARIANT | `read_document(files)` |
| Bytes that are not files (BLOB columns, mail attachments) | `document_detect(content)`, `document_parse(content)`, `pdf_attachments(content)` |
| EDIFACT or X12 segments as rows, for values the model has no column for | `edi_segments(files)` |
| One value of a message next to its invoice; a partner who means something else by a segment | `include_segments := true` with `edi_value`, `edi_values`, `edi_date`; `apply_partner_rules(messages, rules)` |
| Whether the totals of an invoice row add up, for example after changing amounts | `check_totals(invoice)` |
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
| `unmapped` | recognised but not mapped yet (Order-X, KSeF FA(2), EDIFACT ORDRSP and other messages without a reader); use `raw` |
| `not_an_invoice` | `read_invoice` only: another document class (an order, a despatch advice: read it with its own reader) |
| `not_a_<class>` | the other class readers: `not_an_order`, `not_an_order_change`, `not_an_order_response`, `not_a_despatch_advice`, `not_a_delivery_schedule` |
| `extracted` | only with `llm := 'fallback'`: a PDF without an e-invoice read by an LLM; always this status, never `ok` |
| `unrecognised` | readable, but no business document: a PDF without an e-invoice (unless read with an LLM), other well-formed XML |
| `error` | the file could not be read, or is not XML, PDF or EDI (a text file, an HTML page); `error.rule` and `error.message` say why |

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

## Orders, ASNs and forecasts

Orders, order confirmations, despatch advices and X12 830 forecasts have their own readers (`read_order`,
`read_order_response`, `read_order_change`, `read_despatch_advice`, `read_delivery_schedule`; preview). Use the
erpl-edi-orders-despatch skill for them.

## EDIFACT and X12

`read_invoice` gives one row per message, so an EDI file with three invoices gives three rows (`document_index` 0,
1, 2). `format := 'x12'` insists that every file holds X12 (`detect.format_mismatch` otherwise) and, in a file that mixes
EDIFACT and X12, returns only the X12 messages; to keep one syntax from a mixed folder, use `WHERE format = 'x12'`.
INVOIC and 810 map into the same columns as XML; other messages are `not_an_invoice` in `read_invoice` (orders,
ASNs and 830 forecasts have their own readers: erpl-edi-orders-despatch). Stated totals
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

## PDFs without XML: LLM extraction

A plain or scanned PDF has no e-invoice to read. With `llm := 'fallback'` and a `datazoo_ai` secret, `read_invoice`
and `read_document` send such a PDF to Gemini or OpenAI and read the answer into the invoice columns. Nothing is sent
without both; a PDF that carries XML is never sent. Every call costs money and hands the file to the provider: only
do this when the user asked for it, and never paste an API key into a query.

```sql
-- requires: secret
CREATE TEMPORARY SECRET gemini (TYPE datazoo_ai, PROVIDER env, SERVICE 'gemini');  -- key from GEMINI_API_KEY
SELECT filename, status, number, totals.payable, extraction.confidence
FROM read_invoice('inbox/*.pdf', llm := 'fallback', ignore_errors := true)
WHERE status = 'extracted' AND extraction.confidence < 0.8;   -- the rows a person must check
```

- `SERVICE 'openai'` with `OPENAI_API_KEY` works the same; with secrets of both, `llm_secret := '…'` picks one.
- Always `ignore_errors := true`: otherwise the first failed file aborts the query and the paid extractions are lost.
- `status = 'extracted'` always (never `ok`); `extraction` = STRUCT(method, provider, model, prompt_version,
  confidence, field_confidence), only in a query with `llm := 'fallback'`.
- `llm_input := 'pdf'` (default) sends the whole file; `'images'` sends page images plus the text layer only.
- Other arguments: `llm_model`, `llm_concurrency` (4), `llm_timeout` (300 s per file), `llm_max_pages` (20),
  `llm_min_confidence` (0.8). Any `llm_*` argument without `llm := 'fallback'` is the bind error `llm.config`.
- `SET enable_external_access = false` makes such a query fail; nothing is sent. A request that may already be billed
  (`llm.timeout`, a lost connection in `llm.http`) is not repeated by itself: the message says so.
- No cache: store the rows and read only new files (anti-join on `filename`).
- Rules: `llm.inspect`/`llm.limit` (not sent), `llm.auth`, `llm.model`, `llm.quota` (stop the scan after one
  request), `llm.rate_limit`, `llm.timeout`, `llm.low_confidence`, `llm.missing`, `llm.not_on_page`, `llm.no_text`, `llm.derived` (tax total 0 of a 0 % invoice).
  Verify payment details of an extracted row independently.

Guide: `docs/guides/10-llm-extraction.md`; rules: `docs/guides/03-errors.md#llm-extraction`.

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

## The segments of an EDI message

For EDIFACT and X12, `include_segments := true` on any reader adds the column `segments` (NULL for XML and PDF): per
segment `segment_index`, `tag`, `elements`, `section`, `line` (lines counted 1, 2, 3 in file order, not the number in
`LIN` / `IT1`; NULL outside; an 856 has none) and `within` (the groups around it, such as `NAD+SU`; `?` for a segment
the tables do not know). Always filter on `within` where a qualifier occurs more than once:

```sql
SELECT number, s.within, s.elements[1][1][2] AS vat_id
FROM (SELECT number, unnest(segments) AS s
      FROM read_invoice('test/data/committed/smooks/invoic.txt', include_segments := true))
WHERE s.tag = 'RFF' AND s.elements[1][1][1] = 'VA';
```

## A partner means something else by a segment

The reader reads a segment the same way for everyone. Write the partner's meaning as a `SELECT`: `WHERE` says who,
`* REPLACE` what they mean. Keep the messages in a table (not a view: it is read again per rule, and LLM reads are
billed), then apply the rules: every message comes back once, plus the column `rule`. Keep the `coalesce`: a segment left
out once must not turn a good value into NULL.

```sql
CREATE TABLE msg AS
FROM read_invoice(['test/data/committed/edinet/x12.810a.edi', 'test/data/committed/staedi/invoic_d97b.edi'],
                  include_segments := true, ignore_errors := true);

CREATE VIEW ruled AS
SELECT * REPLACE (coalesce(edi_date(segments, 'DTM', '003'), issue_date) AS issue_date),
       'abc: DTM*003 is the invoice date' AS rule
FROM msg WHERE envelope.sender.id = 'ABCMUSICSUPPLY';

SELECT filename, document_index, number, issue_date, rule FROM apply_partner_rules('msg', 'ruled');
```

`edi_value(segments, tag, qualifier)` looks at segments in no line and no group (header, summary); `line := n` and
`within := 'NAD+SU'` look elsewhere (all groups with that label together); `element :=` / `component :=` pick another
position. Segments without a qualifier (`TDS`, `BIG`, `CTT`) need a list filter:
`[s.elements[1][1][1] FOR s IN segments IF s.tag = 'TDS'][1]`. To find candidates, list the `map.not_carried` warnings
per sender first.

- **Position.** The same qualifier stands under several parties (`RFF+VA` under `NAD+BY` and `NAD+SU`). Find where it is
  with a query over `unnest(segments)` grouped by sender, tag, qualifier and `within`, then name it.
- **Errors of `apply_partner_rules`** mean a wrong rule; do not work around them with a join of your own. Two rules match one
  message (`rules.overlap`): narrow a `WHERE`. Another type (`rules.columns`): cast the value to the type of its column.
- **Not an error:** a rule that matches nothing, and a rule that turns a value into NULL. Check both.
- **Totals.** After a rule that changes amounts, `warnings` and `status` of an EDIFACT or X12 invoice have the new result
  of the totals check. All other `warnings` describe the values as read.

Before `COPY` and `check_totals`, `SELECT * EXCLUDE (rule)`. Keep `warnings` in the row for `check_totals`: it says which
amounts could not be read. Guide: `docs/guides/06-edi.md#partner-rules`.

## Reading the detection columns

- **`format`**: `zugferd`, `xrechnung`, `peppol`, `cii`, `ubl`, `order-x`, `ksef`, `edifact`, `x12`, `unknown` (XML
  that is no business document) or `none` (a PDF without an e-invoice). `version` `1.0` is Factur-X 1.0 or
  ZUGFeRD 1.0; `specification_id LIKE 'urn:ferd:%'` tells ZUGFeRD 1.0 apart.
  - A CII invoice inside a PDF is always `zugferd`; an XRechnung-profile one has `profile = 'XRECHNUNG'`.
  - An XRechnung is recognised by its specification identifier (BT-24), not by the file name.
  - `format := '…'` is an assertion that fails on other files (`detect.format_mismatch`), not a filter:
    filter with `WHERE format = '…'`.
  - `ksef` with `version = 'FA(3)'` is a Polish KSeF invoice, mapped like the others; what EN 16931 has no term
    for is in the `ksef` column (NULL for other formats): `ksef.kind` (VAT, KOR, ZAL, ROZ), `ksef.annotations.*`
    as booleans, `ksef.remaining` (ROZ), `ksef.vat_pln`. A KOR that reduces is type 381 with positive amounts.
    The KSeF number is not in the file: take it from the filename. Guide: docs/guides/09-ksef.md.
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
never an error row. PDFs without XML can be read with an LLM: see "PDFs without XML" below.
