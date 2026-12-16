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
- **KSeF FA(3) is read** ([guide 08](guides/08-ksef.md)). FA(2) stays detected, not mapped.
