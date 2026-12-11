---
name: erpl-edi-read-inbox
description: >
  Read a folder of e-invoices (ZUGFeRD/Factur-X PDFs, XRechnung CII or UBL, Peppol BIS Billing 3) into
  DuckDB with the erpl_edi extension: one typed row per invoice in the EN 16931 model, format and profile
  detection, line items, totals checks, error rows for files that do not read, and the raw source tree for
  fields outside the model. Use when the user wants to load, inspect, reconcile or export supplier invoices,
  asks what format or profile an e-invoice file is, or why an e-invoice will not read.
---

# Read an e-invoice inbox with erpl_edi

## Setup

```text
INSTALL erpl_edi FROM 'https://get.erpl.io';
LOAD erpl_edi;
```

## Pick the function

| Need | Use |
|---|---|
| Invoices as typed rows: number, dates, parties, totals, lines | `read_invoice(files)` |
| Any document, with what was detected, the canonical document and the raw tree as VARIANT | `read_document(files)` |
| Bytes that are not files (BLOB columns, mail attachments) | `document_detect(content)`, `document_parse(content)`, `pdf_attachments(content)` |
| Which fields exist and their types | `erpl_edi_model()` |

`files` takes a path, a glob (`'inbox/**/*.{pdf,xml}'`) or a list of paths. Local files, `s3://` and
`https://` all work. The format is detected from the content, never from the file name.

## Recipes

What is in the folder:

```sql
SELECT format, syntax, container, profile, count(*) AS files
FROM read_document('test/data/committed/akretion/**/*.{pdf,xml}', include_raw := false)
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

Arithmetic plausibility, which needs no validator:

```sql
SELECT filename, totals.tax_exclusive + totals.tax AS computed, totals.tax_inclusive
FROM read_invoice('test/data/committed/corpus/CII/*.xml')
WHERE abs(totals.tax_exclusive + totals.tax - totals.tax_inclusive) > 0.01;
```

Files that do not read come back as rows, not as a failed query:

```sql
SELECT filename, error
FROM read_document(['test/data/committed/kosit/LICENSE', 'test/data/committed/akretion/pdf/invoice_EN16931.pdf'],
                   ignore_errors := true);
```

## Fields outside the model: `raw`

`raw` is the source tree as VARIANT:
- keys are `prefix:Name`, with the canonical prefixes `rsm`, `ram`, `udt`, `qdt` for CII and `ubl` (the document root), `cac`, `cbc`
  for UBL;
- an attribute becomes `@name`;
- an element with attributes keeps its text as `#text`;
- an element that repeats becomes a list.

```sql
SELECT raw."ubl:Invoice"."cbc:CustomizationID"::VARCHAR AS customization
FROM read_document('test/data/committed/kosit/standard/01.01a-INVOICE_ubl.xml');
```

## Reading the detection columns

- **`format`**: one of `zugferd`, `xrechnung`, `peppol`, `cii`, `ubl`, `order-x`, or `none` for a PDF
  without an e-invoice.
  - A CII invoice inside a PDF is always `zugferd`, whatever its profile.
  - An XRechnung is recognised by its specification identifier (BT-24), not by the file name.
- **`profile`**: `MINIMUM`, `BASIC WL`, `BASIC`, `EN16931`, `EXTENDED`, `XRECHNUNG`, `BIS Billing 3.0`.
- **`warnings`**:
  - `map.not_yet`: a recognised format without a mapping yet (ZUGFeRD 1.0, Order-X); use `raw`.
  - `map.date`, `map.value`: a date or number in the source could not be read; the field is NULL, the
    source text is in `raw` at the warning's location.
  - `pdf.xmp_profile`: the PDF's XMP metadata names a different profile than the XML does.
  - `pdf.attachment_skipped`: one candidate attachment could not be decoded; the invoice came from another.
  - `pdf.hybrid_override`: a hybrid-reference PDF hides objects from old readers (free in the xref table, in use
    in `/XRefStm`); erpl_edi reads them like PDF 1.5 readers do, an older viewer may show a different file.
  - `read.not_an_invoice`: `read_invoice` got a document that is not an invoice; its invoice columns are NULL.

## When a file does not read

The error ends with a rule in brackets:

| Rule | Meaning | Next step |
|---|---|---|
| `read.no_files` | the path or glob matches no file | check the path; globs are relative to the working directory |
| `read.io` | a listed file cannot be opened or read (missing, no permission, network error) | check the path and access; with `ignore_errors := true` it is an error row |
| `detect.unknown` | neither a PDF nor XML | check that the file is really an invoice |
| `xml.malformed` | the XML is broken at the byte shown | open the file at that offset |
| `xml.doctype` | the file has a DTD, which is refused for safety | remove the DOCTYPE |
| `pdf.encrypted` | the PDF is encrypted | ask the sender for an unencrypted copy |
| `detect.format_mismatch` | `format :=` was given and the file is something else | drop `format :=` or fix the file list |
| `xml.namespace` | a prefix is used without a declaration | the XML is broken; ask the sender |
| `xml.internal` | an unexpected parser failure | report it with the file |
| `pdf.malformed` | the PDF structure is broken | ask the sender for a new copy |
| `pdf.cycle` | the PDF references itself in a loop | ask the sender for a new copy |
| `pdf.unsupported_filter` | a stream compression erpl_edi does not read | ask the sender for a standard PDF/A-3 |
| `pdf.absurd_size` | a size field in the PDF is impossible | treat as hostile |
| `document.unmapped` | `document_parse` on a document without a model yet | use `read_document`'s `raw` |
| `limit.input_bytes` | the file is larger than `maximum_object_size` (16 MiB) | raise `maximum_object_size` if the file is genuinely large |
| `limit.decoded_bytes`, `limit.nodes`, `limit.depth`, `limit.namespaces`, `limit.attachments`, `limit.work` | a fixed safety limit was hit | almost certainly not a legitimate invoice; these cannot be raised |
| `limit.memory` | memory ran out while parsing | raise DuckDB's `memory_limit` or read fewer files at once |

A cancelled query (Ctrl-C) stops; it is never an error row.

`read_invoice` returns every file. A PDF without an embedded invoice (`format = 'none'`) or another
document class (`order-x`) is a row with NULL invoice columns and the warning
`read.not_an_invoice`; it is not an error. PDFs without XML need extraction from the page, which is
planned for a later release.
