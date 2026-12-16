<a name="top"></a>

[![License: BSL 1.1](https://img.shields.io/badge/License-BSL%201.1-blue.svg)](LICENSE)
[![DuckDB](https://img.shields.io/badge/DuckDB-2.0.1-green.svg)](https://duckdb.org)
[![CI](https://github.com/DataZooDE/erpl-edi/actions/workflows/ci.yml/badge.svg)](https://github.com/DataZooDE/erpl-edi/actions/workflows/ci.yml)

# ERPL EDI — e-invoices and EDI in DuckDB, in plain SQL

`erpl_edi` is a DuckDB extension that reads business documents into tables. It reads:
- **e-invoices**: ZUGFeRD / Factur-X PDFs and XML, XRechnung (CII and UBL) and Peppol BIS Billing 3;
- **EDI**: EDIFACT INVOIC (D93A to D20B, EANCOM) and X12 810 invoices; other EDIFACT and X12 messages are detected
  and shown segment by segment.

It also writes them: XRechnung, Peppol, UBL and CII files, ZUGFeRD PDFs, EDIFACT INVOIC and X12 810 interchanges.

Every format lands in **one canonical model**. A ZUGFeRD PDF from one supplier and a Peppol UBL file from
another come back as the same typed row: number, dates, parties, VAT breakdown, totals and lines. The
complete source tree stays available next to it as `raw`.

It is part of the [erpl](https://erpl.io) family, next to
[`erpl_idoc`](https://github.com/DataZooDE/erpl-idoc) (SAP IDocs) and `erpl_rfc` (SAP RFC).

> **🤖 Using an AI assistant?** erpl-edi ships a [Claude Code plugin](#-claude-code-plugin) with skills
> organised by task. Install it with `/plugin marketplace add DataZooDE/erpl-edi`, then
> `/plugin install erpl-edi@erpl-edi`.

> SEO topics: DuckDB e-invoice, read ZUGFeRD PDF SQL, Factur-X XML to table, XRechnung UBL CII parser,
> Peppol BIS Billing 3 SQL, EN 16931 invoice model, accounts payable inbox SQL, E-Rechnung einlesen.

## ✨ Highlights

- **One function for the whole AP inbox.** `read_invoice('inbox/**', ignore_errors := true)` reads
  ZUGFeRD/Factur-X PDFs, CII and UBL XML, EDIFACT and X12 in one query and returns one row per invoice (an EDI
  file can hold several), with a `status`
  (`ok`, `warning`, `unmapped`, `not_an_invoice`, `unrecognised`, `error`): nothing in an inbox
  disappears.
- **The format comes from the content, never from the file name.** Each row states:
  - the format: `zugferd`, `xrechnung`, `peppol`, `cii`, `ubl` or `order-x`;
  - the syntax and the container;
  - the version and the profile: `MINIMUM` … `EXTENDED`, `XRECHNUNG`, `BIS Billing 3.0`.
- **Typed EN 16931 model** (`edi_invoice`): `DATE` for dates, `DECIMAL` for amounts, and nested
  `STRUCT`s and lists for parties, the VAT breakdown, lines and attachments. A value that does not fit
  its column is never NULL silently: it comes with a `map.value` warning naming the column.
- **Nothing is lost.** `read_document` returns the canonical document *and* the complete source tree as
  `VARIANT`. Profile extensions and national fields the model does not cover can be queried from the tree.
- **Any file system DuckDB has**: local, `s3://`, `https://` and others. Globs with `{a,b}` alternatives
  and lists of paths are accepted.
- **Hostile input is bounded.** The readers:
  - refuse DTDs, so there are no entity bombs and no XXE;
  - cap input size, decompressed bytes, node count, depth and attachments;
  - check for cancellation while they parse.
  
  With `ignore_errors := true`, a broken file becomes an error row instead of a failed query.
- **Errors you can act on.** Every problem has a stable rule (`read.no_files`, `xml.doctype`,
  `map.value`, …), the file and, where there is one, the fix. `error` and `warnings` are structs, so
  an inbox report is a `GROUP BY error.rule`. [All rules](docs/guides/03-errors.md).
- **Write e-invoices from billing tables.** `COPY (SELECT * FROM billing) TO 'out' (FORMAT xrechnung)`
  writes one XRechnung per row; `peppol`, `ubl` and `cii` work the same way. Totals and the VAT breakdown
  are computed when left out and checked when given. `check_invoice` lists every problem first, each with
  field, business term and remedy (`'Stk' is not a UN/ECE unit; pieces are H87 or C62`). The official
  KoSIT validator and Mustang accept every file written from the test corpus. [Guide](docs/guides/05-writing-invoices.md).
- **ZUGFeRD PDFs from the same rows.** `COPY (SELECT * FROM billing) TO 'out' (FORMAT zugferd)` writes a PDF/A-3
  per invoice: a DIN 5008 page in German, English or French with your logo, and the CII XML inside (EN 16931,
  XRechnung or EXTENDED). veraPDF and Mustang accept them; `read_invoice` reads them back. [Guide](docs/guides/07-zugferd-pdf.md).
- **EDIFACT and X12 for EDI partners.** `COPY (SELECT * FROM billing) TO 'out' (FORMAT edifact, sender '…',
  receiver '…')` writes one INVOIC D96A (or D01B) interchange per invoice; `FORMAT x12` an 810 (004010 or 005010)
  with control numbers from a column. What EDI has no place for is named before writing, and every interchange is
  read back before it is written. Smooks and stupidedi accept every file written from the test corpus.
  [Guide](docs/guides/06-edi.md#write-edifact-and-x12).
- **Structural validation with an XPath.** `validate_document` checks each file against the XSD of its
  detected profile (Factur-X/ZUGFeRD MINIMUM … EXTENDED, XRechnung, UBL 2.1) and returns one row per
  violation. `document_valid(content)` is the boolean form. The rules are compiled in; nothing is downloaded.

### Status

| Area | State |
|---|---|
| Read ZUGFeRD/Factur-X (PDF, XML), XRechnung CII/UBL, Peppol BIS invoices and credit notes | ✅ |
| Detect Order-X, ZUGFeRD 1.0 | ✅ (detected, `raw` only) |
| Structural (XSD) validation: CII profiles, XRechnung, UBL 2.1 (`validate_document`, `document_valid`) | ✅ |
| Write XRechnung (UBL, CII), Peppol BIS, EN 16931 UBL and CII (`COPY … (FORMAT xrechnung)`, `to_xrechnung`, `check_invoice`); every file accepted by KoSIT and Mustang in `make oracle` | ✅ |
| Write ZUGFeRD / Factur-X PDF/A-3b (`COPY … (FORMAT zugferd)`, `to_zugferd_pdf`): EN 16931, XRechnung, EXTENDED; accepted by veraPDF and Mustang | ✅ |
| Read KSeF FA(3) into the same model, with a `ksef` column for what EN 16931 has not ([guide 09](docs/guides/09-ksef.md)); FA(2) detected | ✅ |
| Write KSeF FA(3) for upload (`COPY … (FORMAT ksef)`, `to_ksef`, `check_invoice(b, 'ksef')`), with `drop` for what FA(3) cannot carry; every file valid against the FA(3) schema (xmllint) in `make oracle` ([guide 09](docs/guides/09-ksef.md#5-writing-fa3)) | ✅ |
| KSeF login: build and XAdES-sign the auth request with a key in a `TYPE ksef` secret, verify XAdES signatures of the KSeF C# and Java clients (`ksef_auth_request`, `xades_sign`, `xades_verify`; [guide 09](docs/guides/09-ksef.md#6-the-ksef-login-xades)) | ✅ |
| Read EDIFACT INVOIC and X12 810 into the same invoice model; `edi_segments()`; envelope checks in `validate_document` | ✅ |
| Write EDIFACT INVOIC (D96A, D01B) and X12 810 (004010, 005010) (`COPY … (FORMAT edifact \| x12)`); accepted by Smooks and stupidedi in `make oracle` | ✅ |
| Read orders, order changes, order responses, despatch advices and X12 830 schedules (`read_order`, `read_order_change`, `read_order_response`, `read_despatch_advice`, `read_delivery_schedule`) | preview |
| Write orders, despatch advices, schedules; EDIFACT ORDRSP, ORDCHG, DELFOR, DELJIT, RECADV, X12 860, 861, 862 | planned |
| VDA, ENGDAT | parked until sample files exist |
| LLM extraction from plain PDFs | planned (P5) |
| E-invoices → SAP INVOIC02 IDocs, composing [`erpl_idoc`](https://github.com/DataZooDE/erpl-idoc) | preview (P6 slice) |

---

## 🚀 Install

```text
-- start DuckDB with `duckdb -unsigned` (the setting cannot be changed while the database runs)
INSTALL erpl_edi FROM 'https://get.erpl.io';
LOAD erpl_edi;
```

The builds on get.erpl.io are not signed by DuckDB, so DuckDB loads them only with unsigned extensions allowed. In
Python: `duckdb.connect(config={'allow_unsigned_extensions': 'true'})`; other clients take the same option when they open
the database. Once erpl_edi is a DuckDB community extension,
`INSTALL erpl_edi FROM community` installs a signed build and this setting is no longer needed.

## ⚡ Quick start

The queries below run from a checkout of this repository, against the sample invoices in
`test/data/committed` (KoSIT, the XML-Rechnung corpus and the Factur-X samples, all permissively
licensed).

What is in the folder? One row per document, with the detected format and profile:

```sql
SELECT format, syntax, profile, count(*) AS files
FROM read_document('test/data/committed/corpus/**/*.xml', include_raw := false)
GROUP BY ALL ORDER BY ALL;
```

The invoices as typed rows. The same columns come back for CII, UBL and PDF:

```sql
SELECT number, issue_date, seller.name AS seller, buyer.name AS buyer, currency, totals.payable
FROM read_invoice('test/data/committed/kosit/standard/01.01a-INVOICE_{ubl,uncefact}.xml');
```

A ZUGFeRD PDF works the same way. The embedded `factur-x.xml` is found and read:

```sql
SELECT format, container, profile, number, totals.tax_inclusive, len(lines) AS lines
FROM read_invoice('test/data/committed/akretion/pdf/invoice_EN16931.pdf');
```

Lines, flattened:

```sql
SELECT number, l.id, l.item.name, l.quantity, l.unit, l.net_amount, l.vat.rate
FROM read_invoice('test/data/committed/corpus/CII/EN16931_Einfach.cii.xml'), UNNEST(lines) AS t(l);
```

A sanity check that needs no validator: do the line totals add up? (`IS DISTINCT FROM` also flags a
missing total, which `<>` would skip.)

```sql
SELECT filename, totals.line_net, list_sum([l.net_amount FOR l IN lines IF l.parent_line_id IS NULL]) AS sum_lines
FROM read_invoice('test/data/committed/corpus/CII/*.xml')
WHERE totals.line_net IS DISTINCT FROM list_sum([l.net_amount FOR l IN lines IF l.parent_line_id IS NULL]);
```

Anything outside the model is in `raw`, the source tree. Elements keep their canonical prefix
(`rsm:`, `ram:`, `ubl:`, `cac:`, `cbc:`). An element that repeats becomes a list. Cast a value out
with `::VARCHAR`:

```sql
SELECT raw."rsm:CrossIndustryInvoice"."rsm:ExchangedDocumentContext"."ram:GuidelineSpecifiedDocumentContextParameter"."ram:ID"::VARCHAR AS guideline
FROM read_document('test/data/committed/akretion/xml/factur-x-extended.xml');
```

The scalars work on BLOBs from anywhere, for example `read_blob`, a table column or an HTTP response:

```sql
SELECT a.name, a.mime, a.relationship, a.size
FROM (SELECT unnest(pdf_attachments(content)) AS a
      FROM read_blob('test/data/committed/akretion/pdf/invoice_EN16931.pdf'));
```

A whole inbox, the way a scheduled job reads it: every file is a row, a broken file does not stop
the others, and an empty folder gives no rows instead of an error:

```sql
SELECT status, count(*) AS files
FROM read_invoice('test/data/committed/**', ignore_errors := true, allow_empty := true)
GROUP BY ALL ORDER BY ALL;
```

Errors are structs with a stable rule, so they group and filter cleanly:

```sql
SELECT filename, error.rule, error.message
FROM read_invoice('test/data/committed/**', ignore_errors := true)
WHERE status = 'error';
```

Writing goes the other way. One row per invoice, with columns named as in `erpl_edi_model()`; the totals and
the VAT breakdown are computed. `check_invoice` lists what is missing before anything is written:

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

COPY (SELECT * FROM billing) TO 'out/xrechnung' (FORMAT xrechnung);

SELECT number, totals.tax, totals.payable FROM read_invoice('out/xrechnung/*.xml');
```

## 🏭 Into SAP: invoices as INVOIC02 IDocs (preview)

`invoice_to_invoic02` turns `read_invoice` rows into INVOIC02 IDoc records for SAP's inbound invoice
processing. It composes the separate [`erpl_idoc`](https://github.com/DataZooDE/erpl-idoc) extension:
erpl_edi maps, erpl_idoc encodes, numbers, validates and writes the file. Qualifiers and code
conversions (partner roles, reference and date qualifiers, document types, units, tax codes) and your
partners (seller id → vendor number, buyer → company-code partner, a quoted order reference → your PO
number, how a vendor writes PO line references)
come from a **mapping table**, not from the macro: your table holds only your rows and lies over
`invoic02_default_mapping()`. A value without a row rejects the invoice with the reason; nothing is guessed or
sent raw. No rejection means an invoice can be encoded, not that it is approved: run the
[pre-booking checks](docs/guides/01-reading-an-inbox.md) first. Content SAP's
invoice inbound does not read (charges on the whole invoice, another payee, prepaid, rounding or negative
amounts) is a rejection too, until you accept it with a `not_carried` row.

What will be written, field by field, before anything is encoded (needs no erpl_idoc):

```sql
CREATE TABLE inv AS FROM read_invoice('test/data/committed/akretion/pdf/invoice_EN16931.pdf');
CREATE TABLE my_map (kind VARCHAR, source VARCHAR, target VARCHAR);
INSERT INTO my_map (kind, source, target) VALUES
  ('vendor', '0088:587451236587', '0000100042'),           -- supplier, by GLN
  ('buyer_partner', '*', '1000'),                          -- our company code
  ('po_number', '0000100042|*', '*'),                      -- this supplier quotes our PO numbers
  ('tax_code', 'E/0', 'V0'), ('tax_code', 'K/0', 'VE'),    -- exempt, intra-community
  ('not_carried', 'allowance_charge', 'accept'),           -- the clerk books the charges ...
  ('not_carried', 'payee', 'accept');                      -- ... and sets the payee
SELECT segnam, qualifier, seg_index, field_name, value, rejection
FROM invoice_to_invoic02_fields('inv', mapping := 'my_map') WHERE segnam IN ('E1EDKA1', 'E1EDS01') ORDER BY ALL;
```

The IDoc file itself, with erpl_idoc loaded. The INVOIC02 dictionary and segment tree committed under
`test/data/committed/idoc` are docs-derived (release 750) and not yet confirmed against a live
S/4HANA system; for production read your own system's with `sap_idoc_dictionary` / `sap_idoc_structure`:

```sql
INSTALL erpl_idoc FROM community; LOAD erpl_idoc;
SELECT * FROM invoice_to_invoic02_rejections('inv', 'test/data/committed/idoc/invoic02.dict.csv',
                                             mapping := 'my_map');                               -- no rows: all encode
CREATE TABLE recs AS FROM invoice_to_invoic02('inv', 'test/data/committed/idoc/invoic02.dict.csv',
    'test/data/committed/idoc/invoic02.structure.csv', mapping := 'my_map',
    control := {mandt: '001', sndpor: 'EINVOICE', sndprt: 'LS', sndprn: 'EINVOICE',
                rcvpor: 'SAPS4H', rcvprt: 'LS', rcvprn: 'S4HCLNT100'});
SELECT * FROM sap_idoc_validate('recs', 'test/data/committed/idoc/invoic02.structure.csv',
                                'test/data/committed/idoc/invoic02.dict.csv');                  -- no rows: sound
COPY (SELECT raw_record FROM recs ORDER BY document_key, record_index)
  TO 'invoices.idoc' (FORMAT sap_idoc, framing 'lf', dict 'test/data/committed/idoc/invoic02.dict.csv');
```

[Guide 04](docs/guides/04-invoices-to-sap-idocs.md) covers the mapping table, rejections and the
control record; [ADR 0003](docs/adr/0003-invoic02-mapping-macros.md) says which qualifiers are
documented and which are still assumptions.

## 📚 Documentation

| Guide | What it covers |
|---|---|
| [01 Reading an AP inbox](docs/guides/01-reading-an-inbox.md) | `read_invoice` / `read_document`, `status`, formats, profiles, PDFs, globs, the daily job, ready-to-book, export, `raw` |
| [02 Structural validation](docs/guides/02-validation.md) | `validate_document` / `document_valid`, schema per profile, XPath findings, rules |
| [03 Errors and warnings](docs/guides/03-errors.md) | every rule: what it means, where it shows up, what to do |
| [04 Invoices into SAP as INVOIC02 IDocs](docs/guides/04-invoices-to-sap-idocs.md) | `invoice_to_invoic02`, the mapping table, rejections, validating and writing with erpl_idoc |
| [05 Writing e-invoices](docs/guides/05-writing-invoices.md) | billing tables to XRechnung, Peppol, UBL and CII: the row shape, `check_invoice`, `COPY … (FORMAT xrechnung)`, `to_xrechnung`, what is computed and checked |
| [06 EDIFACT and X12](docs/guides/06-edi.md) | INVOIC and 810 in `read_invoice`, how values are found, `edi_segments()`, partner quirks, envelope checks; writing INVOIC and 810 with `COPY` |
| [07 ZUGFeRD PDFs](docs/guides/07-zugferd-pdf.md) | billing tables to ZUGFeRD / Factur-X PDF/A-3: profiles, language, logo, fonts, `to_zugferd_pdf`, own Typst templates and their limits |
| [08 Orders and despatch advices](docs/guides/08-orders-and-despatch.md) | `read_order`, `read_order_change`, `read_order_response`, `read_despatch_advice`, `read_delivery_schedule` (preview): roles, confirmations, packages and SSCCs per line, units, the 830 week recipe, the parked messages |
| [09 KSeF](docs/guides/09-ksef.md) | Polish KSeF FA(3) invoices: the columns, corrections, advance and final invoices, the `ksef` column; writing FA(3) files; the KSeF login (XAdES) |
| [Contracts (developers)](docs/dev/CONTRACTS.md) | layers, limits, the raw view, errors, network policy |
| [Fixture sources](docs/dev/FIXTURE-SOURCES.md) | where every test file comes from, and its licence |

Runnable examples live in [`examples/`](examples). `make examples` runs each one and checks its
results.

## 🤖 Claude Code plugin

`plugins/erpl-edi` is a Claude Code plugin. Its skills are organised by task, not by function.
- `erpl-edi-read-inbox` reads a folder of e-invoices, explains formats and profiles, finds what is
  wrong with a file, and reaches fields outside the model.
- `erpl-edi-validate` checks e-invoices against their XSD and explains each finding.
- `erpl-edi-invoice-to-idoc` turns invoices into SAP INVOIC02 IDocs with erpl_idoc, with a mapping
  table for qualifiers and codes.
- `erpl-edi-write-invoices` turns billing tables into XRechnung, Peppol, UBL or CII files, checks
  them first and explains each problem.
- `erpl-edi-ksef` reads and writes Polish KSeF FA(3) invoices (the `ksef` column, `drop`, the annotations) and
  signs the KSeF login request.

```text
/plugin marketplace add DataZooDE/erpl-edi
/plugin install erpl-edi@erpl-edi
```

## 📖 Function reference

| Function | Returns |
|---|---|
| `read_document(files, format := 'auto', ignore_errors := false, allow_empty := false, maximum_object_size := 16777216, include_raw := true)` | one row per business document. Columns: `filename`, `document_index`, `status`, `format`, `syntax`, `container`, `version`, `profile`, `class`, `specification_id`, `document` (VARIANT), `raw` (VARIANT; no such column with `include_raw := false`), `warnings`, `error`. `document` and `raw` are only built when the query selects them, and they are the expensive columns (about three times the parse time): select them only where you need them. `status` and `warnings` include the same value checks as `read_invoice`. |
| `read_invoice(files, …)` | the same arguments; `include_raw` defaults to false, so `SELECT *` stays narrow. One row per document: `filename`, `document_index`, `status`, `format`, `syntax`, `container`, `version`, `profile`, every field of `edi_invoice`, then `raw` (only with `include_raw := true`), `warnings` and `error`. A file that is not an invoice (a PDF without embedded XML, an order) is still a row, with NULL invoice columns and the warning `read.not_an_invoice`. |
| `read_despatch_advice(files, …)` | despatch advices (ASN, advance ship notice: EDIFACT DESADV, X12 856, Peppol / UBL DespatchAdvice), a preview: the same arguments and fixed columns as `read_invoice`, then every field of the class (`number`, `supplier`, `customer`, `shipment`, `packages`, `lines`, …). A document of another class is a row with `status` `not_a_despatch_advice` and NULL class columns. [Guide 08](docs/guides/08-orders-and-despatch.md). |
| `read_order(files, …)` | purchase orders (EDIFACT ORDERS, X12 850, Peppol / UBL Order), a preview: the fixed columns of `read_invoice`, then `number`, `issue_date`, `buyer`, `seller`, `delivery_party`, `totals`, `lines`, …; another class is `not_an_order`. [Guide 08](docs/guides/08-orders-and-despatch.md). |
| `read_order_change(files, …)` | order changes (Peppol / UBL OrderChange), a preview: the order columns plus `sequence_number`, `order_reference` and `lines[].status_code` / `line_status`; another class is `not_an_order_change`. |
| `read_order_response(files, …)` | order confirmations (X12 855, Peppol / UBL OrderResponse), a preview: `response_code`, `response` (accepted, rejected, conditionally_accepted), `order_reference`, `lines` with `line_status` and the X12 ACK codes in `status_detail`; another class is `not_an_order_response`. |
| `read_delivery_schedule(files, …)` | forecasts and schedules (X12 830), a preview: `horizon_start`, `horizon_end`, `buyer`, `items` with their `schedule` lines (period, period type, commitment, quantity and unit as written); another class is `not_a_delivery_schedule`. |
| `document_detect(content)` | what a BLOB or XML text is: STRUCT(format, syntax, container, version, profile, class, specification_id, error). Unknown or hostile input never fails it; it gives `format = 'unknown'` and the reason in `error` (`[detect.unknown]` and others). |
| `document_parse(content)` | the canonical document of a BLOB or XML text as VARIANT. Fails with the rule: `[detect.unknown]` for input that is not a supported document, `[map.not_yet]` for a document without a model yet; wrap it in `try()` to get NULL instead. It returns the document only: no `status`, no warnings and no column checks (an invalid date stays text). For those, use `read_document` / `read_invoice` on files. The `document_*` and `pdf_*` functions take at most 64 MiB. |
| `edi_segments(files, allow_empty := false, maximum_object_size := 16777216)` | the segments of EDIFACT and X12 files, one row each in file order: `filename`, `document_index` (NULL for envelope segments such as UNB or ISA), `segment_index`, `byte_offset`, `tag`, `elements` (LIST of element → repetition → component, empty positions `''`). A file that is not EDI fails with `edi.syntax.not_edi`. |
| `pdf_attachments(content)` | the embedded files of a PDF BLOB: LIST(STRUCT(name, mime, relationship, description, size, content)). An attachment that cannot be decoded has NULL size and content; input that is not a PDF gives NULL. |
| `validate_document(files, schema := NULL, allow_empty := false, maximum_object_size := 16777216, max_violations := 1000)` | one row per structural (XSD) violation, none for a valid document: `filename`, `document_index` (NULL for a file-level row), `schema`, `kind` (`xsd`; `edi-syntax` for EDIFACT/X12 envelope checks; `scope` for a document no schema covers; `io` for a file that cannot be opened, `syntax`/`limit`/`pdf` for one that does not parse), `severity`, `location` (XPath), `rule`, `message`, `scope` (`structural`). The schema follows the detected profile; `schema :=` names one (`cii-minimum`, `cii-basic-wl`, `cii-basic`, `cii-en16931`, `cii-extended`, `ubl-invoice`, `ubl-creditnote`). |
| `document_valid(content [, schema])` | for a BLOB or XML text: true if it passes structural validation under its profile's schema (or the one named), false for any violation or unreadable input, NULL when no schema covers it |
| `invoice_to_invoic02_fields(invoices, mapping := NULL)` | what will go into INVOIC02, before encoding: one row per segment field (`document_key`, `filename`, `document_index`, `number`, `segnam`, `qualifier`, `seg_index`, `parent_index`, `field_name`, `value`, and for a problem `code`, `kind`, `source`, `rejection`). `kind` and `source` name the mapping row to add. `invoices` is a table or view of `read_invoice` rows, a path, a glob or a list of e-invoice files, or a query in parentheses (runs as SQL: not for untrusted input). Needs no erpl_idoc. |
| `invoice_to_invoic02_omitted(invoices, mapping := NULL)` | what the invoices say and their IDocs do not: one row per piece of content (`document_key`, `filename`, `document_index`, `number`, `line`, `kind`, `content`), such as bank accounts, notes, preceding invoices and every `not_carried` kind the mapping accepts. Needs no erpl_idoc. |
| `invoice_to_invoic02_rejections(invoices, dict, mapping := NULL)` | one row per invoice problem (`document_key`, `filename`, `document_index`, `number`, `code`, `segnam`, `qualifier`, `seg_index`, `parent_index`, `field_name`, `kind`, `source`, `rejection`): a missing mapping, an incomplete invoice, content the IDoc would lose, a value the field cannot hold, a file that is not an invoice ([codes](docs/guides/03-errors.md#rejections-an-invoice-that-cannot-become-an-idoc)). No rows means every invoice encodes, not that it is approved. Needs erpl_idoc. |
| `invoice_to_invoic02(invoices, dict, structure, mapping := NULL, control := NULL, skip_rejected := false)` | INVOIC02 records (`document_key`, `filename`, `document_index`, `number`, `record_index`, `record_type`, `raw_record`) for `sap_idoc_validate` and `COPY … (FORMAT sap_idoc)`. `control` sets `EDI_DC40` fields by name, in any case (`direct` defaults to `'2'`, `mestyp` to `INVOIC`; `idoctyp` and `arckey` = invoice number are set by the macro). Fails when an invoice is rejected, unless `skip_rejected := true`. Needs erpl_idoc. |
| `invoic02_default_mapping()` | the shipped mapping (`kind`, `source`, `target`, `note`). `mapping := 'my_map'` (a table, a view, a `.csv` or a query in parentheses) lies over it: keep only your own rows there (`vendor`, `buyer_partner`, `po_number`, `unit`, `tax_code`, …). |
| `check_invoice(invoice, format, syntax := NULL, allow_lossy := false, profile := NULL)` | every problem of one invoice before it is written: LIST(STRUCT(kind, severity, rule, location, message)), `kind` always `write`, `[]` when it can be written. `invoice` is a row (`SELECT check_invoice(b, 'xrechnung') FROM billing b`) or a STRUCT shaped like `erpl_edi_model()`; `format` (a constant) is `xrechnung`, `peppol`, `ubl`, `cii`, `zugferd` (with `profile :=`), `edifact` or `x12` (the content only; the envelope comes from the COPY options), or `ksef` (with its options); `syntax` `ubl` or `cii` for XRechnung. Rules: `write.missing`, `write.total`, `write.value`, `write.code`, `write.not_carried` ([guide 05](docs/guides/05-writing-invoices.md#rules)). A NULL invoice gives one `write.missing`. |
| `to_xrechnung(invoice, syntax := NULL, allow_lossy := false)`, `to_peppol(…)`, `to_ubl(…)`, `to_cii(…)` | the XML of one invoice as VARCHAR, computed totals and VAT breakdown filled in, validated against the XSD. A problem fails the query with the `check_invoice` messages; a NULL invoice gives NULL. |
| `to_zugferd_pdf(invoice, profile := 'en16931', language := 'de', logo := NULL, accent := NULL, footer := NULL, template := NULL, allow_lossy := false)` | one ZUGFeRD / Factur-X PDF/A-3b as BLOB: the page, with the CII XML of the profile (`en16931`, `xrechnung`, `extended`) attached. `logo` is a PNG, JPEG or SVG BLOB, `template` a path to a Typst file. Problems fail the query ([guide 07](docs/guides/07-zugferd-pdf.md#rules)). |
| `COPY (query) TO 'dir' (FORMAT zugferd, profile, language, logo, logo_column, accent, footer, template, allow_lossy, file_column, OVERWRITE)` | one PDF per invoice, as the XML formats below; or one file ending in `.pdf`. |
| `COPY (query) TO 'dir' (FORMAT edifact \| x12, sender, sender_scheme, receiver, receiver_scheme, group_sender, group_receiver, version, control_column, test_indicator, acknowledgement, prepared_at, allow_lossy, file_column, OVERWRITE)` | one interchange per invoice (`.edi`, `.x12`), as the XML formats below. `sender` and `receiver` are required; X12 also needs both schemes and `control_column`; EDIFACT takes the invoice number as the interchange reference unless `control_column` is given. A control number used twice fails the second invoice (`write.envelope`). `group_sender`/`group_receiver` are X12's GS02/GS03; `prepared_at` is local time (the session `TimeZone`). [Guide 06](docs/guides/06-edi.md#write-edifact-and-x12). |
| `COPY (query) TO 'dir' (FORMAT xrechnung \| peppol \| ubl \| cii, syntax, allow_lossy, file_column, OVERWRITE)` | one file per invoice, named after its number (or `file_column`), into a directory (created if missing), or one invoice into a file ending in `.xml`. All invoices are checked and staged before the first file appears; existing files, local or remote, need `OVERWRITE`, which replaces files of the same name and deletes nothing else. |
| `COPY (query) TO 'dir' (FORMAT ksef, drop, cash_accounting, self_billing, split_payment, triangular, prepared_at, system_info, allow_lossy, file_column, OVERWRITE)`, `to_ksef(invoice, drop := […], …)` | one KSeF FA(3) file per invoice, or its XML; `check_invoice(b, 'ksef', drop := […], …)` takes the same options. `drop` names the fields FA(3) has no place for that may be left out. [Guide 08](docs/guides/09-ksef.md#5-writing-fa3). |
| `ksef_auth_request(challenge, context_type, context_value, subject_type := 'certificateSubject')` | the KSeF `AuthTokenRequest` (namespace `…/auth/token/2.0`) as VARCHAR; `context_type` `nip`, `internal_id` or `nip_vat_ue`. A value KSeF would refuse fails with `[xades.bad_option]`. |
| `xades_sign(xml, secret := NULL, signing_time := NULL, rsa_padding := NULL)` | the document with one enveloped XAdES signature, made with the key of a `CREATE SECRET (TYPE ksef, pkcs12_path, password)` or `(TYPE ksef, private_key, certificate)`; signs KSeF login requests only. [Guide 08](docs/guides/09-ksef.md#6-the-ksef-login-xades). |
| `xades_verify(xml, certificate := NULL)` | STRUCT(intact, reason, detail, shape, algorithm, digest, signing_time, signer, signed_xml) for a VARCHAR or BLOB; never fails for a document ([reasons](docs/guides/03-errors.md#xades)). Intact is not trusted: no chain or revocation check. |
| `erpl_edi_model()` | the data dictionary of the class models, one row per field and group: `class`, `path` (`[]` marks a list), `type`, `business_terms` (EN 16931 BT and BG numbers; empty for a field EN 16931 does not have, or a group without a number of its own), `cardinality`, `description`, `ksef` (what KSeF FA(3) does with a field: `written`, `conditional`, `derived`, `routing`, `not_carried`; NULL for a group and for every class but `invoice`) and `ksef_drop` (the `drop` entry that may leave it out, or NULL) |
| `erpl_edi_version()` | the extension version: the release tag (`v2026.12.15`), or the commit for a development build |

**Arguments**
- `files` is a path, a glob or a list of paths. `{a,b}` alternatives expand; `**` reaches subfolders.
  Globs are case-sensitive on Linux and S3 (`*.pdf` misses `RECHNUNG.PDF`): prefer `inbox/**` and let
  detection decide.
- `ignore_errors := true` turns a file that cannot be read into a row with `status = 'error'`.
  `allow_empty := true` turns "no files match" into zero rows. Usage mistakes (an unknown option, a
  folder instead of a glob) always fail the query.
- `format` insists on a format and fails otherwise (`detect.format_mismatch`); it never overrides
  detection and is not a filter. To filter, use `WHERE format = '…'`. A PDF with an XRechnung-profile
  CII invoice reports `format = 'zugferd'` and `profile = 'XRECHNUNG'`.
- **`status`**: `ok`, `warning` (see `warnings`), `unmapped` (recognised, not mapped yet; read it
  from `raw`), `not_an_invoice` (read_invoice) or `not_a_<class>` in the other class readers (`not_an_order`, `not_an_order_change`, `not_an_order_response`, `not_a_despatch_advice`, `not_a_delivery_schedule`), `unrecognised` (no business document in the file), `error`.
- **`error` and `warnings`** are STRUCT(kind, severity, rule, location, message) and a list of them.
- **Types.** `edi_invoice`, `edi_party` and `edi_allowance_charge` are registered types.
  `DESCRIBE SELECT * FROM read_invoice(...)` shows the full shape.
- **Settings.** `erpl_edi_max_decompressed_size` (bytes one document may decompress to; `0`, the default, means a few
  times the file size plus `maximum_object_size`, at most 256 MiB);
  `erpl_edi_helper_dir` (where the helper for own ZUGFeRD templates is written; empty: the per-user cache directory,
  [guide 07](docs/guides/07-zugferd-pdf.md#5-your-own-template));
  `erpl_telemetry_enabled` (see [Telemetry](#-telemetry)).

`SELECT * FROM duckdb_functions() WHERE 'edi' = ANY(categories)` lists every function with its
description and example.

## 🎯 Scope and limits

- **Validation is structural only.** `validate_document` checks the XSD (element order, cardinality,
  data types, lengths, attributes). EN 16931, XRechnung and Peppol business rules (Schematron) are not
  executed: a schema-valid file with wrong VAT arithmetic passes (the quick start shows that check in
  SQL). For legal validation use the KoSIT validator or Mustang.
  CII dates are plain text in the Factur-X XSDs, so a bad CII date is structurally valid; `read_invoice`
  reports it (NULL date, warning `map.value` at `issue_date`).
- **One embedded invoice per PDF.** The reader looks for `factur-x.xml`, `zugferd-invoice.xml`,
  `xrechnung.xml` or `order-x.xml`, and otherwise for an XML attached as `Alternative` or `Data`. A PDF
  with more than one gives the warning `pdf.multiple_candidates`; `pdf_attachments` lists them all.
- **EDI writes invoices only, and checks only the envelope.** INVOIC and 810 map into the invoice model; ORDERS, 850,
  855, DESADV, 856 and 830 into the preview classes of [guide 08](docs/guides/08-orders-and-despatch.md); other
  messages are rows of `read_document` (`unmapped`; `not_an_invoice` in `read_invoice`) with their segments in `raw`
  and `edi_segments()`. `validate_document` checks counts, references and cut-off messages, not yet the segment order
  of each message. The writer writes plain UN/EDIFACT (not EANCOM) and today's code lists, which older D96A
  translators may not know ([guide 06](docs/guides/06-edi.md#code-lists)).
- **Encrypted PDFs are refused** (`pdf.encrypted`; an error row with `ignore_errors := true`).
- **Formats without a mapping yet** (ZUGFeRD 1.0, Order-X) are detected and read into `raw`. The row
  carries the `map.not_yet` warning.
- **Limits.** `maximum_object_size` caps the file size, 16 MiB by default (`limit.input_bytes`). The
  decompressed content is capped at a few times the file size, at most 256 MiB (`SET erpl_edi_max_decompressed_size`). The other
  limits are fixed: 5 M nodes, depth 256, 256 namespace
  declarations in scope and 64 PDF attachments. A file that hits one is almost certainly not a
  legitimate invoice. Cancelling a query (Ctrl-C) stops it; it never becomes an error row.
- **Every error names its rule**, e.g. `[xml.doctype]` in a message or `error.rule` in a row. Guide
  [03](docs/guides/03-errors.md) lists them all, with what to do.

## 🛠️ Build

```text
git clone --recurse-submodules https://github.com/DataZooDE/erpl-edi && cd erpl-edi
export VCPKG_TOOLCHAIN_PATH=~/vcpkg/scripts/buildsystems/vcpkg.cmake
GEN=ninja make release
make core_tests       # the DuckDB-free core (Catch2), seconds
make fixtures         # fetch the test files that are not committed (pinned, SHA-256 checked)
make sql_tests        # sqllogictests
make check_docs       # every SQL block in README, guides and plugin runs
make examples
make gate             # all of the above: the local phase gate
```

## 🤝 Contributing

Read [CLAUDE.md](CLAUDE.md) for the working rules:
- red/green TDD;
- realistic SQL tests over real sample files;
- a change to the public SQL surface also updates the README, the guide, the example and the skill
  that cover it, in the same commit.

## 📊 Telemetry

`erpl_edi` sends pseudonymous telemetry once, when it loads: the extension version, the platform,
the DuckDB version and a hashed machine id. It never carries SQL, paths, file contents or error
texts. Turn it off with `DO_NOT_TRACK=1` or `DATAZOO_DISABLE_TELEMETRY=1` in the environment before
DuckDB starts. Details, including why `SET erpl_telemetry_enabled = false` is not enough:
[TELEMETRY.md](TELEMETRY.md).

## 📄 License

[Business Source License 1.1](LICENSE). Production use is allowed, except offering erpl_edi to third
parties as a hosted or embedded service. Each version converts to MPL 2.0 after the change date.
Test fixtures keep their own licences (see `test/data/committed/*/LICENSE*`).
