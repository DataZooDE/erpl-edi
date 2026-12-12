# 01 Reading an accounts-payable inbox

An AP inbox holds mixed files. Typical contents:
- ZUGFeRD or Factur-X PDFs from German and French suppliers;
- XRechnung XML from public-sector workflows;
- Peppol UBL from the network.

`erpl_edi` reads them all into one table. This guide uses the sample files committed under
`test/data/committed`; run it from a checkout of the repository.

## 1. One query for every format

```sql
SELECT format, syntax, container, profile, number, issue_date, seller.name AS seller, totals.payable
FROM read_invoice('test/data/committed/akretion/{pdf,xml}/*.{pdf,xml}')
ORDER BY format, profile;
```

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
| `none` | a PDF without an e-invoice |

`read_invoice` returns a row for every file. A document that is not an invoice (`none`, `order-x`)
has NULL invoice columns and the warning `read.not_an_invoice`, so an inbox never loses a file
silently:

```sql
SELECT filename, format, list_transform(warnings, lambda w: w.rule) AS rules
FROM read_invoice(['test/data/committed/akretion/xml/order-x-basic.xml',
                   'test/data/committed/kosit/standard/01.01a-INVOICE_ubl.xml'])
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

## 5. Broken and unexpected files

By default, a file that cannot be read fails the query, and the error names the file and the rule.
For an inbox, collect the errors instead:

```sql
SELECT filename, error
FROM read_document(['test/data/committed/kosit/LICENSE',
                    'test/data/committed/corpus/CII/EN16931_Einfach.cii.xml'],
                   ignore_errors := true)
ORDER BY filename;
```

`maximum_object_size`, 16 MiB by default, rejects larger files before they are read.

## 6. Fields outside the model

The EN 16931 model covers the core invoice. Anything else is in `raw`, the source tree as VARIANT. It
includes EXTENDED-profile fields, national extensions and the guideline itself:

```sql
SELECT raw."rsm:CrossIndustryInvoice"."rsm:ExchangedDocumentContext"."ram:GuidelineSpecifiedDocumentContextParameter"."ram:ID"::VARCHAR AS guideline
FROM read_document('test/data/committed/akretion/xml/factur-x-extended.xml');
```

The tree follows these rules:
- Keys use the canonical prefixes `rsm:`/`ram:`/`udt:`/`qdt:` (CII) and `cac:`/`cbc:` (UBL), whatever
  prefixes the file used.
- UBL document roots (Invoice, CreditNote, Order, ...) get the prefix `ubl:`, also when the file uses a default namespace (`ubl:Invoice`).
- Attributes are `@name`, and the text of an element with attributes is `#text`.
- An element that occurs more than once becomes a list.

## 7. Documents that are not files: the scalars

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
`[document.unmapped]` for a document without a model yet. `pdf_attachments` lists what a PDF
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

## 8. Remote files

Any file system DuckDB can read works. With `httpfs` loaded:

```text
SELECT number, totals.payable
FROM read_invoice('s3://my-bucket/ap-inbox/2026/**/*.{pdf,xml}');
```
