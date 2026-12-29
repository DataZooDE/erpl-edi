<a name="top"></a>

<p align="center">
  <img src="docs/assets/erpl-logo.png" alt="ERPL logo" width="96" height="96">
</p>

<h1 align="center">ERPL EDI</h1>
<p align="center"><strong>E-invoices and EDI in DuckDB, in plain SQL</strong></p>

<p align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-BSL%201.1-blue.svg" alt="License: BSL 1.1"></a>
  <a href="https://duckdb.org"><img src="https://img.shields.io/badge/DuckDB-2.0.1-green.svg" alt="DuckDB 2.0.1"></a>
  <a href="https://github.com/DataZooDE/erpl-edi/actions/workflows/ci.yml"><img src="https://github.com/DataZooDE/erpl-edi/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
  <a href="#claude-code-plugin"><img src="https://img.shields.io/badge/Claude_Code-skills_plugin-8A2BE2.svg" alt="Claude Code plugin"></a>
</p>

<p align="center"><img src="docs/assets/header.svg" alt="Invoices and EDI files from many formats are read into one typed DuckDB table, and written back out as XRechnung, ZUGFeRD, KSeF, EDIFACT, X12 or SAP IDocs" width="860"></p>

`erpl_edi` is a DuckDB extension that reads business documents into tables and writes them from tables.

- **Read** e-invoices (ZUGFeRD / Factur-X PDF and XML, including ZUGFeRD 1.0; XRechnung CII and UBL; Peppol BIS
  Billing 3; Polish KSeF FA(3)) and EDI invoices (EDIFACT INVOIC, X12 810). Every format comes back as the same typed
  row: number, dates, parties, VAT breakdown, totals and lines.
- **Read** orders, order confirmations, despatch advices (ASN) and X12 830 forecasts from EDIFACT, X12 and UBL
  (preview).
- **Write** XRechnung, Peppol, UBL and CII files, ZUGFeRD PDFs, KSeF FA(3), EDIFACT INVOIC and X12 810 from a billing
  table, checked before anything is written.
- **Check** files against their XSD, turn invoices into SAP INVOIC02 IDocs, and read SAP's INVOIC02 billing IDocs
  back into invoices, for example to send them as XRechnung (preview).

Who it is for: accounts payable teams with an inbox of e-invoices, developers who must issue e-invoices (in Germany
from 1 January 2027), EDI engineers, and SAP teams. You need SQL, not XML.

It is part of the [erpl](https://erpl.io) family, next to [`erpl_idoc`](https://github.com/DataZooDE/erpl-idoc)
(SAP IDocs) and `erpl_rfc` (SAP RFC).

## Install

```text
-- start DuckDB with `duckdb -unsigned`
INSTALL erpl_edi FROM 'https://get.erpl.io';
LOAD erpl_edi;
```

`SELECT erpl_edi_version()` shows which version you have; the [changelog](CHANGELOG.md) says what is new and
not yet released.

The builds on get.erpl.io are not signed by DuckDB, so DuckDB loads them only with unsigned extensions allowed. In
Python:

```text
import duckdb
con = duckdb.connect(config={'allow_unsigned_extensions': 'true'})
con.sql("INSTALL erpl_edi FROM 'https://get.erpl.io'; LOAD erpl_edi")
df = con.sql("SELECT number, issue_date, seller.name, totals.payable FROM read_invoice('inbox/**', ignore_errors := true)").df()
```

Other clients take the same option when they open the database. The setting cannot be changed while the database
runs.

## Your first query

Point `read_invoice` at your inbox folder. Every file becomes a row, whatever its format; a file that is broken or is
not an invoice is a row too, with a `status` that says why:

```text
SELECT status, format, number, issue_date, seller.name AS seller, totals.payable, filename
FROM read_invoice('inbox/**', ignore_errors := true)
ORDER BY status, issue_date;
```

The queries below use the sample files of this repository. Run them from a checkout:

```text
git clone https://github.com/DataZooDE/erpl-edi && cd erpl-edi
duckdb -unsigned -cmd "LOAD erpl_edi"     # after the INSTALL above, once
```

Four invoices in four formats, one result:

```sql
SELECT format, container, number, issue_date, seller.name AS seller, currency, totals.payable
FROM read_invoice(['test/data/committed/akretion/pdf/invoice_EN16931.pdf',
                   'test/data/committed/kosit/standard/01.01a-INVOICE_ubl.xml',
                   'test/data/committed/staedi/invoic_d97b.edi',
                   'test/data/committed/ksef/fa3/cs-KSeF.Client.Tests.Core-invoice-template-fa-3-with-custom-Subject2.xml'])
ORDER BY format;
```

```text
┌───────────┬───────────┬────────────────────┬────────────┬────────────────────────┬──────────┬───────────┐
│  format   │ container │       number       │ issue_date │         seller         │ currency │  payable  │
├───────────┼───────────┼────────────────────┼────────────┼────────────────────────┼──────────┼───────────┤
│ edifact   │ edi       │ 342459             │ 2006-05-15 │ BÜTTNER WIDGET COMPANY │ USD      │ 2137.5800 │
│ ksef      │ xml       │ FA/GRQMB-1/05/2025 │ 2025-09-01 │ Elektrownia S.A.       │ PLN      │   53.6300 │
│ xrechnung │ xml       │ 123456XX           │ 2016-04-04 │ [Seller name]          │ EUR      │  336.9000 │
│ zugferd   │ pdf       │ F20260023          │ 2026-01-31 │ LE FOURNISSEUR         │ EUR      │  104.9000 │
└───────────┴───────────┴────────────────────┴────────────┴────────────────────────┴──────────┴───────────┘
```

The format comes from the content, never from the file name. Dates are `DATE`, amounts `DECIMAL`, and parties, lines
and the VAT breakdown are nested `STRUCT`s and lists.

## What you can do

### Read an accounts payable inbox

The lines, flattened:

```sql
SELECT number, l.id, l.item.name, l.quantity, l.unit, l.net_amount, l.vat.rate
FROM read_invoice('test/data/committed/corpus/CII/EN16931_Einfach.cii.xml'), UNNEST(lines) AS t(l);
```

A check that needs no validator: do the lines add up to the line total? (`IS DISTINCT FROM` also catches a missing
total.)

```sql
SELECT filename, totals.line_net, list_sum([l.net_amount FOR l IN lines IF l.parent_line_id IS NULL]) AS sum_lines
FROM read_invoice('test/data/committed/corpus/CII/*.xml')
WHERE totals.line_net IS DISTINCT FROM list_sum([l.net_amount FOR l IN lines IF l.parent_line_id IS NULL]);
```

Broken files do not stop the query. Each one says what is wrong, with a stable rule you can group by:

```sql
SELECT regexp_extract(filename, '[^/]+$') AS file, status, coalesce(error.rule, warnings[1].rule) AS rule
FROM read_invoice('test/data/debris/*', ignore_errors := true)
ORDER BY file;
```

```text
┌───────────────────────┬──────────────┬─────────────────────┐
│         file          │    status    │        rule         │
├───────────────────────┼──────────────┼─────────────────────┤
│ README.md             │ error        │ detect.unknown      │
│ catalog.xml           │ unrecognised │ read.not_an_invoice │
│ empty.xml             │ error        │ read.empty          │
│ header_only.pdf       │ error        │ pdf.malformed       │
│ login_page.xml        │ error        │ detect.unknown      │
│ truncated_invoice.pdf │ error        │ pdf.damaged         │
│ truncated_invoice.xml │ error        │ xml.malformed       │
│ truncated_tail.pdf    │ warning      │ pdf.damaged         │
│ xhtml_page.xml        │ error        │ detect.unknown      │
└───────────────────────┴──────────────┴─────────────────────┘
```

Anything the model does not cover is in `raw`, the complete source tree:

```sql
SELECT raw."rsm:CrossIndustryInvoice"."rsm:ExchangedDocumentContext"."ram:GuidelineSpecifiedDocumentContextParameter"."ram:ID"::VARCHAR AS guideline
FROM read_document('test/data/committed/akretion/xml/factur-x-extended.xml');
```

Guides: [reading an inbox](docs/guides/01-reading-an-inbox.md) (formats, the daily job, plausibility checks,
`raw`), [errors and warnings](docs/guides/03-errors.md) (every rule and what to do).

### Write e-invoices from your billing table

One row per invoice, with columns named as in `erpl_edi_model()`. Leave out what you do not have: totals and the VAT
breakdown are computed. `check_invoice` lists every problem before anything is written:

```sql
CREATE TABLE billing AS
SELECT 'RE-2026-0001' AS number, DATE '2026-12-15' AS issue_date, DATE '2027-01-14' AS due_date, 'EUR' AS currency,
       '04011000-12345-34' AS buyer_reference,
       {'name': 'Muster GmbH', 'vat_id': 'DE123456789', 'address': {'city': 'Berlin', 'postcode': '10115', 'country': 'DE'},
        'contact': {'name': 'Erika Muster', 'phone': '+49 30 123', 'email': 'rechnung@muster.example'},
        'electronic_address': {'scheme': 'EM', 'id': 'rechnung@muster.example'}} AS seller,
       {'name': 'Kunde AG', 'address': {'city': 'Hamburg', 'postcode': '20095', 'country': 'DE'},
        'electronic_address': {'scheme': 'EM', 'id': 'eingang@kunde.example'}} AS buyer,
       {'means_code': '58', 'accounts': [{'iban': 'DE02120300000000202051'}]} AS payment,
       [{'quantity': 3, 'unit': 'H87', 'price': {'net': 19.99}, 'vat': {'category': 'S', 'rate': 19}, 'item': {'name': 'Pumpe'}}] AS lines;

SELECT number, check_invoice(b, 'xrechnung') AS problems FROM billing b;

COPY (SELECT * FROM billing) TO 'out/xrechnung' (FORMAT xrechnung, OVERWRITE);

SELECT number, totals.tax, totals.payable FROM read_invoice('out/xrechnung/*.xml');
```

The same columns write the other formats: `FORMAT peppol`, `ubl`, `cii`, `zugferd` (a PDF/A-3 with your logo and the
XML inside), `ksef`, `edifact` and `x12`. Each format has rules of its own, and `check_invoice(b, 'peppol')` (or
`'edifact'`, `'ksef'`, …) names what a row still lacks: Peppol wants an electronic address from the EAS code list
instead of `EM`, EDIFACT has no place for `buyer_reference`, and KSeF needs Polish VAT rates. Every problem names the
invoice, the field and the remedy, for example `'Stk' is not a UN/ECE unit; pieces are H87 or C62`. Every file written from the test corpus passes the official
validators (KoSIT, Mustang, veraPDF, xmllint with the FA(3) schema, Smooks, stupidedi).

Guides: [XRechnung, Peppol, UBL, CII](docs/guides/05-writing-invoices.md), [ZUGFeRD PDF](docs/guides/07-zugferd-pdf.md),
[EDIFACT and X12](docs/guides/06-edi.md#write-edifact-and-x12), [KSeF](docs/guides/09-ksef.md#5-writing-fa3).

### EDIFACT and X12

`read_invoice` reads INVOIC and 810 next to the XML formats. One file can hold many messages; each is a row.
`edi_segments` shows the raw segments when a partner's file needs a closer look (`document_index` is NULL for the
envelope, and counts the messages from 0):

```sql
SELECT document_index, segment_index, tag, elements
FROM edi_segments('test/data/committed/staedi/simple810.edi')
LIMIT 6;
```

Every reader also takes `include_segments := true`: the column `segments` puts the message's segments next to the
invoice, each with its `section`, `line` and the groups `within` which it stands, so that a value the columns leave out
is read from the same row.

When a partner means something else by a segment, write a **partner rule**: a `SELECT` with `* REPLACE` that reads the
value with `edi_value`, `edi_values` or `edi_date` ([guide 06, partner rules](docs/guides/06-edi.md#partner-rules),
[example 16](examples/16_partner_rules.sql)). `apply_partner_rules('msg', 'partner_rules')` puts the corrected rows in
the place of the ones read, and stops when two rules match one message or a rule changes the type of a column:

```sql
SELECT number, issue_date, edi_date(segments, 'DTM', '003') AS invoice_date_per_partner
FROM read_invoice('test/data/committed/edinet/x12.810a.edi', include_segments := true);
```

Guide: [EDIFACT and X12](docs/guides/06-edi.md).

### Orders, despatch advices and forecasts (preview)

`read_order`, `read_order_response`, `read_order_change`, `read_despatch_advice` and `read_delivery_schedule` read
EDIFACT, X12 and UBL into one shape per class. What was shipped, per package and line:

```sql
SELECT format, number, line.package_id, line.ssccs, line.order_reference,
       coalesce(line.item.standard_id.id, line.item.seller_item_id, line.item.buyer_item_id) AS article,
       line.quantity, line.unit
FROM (SELECT format, number, unnest(lines) AS line
      FROM read_despatch_advice(['test/data/committed/apiome/03-typical-desadv-d01b.edi',
                                 'test/data/committed/lailarallc/856_clean.edi']))
ORDER BY ALL;
```

Preview means the column names of these classes may still change in a later release; pin the extension version in
integrations. Guide: [orders and despatch advices](docs/guides/08-orders-and-despatch.md).

### Polish KSeF

Read FA(3) invoices into the same model, with a `ksef` column for what only KSeF has; write FA(3) files for upload;
build and XAdES-sign the KSeF login request. Guide: [KSeF](docs/guides/09-ksef.md).

### Check files against their schema

`validate_document` checks each file against the XSD of its profile and returns one row per violation, with an XPath:

```sql
SELECT regexp_extract(filename, '[^/]+$') AS file, rule, location, message
FROM validate_document(['test/data/committed/kosit/standard/01.01a-INVOICE_ubl.xml',
                        'test/data/xsd_mutants/ubl_bad_date.xml',
                        'test/data/xsd_mutants/cii_missing_settlement.xml'])
ORDER BY file;
```

The valid KoSIT invoice gives no row; the two broken files give one each, such as `xsd.datatype` at
`/ubl:Invoice[1]/cbc:IssueDate[1]`: `'2016-13-04' is not a valid xs:date`.

ZUGFeRD 1.0 and Order-X have no schema here and give one `xsd.no_schema` info row; for EDIFACT and X12 the envelope
is checked (counts, control numbers, cut-off messages). This is structural validation only; the business rules
(Schematron) are not run. Guide:
[validation](docs/guides/02-validation.md).

### Into SAP as INVOIC02 IDocs (preview)

`invoice_to_invoic02` turns `read_invoice` rows into INVOIC02 records, which the
[`erpl_idoc`](https://github.com/DataZooDE/erpl-idoc) extension writes as an IDoc file. Your vendor numbers, company
codes, tax codes and units come from a mapping table; a value without a mapping rejects the invoice with the reason,
nothing is guessed. Guide: [invoices to SAP IDocs](docs/guides/04-invoices-to-sap-idocs.md).

### From SAP: billing IDocs into invoices and XRechnung (preview)

The other way: `invoic02_to_invoice` reads the INVOIC02 IDocs SAP's SD billing writes into the same columns as
`read_invoice`, through the same mapping table read backwards (its `in` and `both` rows). `check_invoice` then names
what an IDoc does not carry and XRechnung needs (the Leitweg-ID, the electronic addresses, a seller contact); add it
from your master data in SQL and `COPY … (FORMAT xrechnung)`. Whatever the invoice cannot hold is a warning that names
its record (`segnum 24 E1EDK05+ZFHF`), never dropped silently. Needs erpl_idoc v2026.12.18 or later.

```sql
INSTALL erpl_idoc FROM community; LOAD erpl_idoc;
SELECT number, issue_date, buyer.name AS buyer, len(lines) AS lines, totals.payable, status
FROM invoic02_to_invoice('test/data/committed/idoc/samples/synthetic/invoic02_de_sd_billing.idoc',
                         'test/data/committed/idoc/invoic02.dict.csv');
```

Guide: [from SAP](docs/guides/04-invoices-to-sap-idocs.md#6-from-sap-invoic02-idocs-back-into-invoices); the whole
story from IDoc file to XRechnung file is [example 14](examples/14_sap_billing_to_xrechnung.sql).

## What is supported

| Format | Read | Write |
|---|---|---|
| ZUGFeRD / Factur-X 2.x: PDF and XML, MINIMUM to EXTENDED | ✅ | ✅ PDF/A-3: EN 16931, XRechnung, EXTENDED |
| ZUGFeRD 1.0: BASIC, COMFORT, EXTENDED | ✅ | – |
| XRechnung 3.x / 2.x, CII and UBL | ✅ | ✅ |
| Peppol BIS Billing 3, invoices and credit notes | ✅ | ✅ |
| EN 16931 UBL and CII | ✅ | ✅ |
| KSeF FA(3) | ✅ | ✅ |
| EDIFACT INVOIC (D93A to D20B, EANCOM) | ✅ | ✅ D96A, D01B |
| X12 810 (003010 to 008010) | ✅ | ✅ 004010, 005010 |
| Orders: EDIFACT ORDERS, X12 850, UBL Order and OrderChange | preview | planned |
| Order confirmations: X12 855, UBL OrderResponse | preview | planned |
| Despatch advices: EDIFACT DESADV, X12 856, UBL DespatchAdvice | preview | planned |
| Forecasts: X12 830 | preview | planned |
| SAP INVOIC02 IDoc, from any invoice above (with erpl_idoc) | preview: SD billing output, into invoices | preview |
| SAP ORDERS05, ORDRSP and DESADV IDocs | not supported | – |
| Order-X, KSeF FA(2), EDIFACT ORDRSP, ORDCHG, DELFOR, DELJIT, RECADV, X12 860 to 862 | recognised, kept in `raw` | – |
| VDA, ENGDAT | waiting for sample files | – |
| PDFs without embedded XML (plain or scanned), read by an LLM (Gemini, OpenAI) | yes (accuracy: [guide 10](docs/guides/10-llm-extraction.md)) | – |

`status = 'unmapped'` marks a recognised document without a reader yet; its content is in `raw`. Extraction from
PDFs without embedded XML (plain or scanned) can be read with an LLM: `llm := 'fallback'` and a `datazoo_ai` secret
send such a PDF to Gemini or OpenAI, and the row has `status = 'extracted'`
([guide 10](docs/guides/10-llm-extraction.md)).

## Documentation

| Guide | For |
|---|---|
| [01 Reading an inbox](docs/guides/01-reading-an-inbox.md) | formats and profiles, `status`, lines, plausibility checks, the daily job, `raw`, remote files |
| [02 Validation](docs/guides/02-validation.md) | `validate_document`, which schema is used, a gate in one query |
| [03 Errors and warnings](docs/guides/03-errors.md) | every rule: what it means and what to do |
| [04 Invoices into SAP](docs/guides/04-invoices-to-sap-idocs.md) | the mapping table, rejections, writing the IDoc file with erpl_idoc; SAP's billing IDocs back into invoices and XRechnung |
| [05 Writing e-invoices](docs/guides/05-writing-invoices.md) | XRechnung, Peppol, UBL, CII from billing tables; `check_invoice`; what is computed |
| [06 EDIFACT and X12](docs/guides/06-edi.md) | reading and writing INVOIC and 810, segments, envelopes, partner quirks |
| [07 ZUGFeRD PDFs](docs/guides/07-zugferd-pdf.md) | profiles, language, logo, your own template |
| [08 Orders and despatch](docs/guides/08-orders-and-despatch.md) | orders, confirmations, ASNs with packages and SSCCs, forecasts per week |
| [09 KSeF](docs/guides/09-ksef.md) | reading and writing FA(3), corrections, the KSeF login |
| [10 LLM extraction](docs/guides/10-llm-extraction.md) | PDFs without XML: providers, what is sent, cost, review, storing the results |
| [Function reference](docs/reference.md) | every function, its arguments and columns, and the settings |
| [Changelog](CHANGELOG.md) | what changed in each release, and what to act on |

**Examples.** [`examples/`](examples/README.md) holds one runnable script per task, from an AP inbox to KSeF. Each
shows its results and ends with checks. Run one from a checkout with
`duckdb -unsigned -cmd "LOAD erpl_edi" < examples/01_ap_inbox.sql`.

## Claude Code plugin

`plugins/erpl-edi` is a Claude Code plugin. Its skills let Claude do the tasks above for you: read an inbox and explain
what is wrong with a file, check files, write e-invoices and EDI, read orders and ASNs, work with KSeF, and prepare
SAP IDocs or read SAP's billing IDocs back.

```text
/plugin marketplace add DataZooDE/erpl-edi
/plugin install erpl-edi@erpl-edi
```

## Scope and limits

- **Validation is structural.** `validate_document` checks the XSD. EN 16931, XRechnung and Peppol business rules
  (Schematron) are not run: a schema-valid file with wrong VAT arithmetic passes. For legal validation use the KoSIT
  validator or Mustang. The files `erpl_edi` writes pass them.
- **One embedded invoice per PDF.** A PDF with more than one candidate gives the warning
  `pdf.multiple_candidates`; `pdf_attachments` lists them all. Encrypted PDFs are refused (`pdf.encrypted`).
- **Hostile input is bounded.** DTDs are refused (no entity bombs, no XXE); file size (16 MiB by default),
  decompressed size, node count, depth and attachments are capped. Ctrl-C stops a long query.
- **SAP IDocs: INVOIC02 only.** ORDERS05, ORDRSP and DESADV IDocs are not supported: a type starts only when a
  committed definition and a sample that SAP produced exist, and none does for these yet
  ([ADR 0011](docs/adr/0011-idoc-to-classes.md), "Scope" and decision 12). An ORDERS05 file read with
  `invoic02_to_invoice` is a row with status `not_an_invoice`.
- **Any file system DuckDB has**: local, `s3://`, `https://` and others. Globs are case-sensitive on Linux and S3,
  so prefer `inbox/**` over `*.pdf` and let detection decide.

## Build

```text
git clone --recurse-submodules https://github.com/DataZooDE/erpl-edi && cd erpl-edi
export VCPKG_TOOLCHAIN_PATH=~/vcpkg/scripts/buildsystems/vcpkg.cmake
GEN=ninja make release
make gate      # core tests, SQL tests, doc snippets, examples, plugin check
```

Contributions: read [CLAUDE.md](CLAUDE.md) for the working rules (tests first, realistic SQL tests on real files,
docs in the same commit).

## Telemetry

`erpl_edi` sends pseudonymous telemetry once, when it loads: the extension version, the platform, the DuckDB version
and a hashed machine id. It never sends SQL, paths, file contents or error texts. Turn it off with `DO_NOT_TRACK=1` or
`DATAZOO_DISABLE_TELEMETRY=1` in the environment before DuckDB starts; a database opened with
`enable_external_access = false` sends none either. Details: [TELEMETRY.md](TELEMETRY.md).

## License

[Business Source License 1.1](LICENSE). Production use is allowed, except offering erpl_edi to third parties as a
hosted or embedded service. Each version converts to MPL 2.0 after the change date. Test fixtures keep their own
licences (see `test/data/committed/*/LICENSE*`).
