<a name="top"></a>

[![License: BSL 1.1](https://img.shields.io/badge/License-BSL%201.1-blue.svg)](LICENSE)
[![DuckDB](https://img.shields.io/badge/DuckDB-2.0.1-green.svg)](https://duckdb.org)
[![CI](https://github.com/DataZooDE/erpl-edi/actions/workflows/ci.yml/badge.svg)](https://github.com/DataZooDE/erpl-edi/actions/workflows/ci.yml)

# ERPL EDI — e-invoices and EDI in DuckDB, in plain SQL

`erpl_edi` is a DuckDB extension that reads business documents into tables. It reads:
- **e-invoices**: ZUGFeRD / Factur-X PDFs and XML, XRechnung (CII and UBL) and Peppol BIS Billing 3;
- **EDI** (on the roadmap): EDIFACT, X12, VDA.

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

- **One function for the whole AP inbox.** `read_invoice('inbox/**/*.{pdf,xml}')` reads ZUGFeRD/Factur-X
  PDFs, CII and UBL XML in one query and returns one row per invoice.
- **The format comes from the content, never from the file name.** Each row states:
  - the format: `zugferd`, `xrechnung`, `peppol`, `cii`, `ubl` or `order-x`;
  - the syntax and the container;
  - the version and the profile: `MINIMUM` … `EXTENDED`, `XRECHNUNG`, `BIS Billing 3.0`.
- **Typed EN 16931 model** (`edi_invoice`): `DATE` for dates, `DECIMAL` for amounts, and nested
  `STRUCT`s and lists for parties, the VAT breakdown, lines and attachments.
- **Nothing is lost.** `read_document` returns the canonical document *and* the complete source tree as
  `VARIANT`. Profile extensions and national fields the model does not cover can be queried from the tree.
- **Any file system DuckDB has**: local, `s3://`, `https://` and others. Globs with `{a,b}` alternatives
  and lists of paths are accepted.
- **Hostile input is bounded.** The readers:
  - refuse DTDs, so there are no entity bombs and no XXE;
  - cap input size, decompressed bytes, node count, depth and attachments;
  - check for cancellation while they parse.
  
  With `ignore_errors := true`, a broken file becomes an error row instead of a failed query.

### Status

| Area | State |
|---|---|
| Read ZUGFeRD/Factur-X (PDF, XML), XRechnung CII/UBL, Peppol BIS invoices and credit notes | ✅ |
| Detect Order-X, ZUGFeRD 1.0 | ✅ (detected, `raw` only) |
| Structural validation (`validate_document`) | planned (P1b) |
| Write XRechnung / Peppol / ZUGFeRD PDF/A-3, KSeF, XAdES | planned (P2) |
| EDIFACT / X12 / VDA, other document classes | planned (P3/P4) |
| LLM extraction from plain PDFs | planned (P5) |
| E-invoices → SAP INVOIC02 IDocs, composing [`erpl_idoc`](https://github.com/DataZooDE/erpl-idoc) | preview (P6 slice) |

---

## 🚀 Install

```text
INSTALL erpl_edi FROM 'https://get.erpl.io';
LOAD erpl_edi;
```

Builds are signed. You never need `allow_unsigned_extensions`.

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

A sanity check that needs no validator: do the line totals add up?

```sql
SELECT filename, totals.line_net, list_sum([l.net_amount FOR l IN lines IF l.parent_line_id IS NULL]) AS sum_lines
FROM read_invoice('test/data/committed/corpus/CII/*.xml')
WHERE totals.line_net <> list_sum([l.net_amount FOR l IN lines IF l.parent_line_id IS NULL]);
```

Anything outside the model is in `raw`, the source tree. Elements keep their canonical prefix
(`rsm:`, `ram:`, `ubl:`, `cac:`, `cbc:`). An element that repeats becomes a list:

```sql
SELECT raw."rsm:CrossIndustryInvoice"."rsm:ExchangedDocumentContext"."ram:GuidelineSpecifiedDocumentContextParameter"."ram:ID" AS guideline
FROM read_document('test/data/committed/akretion/xml/factur-x-extended.xml');
```

The scalars work on BLOBs from anywhere, for example `read_blob`, a table column or an HTTP response:

```sql
SELECT a.name, a.mime, a.relationship, a.size
FROM (SELECT unnest(pdf_attachments(content)) AS a
      FROM read_blob('test/data/committed/akretion/pdf/invoice_EN16931.pdf'));
```

Errors are rows when you ask for them:

```sql
SELECT filename, error
FROM read_document(['test/data/committed/kosit/LICENSE', 'test/data/committed/akretion/xml/factur-x-basic.xml'],
                   ignore_errors := true)
WHERE error IS NOT NULL;
```

## 🏭 Into SAP: invoices as INVOIC02 IDocs (preview)

`invoice_to_invoic02` turns `read_invoice` rows into INVOIC02 IDoc records for SAP's inbound invoice
processing. It composes the separate [`erpl_idoc`](https://github.com/DataZooDE/erpl-idoc) extension:
erpl_edi maps, erpl_idoc encodes, numbers, validates and writes the file. Qualifiers and code
conversions (partner roles, reference and date qualifiers, document types, units, tax codes) and your
partners (seller id → vendor number, buyer → company-code partner, a quoted order reference → your PO
number, how a vendor writes PO line references)
come from a **mapping table**, not from the macro: start from `invoic02_default_mapping()` and add rows.
A value without a row rejects the invoice with the reason; nothing is guessed or sent raw.

What will be written, field by field, before anything is encoded (needs no erpl_idoc):

```sql
CREATE TABLE inv AS FROM read_invoice('test/data/committed/akretion/pdf/invoice_EN16931.pdf');
CREATE TABLE my_map AS FROM invoic02_default_mapping();
INSERT INTO my_map VALUES ('vendor', '0088:587451236587', '0000100042', 'supplier by GLN'),
                          ('buyer_partner', '*', '1000', 'our company code'),
                          ('po_number', '0000100042|*', '*', 'this supplier quotes our PO numbers');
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

[Guide 02](docs/guides/02-invoices-to-sap-idocs.md) covers the mapping table, rejections and the
control record; [ADR 0003](docs/adr/0003-invoic02-mapping-macros.md) says which qualifiers are
documented and which are still assumptions.

## 📚 Documentation

| Guide | What it covers |
|---|---|
| [01 Reading an AP inbox](docs/guides/01-reading-an-inbox.md) | `read_invoice` / `read_document`, formats, profiles, PDFs, globs, errors, `raw` |
| [02 Invoices into SAP as INVOIC02 IDocs](docs/guides/02-invoices-to-sap-idocs.md) | `invoice_to_invoic02`, the mapping table, rejections, validating and writing with erpl_idoc |
| [Contracts (developers)](docs/dev/CONTRACTS.md) | layers, limits, the raw view, errors, network policy |
| [Fixture sources](docs/dev/FIXTURE-SOURCES.md) | where every test file comes from, and its licence |

Runnable examples live in [`examples/`](examples). `make examples` runs each one and checks its
results.

## 🤖 Claude Code plugin

`plugins/erpl-edi` is a Claude Code plugin. Its skills are organised by task, not by function.
- `erpl-edi-read-inbox` reads a folder of e-invoices, explains formats and profiles, finds what is
  wrong with a file, and reaches fields outside the model.
- `erpl-edi-invoice-to-idoc` turns invoices into SAP INVOIC02 IDocs with erpl_idoc, with a mapping
  table for qualifiers and codes.

```text
/plugin marketplace add DataZooDE/erpl-edi
/plugin install erpl-edi@erpl-edi
```

## 📖 Function reference

| Function | Returns |
|---|---|
| `read_document(files, format := 'auto', ignore_errors := false, maximum_object_size := 16777216, include_raw := true)` | one row per business document. Columns: `filename`, `document_index`, `format`, `syntax`, `container`, `version`, `profile`, `class`, `specification_id`, `document` (VARIANT), `raw` (VARIANT), `warnings`, `error`. |
| `read_invoice(files, …)` | the same arguments (`include_raw` defaults to false). One row per document: the detection columns plus every field of `edi_invoice`, then `raw`, `warnings` and `error`. A file that is not an invoice (a PDF without embedded XML, an order) is still a row, with NULL invoice columns and the warning `read.not_an_invoice`: nothing in an inbox disappears. |
| `document_detect(content)` | what a BLOB or XML text is: STRUCT(format, syntax, container, version, profile, class, specification_id, error). Unknown or hostile input never fails it; it gives `format = 'unknown'` and the reason in `error` (`[detect.unknown]` and others). |
| `document_parse(content)` | the canonical document of a BLOB or XML text as VARIANT. Fails with the rule: `[detect.unknown]` for input that is not a supported document, `[document.unmapped]` for a document without a model yet. |
| `pdf_attachments(content)` | the embedded files of a PDF BLOB: LIST(STRUCT(name, mime, relationship, description, size, content)). An attachment that cannot be decoded has NULL size and content; input that is not a PDF gives NULL. |
| `invoice_to_invoic02_fields(invoices, mapping := NULL)` | what will go into INVOIC02, before encoding: one row per segment field (`document_key`, `filename`, `document_index`, `number`, `segnam`, `qualifier`, `seg_index`, `parent_index`, `field_name`, `value`, `rejection`). `invoices` is a table or view of `read_invoice` rows, or e-invoice paths. Needs no erpl_idoc. |
| `invoice_to_invoic02_rejections(invoices, dict, mapping := NULL)` | one row per invoice problem (`document_key`, `filename`, `number`, `segnam`, `field_name`, `rejection`): a missing mapping, a value the field cannot hold, a file that is not an invoice. Needs erpl_idoc. |
| `invoice_to_invoic02(invoices, dict, structure, mapping := NULL, control := NULL, skip_rejected := false)` | INVOIC02 records (`document_key`, `record_index`, `record_type`, `raw_record`) for `sap_idoc_validate` and `COPY … (FORMAT sap_idoc)`. `control` sets `EDI_DC40` fields by name (`direct` defaults to `'2'`, `mestyp` to `INVOIC`; `idoctyp` and `arckey` = invoice number are set by the macro). Fails when an invoice is rejected, unless `skip_rejected := true`. Needs erpl_idoc. |
| `invoic02_default_mapping()` | the default mapping table (`kind`, `source`, `target`, `note`). Copy it, add your `vendor`, `buyer_partner`, `unit` and `po_item_rule` rows, pass `mapping := 'my_map'` (a table, a view or a `.csv`). |
| `erpl_edi_model()` | one row per field of the class models: class, path (`[]` marks a list), SQL type |
| `erpl_edi_version()` | the extension version |

**Arguments**
- `files` is a path, a glob or a list of paths. `format` insists on a format and fails otherwise; it
  never overrides detection.
- **Types.** `edi_invoice`, `edi_party` and `edi_allowance_charge` are registered types.
  `DESCRIBE SELECT * FROM read_invoice(...)` shows the full shape.
- **Settings.** `erpl_telemetry_enabled` (see [Telemetry](#-telemetry)).

`SELECT * FROM duckdb_functions() WHERE 'edi' = ANY(categories)` lists every function with its
description and example.

## 🎯 Scope and limits

- **No Schematron business rules run.** erpl_edi reads documents; it does not certify them. A
  syntactically valid file with wrong VAT arithmetic reads fine (the quick start shows the check in SQL).
  For legal validation use the KoSIT validator or Mustang.
- **One embedded invoice per PDF.** The reader looks for `factur-x.xml`, `zugferd-invoice.xml`,
  `xrechnung.xml` or `order-x.xml`, and otherwise for an XML attached as `Alternative` or `Data`.
- **Encrypted PDFs are refused**, with an error row.
- **Formats without a mapping yet** (ZUGFeRD 1.0, Order-X) are detected and read into `raw`. The row
  carries the `map.not_yet` warning.
- **Limits.** `maximum_object_size` caps the file size, 16 MiB by default (`limit.input_bytes`). The
  internal parse limits are fixed: 256 MiB decompressed, 5 M nodes, depth 256, 256 namespace
  declarations in scope and 64 PDF attachments. A file that hits one is almost certainly not a
  legitimate invoice. Cancelling a query (Ctrl-C) stops it; it never becomes an error row.
- **Every error names its rule** in brackets, e.g. `[xml.doctype]`. The read-inbox skill lists them all.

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
