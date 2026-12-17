# Release notes

Changes a user of a stored table has to act on (ADR 0004 decision 2). The release text on GitHub repeats them.

## Unreleased

- **New top-level column `ksef`** in `read_invoice` (and the `document` of `read_document`): the KSeF FA(3) data
  without an EN 16931 term (ADR 0009 decision 9). It is NULL for every format except KSeF. A table stored with
  `CREATE TABLE … AS SELECT * FROM read_invoice(…)` before this release lacks the column, so
  `INSERT INTO … SELECT * FROM read_invoice(…)` fails with a binder error. Rebuild the table once as in
  [guide 01](guides/01-reading-an-inbox.md) ("After an update of the extension").
- **New nested fields:** `preceding_invoices[].ksef_number`, `other_parties[].ksef`, `lines[].ksef`. An `INSERT` into
  an old table leaves them out without an error; the check of guide 01 names the columns to rebuild.
- **KSeF FA(3) is read** ([guide 09](guides/09-ksef.md)). FA(2) stays detected, not mapped.
- **KSeF FA(3) is written** (`COPY … (FORMAT ksef)`, `to_ksef`, `check_invoice(b, 'ksef')`;
  [guide 09](guides/09-ksef.md#5-writing-fa3)). `check_invoice` takes the KSeF options as named arguments
  (`drop`, `cash_accounting`, …); on another format they are a binder error. A query that matched the text of the
  unknown-format error ("… edifact and x12") now sees "… x12 and ksef".
- **KSeF login signatures:** the secret type `ksef`, `ksef_auth_request`, `xades_sign` and `xades_verify`
  ([guide 09](guides/09-ksef.md#6-the-ksef-login-xades)). Nothing to act on for existing tables.
- **KSeF reading, two changes in what a file gives:** a line note `DodatkowyOpis` with `NrWiersza` and the key
  `Uwagi` has an empty `subject_code`; a line with an erpl_edi marker (`erpl-edi:v1:BG-20`/`BG-21`) reads back as
  the document allowance or charge it was written from (`map.converted`). On a `381`, `ksef.settlement` charges and
  deductions are negated like every other amount.
