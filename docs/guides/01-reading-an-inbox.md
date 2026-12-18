# 01 Reading an accounts-payable inbox

An AP inbox holds mixed files. Typical contents:
- ZUGFeRD or Factur-X PDFs from German and French suppliers;
- XRechnung XML from public-sector workflows;
- Peppol UBL from the network.

`erpl_edi` reads them all into one table. This guide uses the sample files committed under
`test/data/committed`; run it from a checkout of the repository.

## 1. One query for every format

```sql
SELECT status, format, syntax, container, profile, number, issue_date, seller.name AS seller, totals.payable
FROM read_invoice('test/data/committed/akretion/**', ignore_errors := true)
ORDER BY status, format, profile;
```

Point it at the folder (`inbox/**` reads every file below it) rather than at `*.pdf`: globs are
case-sensitive, so `*.pdf` would skip `RECHNUNG.PDF`, and the format comes from the content anyway.
`ignore_errors := true` keeps a stray file (a `.DS_Store`, a scanned JPEG) from failing the whole
query; it becomes a row with `status = 'error'` instead.

The column types are the same for every row:
- `issue_date` is a `DATE`;
- `totals.payable` is a `DECIMAL(19,4)`;
- `seller` is a `STRUCT` with name, VAT ID, address and contact.

`DESCRIBE` shows the whole shape:

```sql
DESCRIBE SELECT * FROM read_invoice('test/data/committed/corpus/CII/EN16931_Einfach.cii.xml');
```

## 2. Which file is which

`read_document` returns what was detected for every document, whether or not it is an invoice:

```sql
SELECT filename, format, syntax, version, profile, "class", specification_id
FROM read_document('test/data/committed/akretion/xml/*.xml', include_raw := false)
ORDER BY filename;
```

Detection reads the content only:
- the root element and its namespace;
- the specification identifier (BT-24, `GuidelineSpecifiedDocumentContextParameter` or `CustomizationID`);
- for PDFs, the embedded file names and their relationship.

A file renamed to `.txt` is detected the same way.

| `format` | Means |
|---|---|
| `zugferd` | CII in a PDF, or CII with a Factur-X/ZUGFeRD guideline ID |
| `xrechnung` | CII or UBL with an XRechnung specification ID |
| `peppol` | UBL with the Peppol BIS Billing 3 customization |
| `cii`, `ubl` | the syntax is known; the specification is something else (`specification_id` shows it) |
| `order-x` | a Factur-X style order (recognised; `status = 'unmapped'`, its content in `raw`) |
| `ksef` | a Polish KSeF invoice: FA(3) is read ([guide 09](09-ksef.md)); FA(2), the structure before February 2026, is detected and kept in `raw` (`map.not_yet`) |
| `edifact`, `x12` | an EDI interchange; see [guide 06](06-edi.md) |
| `none` | a PDF without an e-invoice |
| `unknown` | well-formed XML that is not a business document we know |

A PDF that carries an XRechnung-profile CII invoice reports `format = 'zugferd'` (a CII invoice in a
PDF is ZUGFeRD/Factur-X); the `profile` column says `XRECHNUNG`. `version` is the version in the document's
specification identifier (BT-24), where it has one: `1.0` for both Factur-X 1.0 (`urn:factur-x.eu:1p0:...`,
the same as ZUGFeRD 2.x) and ZUGFeRD 1.0 (`urn:ferd:...`), XRechnung `3.0` or `2.1`, Peppol `3.0`. To tell ZUGFeRD 1.0
from Factur-X, use `specification_id LIKE 'urn:ferd:%'`. The plain EN 16931
identifier (`urn:cen.eu:en16931:2017`) carries none, so `version` is NULL.

### The `status` column

Every file is a row, and `status` says in one word what happened to it:

| `status` | Means | Invoice columns |
|---|---|---|
| `ok` | an invoice, read and mapped, no warnings; number, issue date, currency and amount due are there. Not yet "approved": see §6 | filled |
| `warning` | an invoice, read and mapped, with warnings (see `warnings`) | filled; a value that did not fit its column is NULL |
| `unmapped` | a document we recognise but cannot map yet (Order-X, KSeF FA(2), EDIFACT ORDRSP and the other messages without a reader) | NULL; read it from `raw` (§7) |
| `not_an_invoice` | `read_invoice` only: a recognised document of another class (an order, a despatch advice); read it with its own reader ([guide 08](08-orders-and-despatch.md)) | NULL |
| `extracted` | only with `llm := 'fallback'`: a PDF without an e-invoice, read by an LLM (preview, [guide 10](10-llm-extraction.md)); always this status, also without warnings, because the values come from a model, not from XML | filled; check them before booking |
| `unrecognised` | readable, but no business document we know: a PDF without an e-invoice (unless read with an LLM, [guide 10](10-llm-extraction.md)), other well-formed XML | NULL |
| `error` | the file could not be read, or is not XML, PDF or EDI at all (a text file, an HTML page); `error` says why | NULL |

```sql
SELECT filename, status, format, list_transform(warnings, lambda w: w.rule) AS rules, error.rule AS error
FROM read_invoice(['test/data/committed/akretion/xml/order-x-basic.xml',
                   'test/data/committed/kosit/standard/01.01a-INVOICE_ubl.xml',
                   'test/data/committed/kosit/LICENSE'], ignore_errors := true)
ORDER BY filename;
```

## 3. Lines and the VAT breakdown

```sql
SELECT number, l.id, l.item.name, l.quantity, l.unit, l.price.net, l.net_amount, l.vat.rate
FROM read_invoice('test/data/committed/kosit/standard/01.01a-INVOICE_ubl.xml'), UNNEST(lines) AS t(l);
```

```sql
SELECT number, v.category, v.rate, v.taxable, v.tax
FROM read_invoice('test/data/committed/corpus/UBL/*.xml'), UNNEST(vat_breakdown) AS t(v)
ORDER BY number LIMIT 10;
```

## 4. Plausibility checks in SQL

erpl_edi does not run Schematron business rules. The arithmetic ones are easy to check in SQL.
Sum only the top-level lines: an EXTENDED invoice can carry sub-lines (`parent_line_id` set) whose
amounts are detail of their group line, not additional to it.

```sql
SELECT filename,
       totals.line_net,
       list_sum([l.net_amount FOR l IN lines IF l.parent_line_id IS NULL]) AS sum_lines,
       totals.tax_exclusive + totals.tax AS computed_gross,
       totals.tax_inclusive
FROM read_invoice('test/data/committed/corpus/**/*.xml')
WHERE abs(totals.line_net - list_sum([l.net_amount FOR l IN lines IF l.parent_line_id IS NULL])) > 0.01
   OR abs(totals.tax_exclusive + totals.tax - totals.tax_inclusive) > 0.01;
```

A comparison with a NULL is NULL, so a row with a missing total drops out of `WHERE a <> b`. To flag
those rows too, compare with `IS DISTINCT FROM`, or check `status = 'warning'` first: a total that did
not fit its column is NULL *and* a `map.value` warning.

## 5. Broken and unexpected files

By default, a file that cannot be read fails the query. The message names the function, the file,
what is wrong, the rule in brackets and what to do:

```text
Invalid Input Error: read_invoice: inbox/notes.txt: not a supported business document: looks like plain text; expected an e-invoice PDF or XML [detect.unknown] (use ignore_errors := true to get an error row instead)
```

For an inbox, collect the errors instead. `error` is a struct like a warning (`kind`, `severity`,
`rule`, `location`, `message`), so you can group by the rule:

```sql
SELECT filename, error.rule, error.message
FROM read_document(['test/data/committed/kosit/LICENSE',
                    'test/data/committed/corpus/CII/EN16931_Einfach.cii.xml'],
                   ignore_errors := true)
WHERE status = 'error'
ORDER BY filename;
```

Every rule, what it means and what to do about it: [03 Errors and warnings](03-errors.md).

`maximum_object_size`, 16 MiB by default, rejects larger files before they are read
(`limit.input_bytes`; the message says to raise it).

## 6. The daily job

A scheduled job has three needs: an empty inbox is not a failure, a bad file does not stop the others,
and every file ends up somewhere. One query covers all three:

```sql
CREATE OR REPLACE TABLE inbox_run AS
SELECT filename, status, format, profile, number, issue_date, seller.name AS seller,
       currency, totals.payable, warnings, error
FROM read_invoice('test/data/committed/corpus/**', ignore_errors := true, allow_empty := true);

SELECT status, count(*) AS files FROM inbox_run GROUP BY ALL ORDER BY ALL;
```

- `allow_empty := true`: no matching file gives zero rows instead of the `read.no_files` error. In a
  list of patterns, one empty pattern no longer fails the others.
- `ignore_errors := true`: a broken file is a row with `status = 'error'`.
- `status = 'ok'` means *read*: mapped without warnings, with a number, issue date, currency and amount
  due. It does not mean *approved*. Send `error` rows to a person and look at every `warning` row (a value
  that did not fit is NULL, a core field may be missing).

**Only new files.** A nightly job reads what it has not read before. A table function cannot take a
subquery, so put the new paths in a variable; on a night without new files the list is NULL, which
`allow_empty := true` reads as nothing:

```sql
CREATE TABLE IF NOT EXISTS ingested AS
SELECT * FROM read_invoice([]::VARCHAR[], allow_empty := true);

SET VARIABLE new_files = (
    SELECT list(file ORDER BY file) FROM glob('test/data/committed/kosit/standard/*.xml')
    WHERE file NOT IN (SELECT filename FROM ingested));

INSERT INTO ingested BY NAME
SELECT * FROM read_invoice(getvariable('new_files'), ignore_errors := true, allow_empty := true);

SELECT count(*) AS files_ingested FROM ingested;
```

Run it twice and the second run reads nothing. `filename` is the path as you passed it (`./x.xml` and
`x.xml` are different strings), so build the list the same way every night. Rows come back in no fixed
order: `ORDER BY filename, document_index` when the order matters. `BY NAME` lets you add columns of your own
to the table, e.g. `loaded_at`.

**After an update of the extension.** A new version can read more fields. A table you created before does not
have them, and DuckDB does not always say so: a new column makes the `INSERT` fail, but a new field *inside*
`payment` or `lines` is left out silently. Check after an update:

```sql
SELECT coalesce(string_agg(column_name, ', '), 'none: the table is up to date') AS columns_to_update
FROM (DESCRIBE ingested) old
RIGHT JOIN (DESCRIBE SELECT * FROM read_invoice([]::VARCHAR[], allow_empty := true)) new USING (column_name)
WHERE old.column_type IS DISTINCT FROM new.column_type;
```

If it names columns, rebuild the table once. Your rows stay, the new fields are NULL in them:

```sql
CREATE OR REPLACE TABLE ingested AS
SELECT * FROM read_invoice([]::VARCHAR[], allow_empty := true)
UNION ALL BY NAME
SELECT * FROM ingested;
```

From the first release on, fields are only added, never renamed or retyped.

**Pre-booking checks.** Before an invoice is paid it should be read cleanly, structurally valid, add up,
and not be a duplicate. Each check is a column, so a person sees why an invoice is held:

```sql
CREATE OR REPLACE TABLE checks AS
WITH inv AS (
    SELECT * FROM read_invoice('test/data/committed/kosit/{standard,extension}/*.xml', ignore_errors := true)
), findings AS (
    SELECT filename, count(*) AS violations
    FROM validate_document('test/data/committed/kosit/{standard,extension}/*.xml')
    WHERE severity = 'error'
    GROUP BY filename
)
SELECT inv.filename, number, seller.name AS seller, currency, type_code, totals.payable,
       status = 'ok' AS read_ok,
       coalesce(violations, 0) = 0 AS valid,
       abs(totals.line_net - list_sum([l.net_amount FOR l IN lines IF l.parent_line_id IS NULL])) <= 0.01 AS lines_add_up,
       abs(totals.tax_exclusive + totals.tax - totals.tax_inclusive) <= 0.01 AS vat_adds_up,
       abs(totals.tax_inclusive - coalesce(totals.prepaid, 0) + coalesce(totals.rounding, 0) - totals.payable) <= 0.01 AS payable_adds_up,
       count(*) OVER (PARTITION BY coalesce(seller.vat_id, seller.name), number, currency) > 1 AS duplicate
FROM inv LEFT JOIN findings USING (filename)
WHERE inv.status IN ('ok', 'warning');

-- what can be booked, and why the rest is held
SELECT read_ok AND valid AND lines_add_up AND vat_adds_up AND payable_adds_up AND NOT duplicate AS bookable,
       count(*) AS invoices
FROM checks GROUP BY ALL ORDER BY ALL;
```

A NULL in a check (a missing total) is not `true`, so the invoice is held. `duplicate` holds every copy
of the same invoice (same seller, number and currency): suppliers resend, and the same invoice may
arrive as PDF and as XML. `payable_adds_up` also holds invoices whose amount due includes something
outside the model, such as the third-party payments of the XRechnung extension (`05.01a` in the KoSIT
suite): read those from `raw`.

`validate_document` never fails on a file's content: an unreadable file is a row (`kind` `io`,
`syntax`, `pdf` or `limit`), so it needs no `ignore_errors`. No row at all means valid.

**Credit notes.** EN 16931 amounts are positive on a credit note too; the document type says which way
the money goes. Net them with the type code (`381` credit note, also `261`, `262`, `296`, `308`, `396`,
`420`, `458`, `532`):

```sql
SELECT seller.name AS seller, currency,
       sum(CASE WHEN type_code IN ('381', '261', '262', '296', '308', '396', '420', '458', '532')
                THEN -totals.payable ELSE totals.payable END) AS net_payable,
       count(*) AS documents
FROM read_invoice('test/data/committed/corpus/UBL/*.xml', ignore_errors := true)
WHERE status IN ('ok', 'warning')
GROUP BY ALL ORDER BY seller, currency;
```

A corrected invoice (`384`) carries its own signs: take its amounts as they are.

**Due dates.** Many invoices state the due date only as text in `payment.terms` ("netto bis
04.07.2018"); `due_date` is then NULL. With the warning `map.due_date` the date may be the cash discount
deadline or the first of several instalments. A payment run should not drop them silently:

```sql
SELECT CASE WHEN due_date IS NULL THEN 'review terms'
            WHEN due_date < DATE '2026-12-12' THEN 'overdue'
            WHEN due_date < DATE '2026-12-12' + INTERVAL 7 DAY THEN 'due this week'
            ELSE 'later' END AS queue,
       count(*) AS invoices, sum(totals.payable) AS amount
FROM read_invoice('test/data/committed/corpus/**', ignore_errors := true)
WHERE status IN ('ok', 'warning')
GROUP BY ALL ORDER BY ALL;
```

**Export** works with DuckDB's `COPY`. Parquet keeps the nested types; CSV writes structs and lists as
text, so flatten what the ERP needs first:

```sql
COPY (SELECT filename, status, type_code, number, issue_date, due_date, payment.terms AS terms,
             seller.name AS seller, seller.vat_id AS seller_vat_id, currency,
             totals.tax_exclusive AS net, totals.tax AS vat, totals.payable
      FROM read_invoice('test/data/committed/kosit/standard/*.xml', ignore_errors := true)
      ORDER BY filename, document_index)
TO '/tmp/inbox_export.csv' (HEADER);
```

## 7. Fields outside the model

The columns hold every EN 16931 term and a few fields beyond it. Anything else is in `raw`, the source tree
as VARIANT: most EXTENDED-profile fields and national extensions. `read_document` has the
`raw` column by default; `read_invoice` only with `include_raw := true`, so its `SELECT *` stays narrow
(without it, selecting `raw` is a binder error, never a silent NULL). `raw` is the source as it is: a card
number the sender did not mask is in there in full, so leave `raw` out of tables you keep. Either way, `raw` is only built
when the query selects it:

```sql
-- third-party payments of the XRechnung extension: part of the amount due, but not of EN 16931
SELECT number, totals.payable, p."cbc:InstructionID"::VARCHAR AS what, p."cbc:PaidAmount"."#text"::DECIMAL(19,4) AS amount
FROM (SELECT number, totals, unnest(raw."ubl:Invoice"."cac:PrepaidPayment"::VARIANT[]) AS p
      FROM read_invoice('test/data/committed/kosit/extension/05.01a-INVOICE_ubl.xml', include_raw := true));
```

The tree follows these rules:
- Keys use the canonical prefixes `rsm:`/`ram:`/`udt:`/`qdt:` (CII) and `cac:`/`cbc:` (UBL), whatever
  prefixes the file used.
- UBL document roots (Invoice, CreditNote, Order, ...) get the prefix `ubl:`, also when the file uses a default namespace (`ubl:Invoice`).
- Attributes are `@name`, and the text of an element with attributes is `#text`.
- An element that occurs more than once becomes a list; an element that occurs once is an object.
  The same path can therefore be a list in one file and an object in another (one invoice line vs
  several). Ask the type before indexing, or normalise with a `CASE`:

```sql
SELECT filename,
       variant_typeof(raw."rsm:CrossIndustryInvoice"."rsm:SupplyChainTradeTransaction"."ram:IncludedSupplyChainTradeLineItem") AS line_items
FROM read_document(['test/data/committed/corpus/CII/EN16931_OEPNV.cii.xml',
                    'test/data/committed/corpus/CII/EN16931_Einfach.cii.xml'])
ORDER BY filename;
```

One line gives `OBJECT(...)`, several give `ARRAY(n)`. To treat both alike, branch on the type:

```sql
SELECT filename,
       CASE WHEN variant_typeof(li) LIKE 'ARRAY%' THEN variant_array_length(li) ELSE 1 END AS line_items
FROM (SELECT filename, raw."rsm:CrossIndustryInvoice"."rsm:SupplyChainTradeTransaction"."ram:IncludedSupplyChainTradeLineItem" AS li
      FROM read_document('test/data/committed/corpus/CII/EN16931_{OEPNV,Einfach}.cii.xml'))
ORDER BY filename;
```

- Read values out with a cast (`::VARCHAR`, `::DECIMAL(19,4)`): a VARIANT prints as a struct, and the
  JSON operators (`->>`) do not apply to it.

## 8. Documents that are not files: the scalars

When the bytes come from a table, for example a mail archive with attachments as BLOBs, use the
scalars. They take a BLOB or XML text:

```sql
SELECT filename, d.format, d.profile, d.error
FROM (SELECT filename, document_detect(content) AS d
      FROM read_blob('test/data/committed/akretion/xml/*.xml'))
ORDER BY filename;
```

`document_detect` never fails on content: unknown or hostile input gives `format = 'unknown'` and the
reason in `error`. `document_parse` returns the canonical document as VARIANT, and fails with
`[map.not_yet]` for a document without a model yet and `[detect.unknown]` for anything else. `pdf_attachments` lists what a PDF
carries; it is NULL for a BLOB that is not a PDF, so a mixed column of mail attachments works:

```sql
SELECT a.name, a.relationship, document_parse(a.content).number AS number
FROM (SELECT unnest(pdf_attachments(content)) AS a
      FROM read_blob('test/data/committed/akretion/pdf/invoice_EN16931.pdf'))
WHERE a.name = 'factur-x.xml';
```

Which field holds what? `erpl_edi_model()` is the data dictionary: every field with its type, its EN 16931
business terms and a description. Search it by word or by term:

```sql
SELECT path, type, business_terms, description FROM erpl_edi_model()
WHERE description ILIKE '%delivery note%' OR list_contains(business_terms, 'BT-10');
```

In a path, `[]` marks a list. In SQL, pick one element with `[1]`, or go through all with a list
comprehension. `payment.accounts[].iban` and `lines[].buyer_accounting_reference`, for example:

```sql
SELECT number,
       buyer_reference,                                                       -- Leitweg-ID of public buyers
       replace(payment.accounts[1].iban, ' ', '') AS iban,                    -- some senders write spaces
       coalesce(despatch_advice_reference,
                [l.despatch_advice_reference FOR l IN lines IF l.despatch_advice_reference IS NOT NULL][1]) AS delivery_note,
       buyer_accounting_reference AS cost_centre,
       [l.buyer_accounting_reference FOR l IN lines] AS cost_centre_per_line,
       payment.terms                                                          -- cash discount (Skonto), as text
FROM read_invoice(['test/data/committed/kosit/standard/03.07a-INVOICE_ubl.xml',
                   'test/data/committed/kosit/standard/01.10a-INVOICE_ubl.xml']);
```

XRechnung writes a cash discount into the terms as `#SKONTO#TAGE=14#PROZENT=2.00#`; one row per discount:

```sql
SELECT number, d[1]::INTEGER AS days, d[2]::DECIMAL(5, 2) AS percent
FROM (SELECT number, unnest(regexp_extract_all(payment.terms, '#SKONTO#TAGE=(\d+)#PROZENT=([\d.]+)#', 0)) AS t
      FROM read_invoice('test/data/committed/kosit/standard/01.10a-INVOICE_ubl.xml')),
     LATERAL (SELECT [regexp_extract(t, 'TAGE=(\d+)', 1), regexp_extract(t, 'PROZENT=([\d.]+)', 1)] AS d);
```

All EN 16931 terms have a field. An empty `business_terms` marks a field EN 16931 does not have, or a group
without a number of its own (`invoiced_object`: its `id` and `scheme` have one). Beyond EN 16931 there are
the order and delivery note of each line (collective invoices) and `other_parties` (an invoice recipient
who is not the buyer, for example).

## 9. Remote files

Any file system DuckDB can read works. With `httpfs` loaded:

```text
SELECT status, number, totals.payable
FROM read_invoice('s3://my-bucket/ap-inbox/2026/**', ignore_errors := true);
```

Over `https://` a single URL or a list of URLs works; a glob does not (HTTP has no directory
listing; `read.glob` says so). A connection that fails midway is a `read.io` error row under
`ignore_errors`.
