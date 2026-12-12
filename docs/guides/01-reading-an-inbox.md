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
| `order-x` | a Factur-X style order (detected; mapping comes with the order class) |
| `ksef` | a Polish KSeF FA invoice (detected; mapping comes in a later release) |
| `none` | a PDF without an e-invoice |

| `unknown` | well-formed XML that is not a business document we know |

A PDF that carries an XRechnung-profile CII invoice reports `format = 'zugferd'` (a CII invoice in a
PDF is ZUGFeRD/Factur-X); the `profile` column says `XRECHNUNG`.

### The `status` column

Every file is a row, and `status` says in one word what happened to it:

| `status` | Means | Invoice columns |
|---|---|---|
| `ok` | an invoice, read and mapped, no warnings | filled |
| `warning` | an invoice, read and mapped, with warnings (see `warnings`) | filled; a value that did not fit its column is NULL |
| `unmapped` | a document we recognise but cannot map yet (ZUGFeRD 1.0, KSeF; in `read_document` also orders) | NULL; read it from `raw` (§7) |
| `not_an_invoice` | `read_invoice` only: a recognised document of another class (an Order-X order) | NULL |
| `unrecognised` | readable, but no business document we know: a PDF without an e-invoice, other XML | NULL |
| `error` | the file could not be read; `error` says why | NULL |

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
- Book `status IN ('ok', 'warning')`; send `error` rows to a person; look at `warning` rows before
  booking them (a value that did not fit is NULL).

**Ready to book** means readable, structurally valid and arithmetically plausible. Validation and
arithmetic are separate checks; join them on the file:

```sql
WITH inv AS (
    SELECT * FROM read_invoice('test/data/committed/kosit/standard/*.xml', ignore_errors := true)
), findings AS (
    SELECT filename, count(*) AS violations
    FROM validate_document('test/data/committed/kosit/standard/*.xml')
    WHERE severity = 'error'
    GROUP BY filename
)
SELECT inv.filename, number, seller.name, totals.payable,
       coalesce(violations, 0) = 0 AS valid,
       abs(totals.line_net - list_sum([l.net_amount FOR l IN lines IF l.parent_line_id IS NULL])) <= 0.01 AS sums_ok
FROM inv LEFT JOIN findings USING (filename)
WHERE inv.status IN ('ok', 'warning')
ORDER BY inv.filename;
```

`validate_document` never fails on a file's content: an unreadable file is a row (`kind` `io`,
`syntax`, `pdf` or `limit`), so it needs no `ignore_errors`. No row at all means valid.

**Export** works with DuckDB's `COPY`. Parquet keeps the nested types; CSV writes structs and lists as
text, so flatten what you need first:

```sql
COPY (SELECT filename, status, number, issue_date, seller.name AS seller, totals.payable
      FROM read_invoice('test/data/committed/kosit/standard/*.xml', ignore_errors := true))
TO '/tmp/inbox_export.csv' (HEADER);
```

## 7. Fields outside the model

The EN 16931 model covers the core invoice. Anything else is in `raw`, the source tree as VARIANT. It
includes EXTENDED-profile fields, national extensions and the guideline itself. `read_document` has the
`raw` column by default; `read_invoice` only with `include_raw := true`, so its `SELECT *` stays narrow
(without it, selecting `raw` is a binder error, never a silent NULL). Either way, `raw` is only built
when the query selects it:

```sql
SELECT raw."rsm:CrossIndustryInvoice"."rsm:ExchangedDocumentContext"."ram:GuidelineSpecifiedDocumentContextParameter"."ram:ID"::VARCHAR AS guideline
FROM read_document('test/data/committed/akretion/xml/factur-x-extended.xml');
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

Every field of the model, with its type:

```sql
SELECT path, type FROM erpl_edi_model() WHERE "class" = 'invoice' AND path LIKE 'totals.%';
```

## 9. Remote files

Any file system DuckDB can read works. With `httpfs` loaded:

```text
SELECT status, number, totals.payable
FROM read_invoice('s3://my-bucket/ap-inbox/2026/**', ignore_errors := true);
```

Over `https://` a single URL or a list of URLs works; a glob does not (HTTP has no directory
listing; `read.glob` says so). A connection that fails midway is a `read.io` error row under
`ignore_errors`.
