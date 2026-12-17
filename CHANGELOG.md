# Changelog

What changed in each release of `erpl_edi`, newest first. Where a change needs something from a user of a stored table
or a scheduled query, the entry says what. The release text on GitHub repeats each section. `SELECT erpl_edi_version()` shows
the version you have.

## Unreleased

- **PDFs without embedded XML are read with an LLM (preview):** `read_invoice` and `read_document` with
  `llm := 'fallback'` and a `CREATE SECRET (TYPE datazoo_ai, SERVICE 'gemini' | 'openai', PROVIDER env)` send a plain
  or scanned PDF to Gemini or OpenAI and read the answer into the invoice columns, with `status = 'extracted'`, a
  confidence per value and per document, and the same value and totals checks as XML. Nothing is sent without both;
  a PDF is only sent after the helper process has inspected it (`llm.inspect` otherwise). Every call is billed by the
  provider and there is no cache: read with `ignore_errors := true` and store the results
  ([guide 10](docs/guides/10-llm-extraction.md), [example 14](examples/14_llm_fallback.sql)). The accuracy is being
  measured; check every extracted row before booking it.
- **New column `extraction`** (STRUCT(method, provider, model, prompt_version, confidence, field_confidence)), only
  in a query with `llm := 'fallback'`. A table stored with `CREATE TABLE … AS SELECT * FROM read_invoice(…)` without
  it lacks the column, and one stored with it has one more: `INSERT INTO … SELECT *` between the two fails; name the
  columns or use `INSERT INTO … BY NAME`. A job that filters `status = 'ok'` never sees an extracted row.
- **New error kind `llm`** with the rules in [guide 03](docs/guides/03-errors.md#llm-extraction); an `llm_*` argument
  without `llm := 'fallback'` is the bind error `llm.config`.

## v2026.12.17

New since v2026.12.15:

- **EDIFACT and X12 invoices are read:** INVOIC (D93A to D20B, EANCOM) and X12 810 in `read_invoice`, one row per
  message; `edi_segments()` shows the raw segments; `validate_document` checks the envelopes
  ([guide 06](docs/guides/06-edi.md)).
- **EDIFACT INVOIC and X12 810 are written:** `COPY … (FORMAT edifact | x12)` with sender, receiver and control numbers
  ([guide 06](docs/guides/06-edi.md#write-edifact-and-x12)).
- **ZUGFeRD / Factur-X PDFs are written:** `COPY … (FORMAT zugferd)` and `to_zugferd_pdf`, PDF/A-3 with the CII XML
  inside, in German, English or French, with your logo or your own template ([guide 07](docs/guides/07-zugferd-pdf.md)).
- **Documentation:** a new README, a [function reference](docs/reference.md), a changelog, examples 01 to 13 that show
  their results and check them (13 needs erpl_idoc), and the Claude Code skill `erpl-edi-orders-despatch`.
- **Orders, order responses, order changes, despatch advices and forecasts are read (preview):** `read_order`,
  `read_order_response`, `read_order_change`, `read_despatch_advice`, `read_delivery_schedule`
  ([guide 08](docs/guides/08-orders-and-despatch.md)). In `read_document`, these EDIFACT, X12 and UBL documents now have
  status `ok` or `warning` and their class columns, instead of `unmapped`. A job that routed `unmapped` rows to manual
  handling now sees them as read; filter on `class` to keep them apart.
- **ZUGFeRD 1.0 is read** into the invoice model (BASIC, COMFORT, EXTENDED). Its rows change from `unmapped` to `ok`
  or `warning`, with the invoice columns filled. `version` is `1.0`, as for Factur-X 1.0; to tell them apart, use
  `specification_id LIKE 'urn:ferd:%'`.
- **New top-level column `ksef`** in `read_invoice` (and the `document` of `read_document`): the KSeF FA(3) data
  without an EN 16931 term. It is NULL for every format except KSeF. A table stored with
  `CREATE TABLE … AS SELECT * FROM read_invoice(…)` before this release lacks the column, so
  `INSERT INTO … SELECT * FROM read_invoice(…)` fails with a binder error. Rebuild the table once as in
  [guide 01](docs/guides/01-reading-an-inbox.md) ("After an update of the extension").
- **New nested fields:** `preceding_invoices[].ksef_number`, `other_parties[].ksef`, `lines[].ksef`. An `INSERT` into
  an old table leaves them out without an error; the check of guide 01 names the columns to rebuild.
- **KSeF FA(3) is read** ([guide 09](docs/guides/09-ksef.md)). FA(2) stays detected, not mapped.
- **KSeF FA(3) is written** (`COPY … (FORMAT ksef)`, `to_ksef`, `check_invoice(b, 'ksef')`;
  [guide 09](docs/guides/09-ksef.md#5-writing-fa3)). `check_invoice` takes the KSeF options as named arguments
  (`drop`, `cash_accounting`, …); on another format they are a binder error. A query that matched the text of the
  unknown-format error ("… edifact and x12") now sees "… x12 and ksef".
- **KSeF login signatures:** the secret type `ksef`, `ksef_auth_request`, `xades_sign` and `xades_verify`
  ([guide 09](docs/guides/09-ksef.md#6-the-ksef-login-xades)). Nothing to act on for existing tables.
- **KSeF reading, two changes in what a file gives:** a line note `DodatkowyOpis` with `NrWiersza` and the key
  `Uwagi` has an empty `subject_code`; a line with an erpl_edi marker (`erpl-edi:v1:BG-20`/`BG-21`) reads back as
  the document allowance or charge it was written from (`map.converted`). On a `381`, `ksef.settlement` charges and
  deductions are negated like every other amount.

## v2026.12.15

The first release.

- Read ZUGFeRD / Factur-X (PDF and XML), XRechnung (CII and UBL) and Peppol BIS Billing 3 invoices and credit notes into
  one typed EN 16931 model with `read_invoice`; every file is a row with a `status`; the source tree is in `raw`
  (`read_document`). Order-X and ZUGFeRD 1.0 are detected.
- Check files against their XSD: `validate_document`, `document_valid`.
- Write XRechnung (UBL, CII), Peppol BIS and EN 16931 UBL and CII from billing tables: `check_invoice`,
  `COPY … (FORMAT xrechnung | peppol | ubl | cii)`, `to_xrechnung`, `to_peppol`, `to_ubl`, `to_cii`.
- Preview: invoices into SAP INVOIC02 IDocs with erpl_idoc (`invoice_to_invoic02` and its companions).
- `erpl_edi_model()`, the data dictionary with EN 16931 business terms.
