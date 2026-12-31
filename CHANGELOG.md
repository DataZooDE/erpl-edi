# Changelog

What changed in each release of `erpl_edi`, newest first. Where a change needs something from a user of a stored table
or a scheduled query, the entry says what. The release text on GitHub repeats each section. `SELECT erpl_edi_version()` shows
the version you have.

## Unreleased

- **The segments of an EDIFACT or X12 message next to the invoice:** `include_segments := true` on `read_document`,
  `read_invoice` and the other class readers adds the column `segments`, one entry per segment with its `section`, `line`
  and the groups it stands `within`. Without the option the columns are as before.
- **Partner rules in plain SQL:** `edi_value`, `edi_values` and `edi_date` read one value or date of a message from
  `segments`, so a `SELECT … * REPLACE` can say what a partner means ([guide 06](docs/guides/06-edi.md#partner-rules),
  example 16). `apply_partner_rules('msg', 'partner_rules')` returns every message once, corrected where a rule matches. It
  stops when two rules match one message or a rule changes the type of a column, and checks the totals again where a rule
  changed amounts.
- **`read_order` and `read_order_response` keep the values of an ORDERS, 850 and 855 where they belong.** An 855 line with
  a `PER`, `CUR`, `FOB` or similar segment before its `ACK` keeps its status, quantity, date and name, and an 850 line its
  name and requested date; before, these were empty and the line's date or total could become the order's. The `ACK` of a
  sub-line (`SLN`) no longer answers the line, and a value of a package or of equipment is no longer the order's. An ORDERS
  line with several schedules is requested from the first to the last date; its quantity is its own `QTY`, else the sum
  over its schedules, never a stage's. A date of the header itself now wins over one of
  a transport or a schedule. A reference in a schedule (`SCC`) or requirement (`RCS`) has the date of its
  `DTM+171`, never another one of the loop. If you store orders or order responses of such files, read them again.
- **`read_despatch_advice` keeps the values of a DESADV and an 856 where they belong.** A DESADV line's quantity is no
  longer that of its dangerous goods or of one package: it is the line's own, else the sum over its packages. A package
  keeps its SSCC when a `HAN` segment precedes it and a container's weight is no longer the shipment's gross weight.
  `instances` lists every lot and serial of a DESADV line and its packages, and every lot of an 856 item (serial numbers
  of an 856 are not read), paired only where the message makes it clear; a date that cannot be told apart is not listed. A serial number
  next to several lots, without a date of its own, has one only when all of those lots have the same; else it has none,
  and a warning says so if one of them has a date. An 856 repeats a limited number of entries over the lines of packs. In an 856 the date of the vessel (`V1`) no longer
  replaces the despatch or delivery date. If you store despatch advices of such files, read them again.
- **`read_invoice` and `read_delivery_schedule` keep the values of an 810 and 830 where they belong.** An 810 line with a
  `FOB`, `NTE`, `INC` or `V1` segment keeps its name, tax and allowances; before, these were lost or became the invoice's.
  An `NTE` of a line is now a note of the line, and the header's `DTM*011` wins over the vessel's. An 830 item no longer
  takes the name of its sub-item and keeps its forecasts after an `NTE`. If you store invoices or schedules of such files,
  read them again.
- **`check_totals(invoice)`** says whether the totals of an invoice row add up, also of one you built in SQL.
- **`read_invoice` puts the values of an EDIFACT INVOIC where they belong.** The order number of a package (`PAC`, `PCI`) is
  no longer read as `purchase_order_reference`. A line keeps what is its own: its order after `MOA` without a `PRI`, and its
  amount, tax, allowances and delivery address when it has a `DGS`, `GIS` or `PGI`; before, these were lost or became the
  invoice's, with a false `map.totals`. A reference after a transport (`TDT`) is the transport's. Everything else reads as
  before. If you store invoices, read the files with `PAC`, `TDT`, `DGS`, `GIS` or `PGI` again.

**Breaking:** `SET enable_external_access = false` now also forbids LLM extraction: a query with `llm := 'fallback'` fails.
Before, the PDF was sent all the same.

- A program that ends right after a broken request no longer crashes in rare cases (OpenSSL cleaned up at process exit
  while a request still used it).
- **Telemetry obeys `enable_external_access = false`**, and a telemetry server that hangs up no longer ends DuckDB.
- **A broken connection to the LLM provider no longer ends DuckDB:** on Linux and macOS the whole process ended without
  a message (SIGPIPE) when the provider dropped the TLS connection, and also when `llm_timeout` passed or on Ctrl-C
  while a request was running. Now these are the error `llm.http`, `llm.timeout` or DuckDB's interrupt.
- **No LLM request is paid for twice without your doing:** when the connection was lost after the PDF had been sent, it was
  sent up to four times. Now it is sent once, and the error row says that the provider may bill it. The same holds for
  HTTP 500, 502 and 504 from OpenAI. To try such files again, read them again.
- **A rate limit counts for the whole process:** after an HTTP 429 or 503 every file with the same key and model waits, not
  only the one that got it, and `Retry-After` may be a date.
- **Ctrl-C and `max_execution_time`** end a request at once, also while the connection is made.
- **DuckDB's HTTP log** has one entry per LLM request, without the key.
- **One second less per PDF** with a server that does not answer `Expect: 100-continue`, which is no longer sent.
- **Error rows:** a proxy that refuses is `llm.http`, no longer `llm.auth`, and the scan goes on. An `SSL_CERT_FILE` without a
  certificate is `llm.config` before anything is sent. On macOS the keychain is trusted.

## v2026.12.19

New since v2026.12.18:

- **A 0 % invoice without a tax line gets tax 0:** when the LLM answer gives no tax total, every VAT rate in it is 0
  and the totals without and with tax are equal (reverse charge, zero-rated supply), `totals.tax` is 0 with the info
  `llm.derived` ([guide 03](docs/guides/03-errors.md)), rated by those two totals; it was NULL before. The tax total
  now takes part in `extraction.confidence` for these rows.
- **LLM extraction measured on held-back invoices:** 104 invoices of 46 groups the tuning never saw, read with
  `gemini-4-hydrogen` from text PDFs: 94.8 % of the values printed on the page right, 96.9 % of those rated 0.9 or
  higher right, 0.5 % hallucinated ([guide 10](docs/guides/10-llm-extraction.md)); and on 24 of the owner's own
  invoices (booking fields, annotated by hand): 96.4 % right (97.3 % with the 0 % tax rule below), 99.2 % of those
  rated 0.9 or higher right, none hallucinated. **The LLM extraction is no longer a preview.**

## v2026.12.18

New since v2026.12.17:

- **PDFs without embedded XML are read with an LLM (preview):** `read_invoice` and `read_document` with
  `llm := 'fallback'` and a `CREATE SECRET (TYPE datazoo_ai, SERVICE 'gemini' | 'openai', PROVIDER env)` send a plain
  or scanned PDF to Gemini or OpenAI and read the answer into the invoice columns, with `status = 'extracted'`, a
  confidence per value and per document, and the same value and totals checks as XML. Nothing is sent without both;
  a PDF is only sent after the helper process has inspected it (`llm.inspect` otherwise). Every call is billed by the
  provider and there is no cache: read with `ignore_errors := true` and store the results
  ([guide 10](docs/guides/10-llm-extraction.md), [example 15](examples/15_llm_fallback.sql)). Gemini's default model
  is `gemini-4-hydrogen` (`llm_model` picks another). On the tuning invoices it reads 95.3 to 96.2 % of the values
  printed on the page right, and 97.5 % or more of those rated 0.9 or higher; the held-back measurement is still to come, so
  check every extracted row before booking it.
- **New column `extraction`** (STRUCT(method, provider, model, prompt_version, confidence, field_confidence)), only
  in a query with `llm := 'fallback'`. A table stored with `CREATE TABLE … AS SELECT * FROM read_invoice(…)` without
  it lacks the column, and one stored with it has one more: `INSERT INTO … SELECT *` between the two fails; name the
  columns or use `INSERT INTO … BY NAME`. A job that filters `status = 'ok'` never sees an extracted row.
- **New error kind `llm`** with the rules in [guide 03](docs/guides/03-errors.md#llm-extraction); an `llm_*` argument
  without `llm := 'fallback'` is the bind error `llm.config`.

- **Fix, INVOIC02 macros:** a table or view passed by name (or read by a query in parentheses) whose name was also
  the name of a step inside the macros (`big`, `d`, `f`, `inv`, `c`, `st`, `rm`, ...) was silently read as that step
  instead: `invoice_to_invoic02_rejections('big', ...)` rejected invoices that do not exist, and every macro that reads
  a relation (`invoice_to_invoic02`, `_fields`, `_rejections`, `_omitted`, `invoic02_fields_to_records`,
  `invoic02_to_invoice`, `_fields`) was exposed. The steps are now named `__erpl_edi_*`, a prefix your names must not
  start with; `make check_docs` fails on a macro step without it.
- **Fix, UBL writer:** a line's order number without its order line (BT-132) wrote a `cac:OrderLineReference`
  without `cbc:LineID`, which the UBL schema rejects (`write.schema`). It is now reported as `write.not_carried`
  (`lines[n].purchase_order_reference`) like other values UBL cannot hold.
- **INVOIC02 fields back into records:** `invoic02_fields_to_records(fields, dict, structure)` writes a fields
  relation (the rows of `invoice_to_invoic02_fields` or `invoic02_to_invoice_fields`, reviewed or edited) as IDoc
  records; `invoice_to_invoic02` is now that macro over the fields of the invoices without a rejection, and its records
  are byte-identical to before ([guide 04](docs/guides/04-invoices-to-sap-idocs.md#reviewed-or-edited-fields-back-into-records)).
  An IDoc read and written this way keeps every record, Z segments included.
- **Rejections name their record:** `invoice_to_invoic02_fields(..., structure := ...)` gives each field its `segnum`
  and `psgnum` (new columns `segnum`, `psgnum`, `severity`, at the end), `invoice_to_invoic02_rejections` gains
  `structure`, `segnum`, `psgnum` and `location` (`segnum 3 E1EDKA1+RS NAME1`), and the error of `invoice_to_invoic02`
  quotes the location ([guide 03](docs/guides/03-errors.md#rejections-an-invoice-that-cannot-become-an-idoc)). **A
  query that selects `*` from `invoice_to_invoic02_fields` or `_rejections` into a stored table** gets the new
  columns: list the columns, or use `INSERT … BY NAME`.
- **`invoice_to_invoic02` and `invoice_to_invoic02_rejections` need erpl_idoc v2026.12.18 or later** (they encode
  with its segment name from a column); an older one stops the query and says so (`FORCE INSTALL erpl_idoc FROM
  'https://get.erpl.io'`, which has each release before DuckDB's community repository). `invoice_to_invoic02_fields`
  still needs no erpl_idoc.
- **`make oracle` checks IDocs derived from XRechnung:** every committed XRechnung sample that encodes is written as
  INVOIC02, read back, completed from the original, written as XRechnung and validated by KoSIT; its EN 16931 terms
  are compared with the original's.

- **The INVOIC02 mapping has a `direction` column** (`both`, `out`, `in`), so one table can also serve reading SAP's
  IDocs back into invoices ([guide 04](docs/guides/04-invoices-to-sap-idocs.md#writing-and-reading-back-the-direction-column)).
  A row without one keeps its meaning (written only, or the shipped row's direction). `invoic02_default_mapping()`
  gains the column as its last, after `note`, and ten read-only (`in`) rows: the dates 026/028/001, the references
  002/012, the partners LF/AG/WE, E1EDP02 012 and E1EDP26 005. **A full copy of it** (`CREATE TABLE m AS FROM
  invoic02_default_mapping()`) that gets rows with four positional values (`INSERT INTO m VALUES ('unit', 'XPP', 'PCE',
  '…')`) now fails, because DuckDB needs a value for every column: name the columns (`INSERT INTO m (kind, source,
  target, note) VALUES …`) or add the direction as a fifth value. A copy unioned by position with a four-column table
  needs `UNION ALL BY NAME`.
- **The writers ignore an invoice's `envelope`, as they ignore `profile`:** `check_invoice` and `COPY … (FORMAT
  xrechnung | peppol | ubl | cii | zugferd | ksef | edifact | x12)` no longer report it as `write.not_carried` (or, for
  EDIFACT, X12 and KSeF, as a note). An invoice read from an IDoc or an interchange therefore needs no
  `NULL AS envelope` before it is written. The interchange `COPY … (FORMAT edifact | x12)` writes is still addressed
  by the COPY's options only.
- **INVOIC02 reading, fixes from the review:** an IDoc whose item texts sit at SEGNUM 2148 or later no longer stops the
  query with an INTEGER overflow; a VAT rate that only a document charge has gets its taxable amount (it was NULL); a
  number that parses but does not fit its column (a quantity of 10^13) is NULL plus `map.value` instead of stopping
  the batch; a record whose every field is blank is kept in `invoic02_to_invoice_fields` and written back by
  `invoic02_fields_to_records`. `invoic02_to_invoice_fields` gains `document_index` (after `document_key`), to join
  with `invoic02_to_invoice`. The fix-it of a `mapping.missing` or condition message is an `INSERT INTO <mapping>
  (kind, source, target, direction) VALUES (…)` ready to paste. The `idocs` argument takes a schema-qualified table
  (`staging.recs`), and with `allow_empty := true` a list in which only some patterns match nothing.
- **INVOIC02 writing, fixes from the review:** `invoice_to_invoic02` builds the fields once instead of three times;
  `invoic02_fields_to_records` rejects a `seg_index` or `parent_index` outside 1 to 999999, naming the record.
- **Two concepts with one item reference or line amount qualifier** (E1EDP02, E1EDP26) now stop the query, as the other
  qualifier kinds always did. New mapping kinds `condition`, `text_id`, `payment_means` (read only), and the message
  codes `[mapping.invalid]` and `[mapping.ambiguous]` ([guide 03](docs/guides/03-errors.md#rejections-an-invoice-that-cannot-become-an-idoc)).

- **SAP's INVOIC02 IDocs are read back into invoices:** `invoic02_to_invoice(idocs, dict)` gives `read_invoice`'s
  columns for SD billing output, so `check_invoice` and the writers work on it (SAP billing to XRechnung);
  `invoic02_to_invoice_fields` shows every field with the column it fills or why it does not, and
  `invoic02_field_contract()` the fields both directions know
  ([guide 04](docs/guides/04-invoices-to-sap-idocs.md#6-from-sap-invoic02-idocs-back-into-invoices)). Warnings name
  the IDoc record (`segnum 83 E1EDP26+003 BETRG`). Needs erpl_idoc v2026.12.18 or later (an older one stops the query
  and says so).
- **SAP billing to XRechnung, end to end:** guide 04 shows an SD billing IDoc read, completed from master data in SQL
  (Leitweg-ID, electronic addresses, seller contact, payment means), checked and written as XRechnung
  ([guide 04](docs/guides/04-invoices-to-sap-idocs.md#sap-billing-to-xrechnung)); `make oracle` has the KoSIT validator
  check the file. What an IDoc → invoice → IDoc round trip keeps, and the six things it does not, are listed
  ([guide 04](docs/guides/04-invoices-to-sap-idocs.md#what-a-round-trip-keeps)).
- **Example 14** ([examples/14_sap_billing_to_xrechnung.sql](examples/14_sap_billing_to_xrechnung.sql)): a file port's
  billing IDocs into XRechnung files, with master data, `check_invoice`, and only complete invoices written; the US
  excerpt next to the German invoice is held back. `make examples` runs it against an erpl_idoc with R1/R2 and reports
  `SKIP-IDOC-R1` without one, as `make check_docs` does for the guides.
- **Not supported: ORDERS05, ORDRSP and DESADV IDocs.** They wait for a committed definition and a sample SAP produced
  ([ADR 0011](docs/adr/0011-idoc-to-classes.md), decision 12); the README says so.
- **`make check_docs` compares ADR 0011's INVOIC02 mapping tables with `invoic02_field_contract()`**
  (`scripts/check_invoic02_contract.py`): target, BT and direction of every field, and every contract row named by
  the tables, so the decision record and the code cannot drift apart.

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
