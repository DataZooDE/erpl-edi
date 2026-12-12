# ADR 0005: writing XRechnung, Peppol, CII and UBL

Status: proposed, 2026-12-12.

## Context
From 1 January 2027 larger German companies must issue e-invoices. Their data is in tables. The user is a data engineer
or an accounts receivable clerk with SQL, not an expert in EN 16931. An invoice the recipient's portal rejects is worse
than an error here, and a value that disappears without a word is worse than both.

## The surface

```sql
-- one file per row, named after the invoice number
COPY (SELECT * FROM billing) TO 'out' (FORMAT xrechnung);
COPY (SELECT * FROM billing) TO 'out' (FORMAT xrechnung, syntax 'cii', file_column 'target_name', on_exists 'overwrite');
COPY (SELECT * FROM billing WHERE number = 'R-1') TO 'r1.xml' (FORMAT peppol);

-- in a query: XML text, or every problem of every invoice before anything is written
SELECT number, to_xrechnung(b) AS xml FROM billing b;
SELECT number, unnest(check_invoice(b, 'xrechnung')) AS problem FROM billing b;
```

| Format | Syntax | `specification_id` written | `business_process` if NULL |
|---|---|---|---|
| `xrechnung` | `ubl` (default), `cii` | XRechnung 3.0; a row that names the XRechnung extension keeps it | Peppol billing 01 |
| `peppol` | `ubl` | BIS Billing 3.0 | Peppol billing 01 |
| `ubl`, `cii` | fixed | the row's own; NULL: `urn:cen.eu:en16931:2017` | not written |

`to_xrechnung(invoice, syntax := 'ubl', allow_lossy := false)`, `to_peppol`, `to_ubl`, `to_cii` and
`check_invoice(invoice, format, syntax := NULL)` take a row or a STRUCT.

## Decisions

1. **Input by name, strictly.** Fields are matched by name with the invoice model, at every level; a missing one is NULL.
   An unknown name is a binder error with the nearest known name: DuckDB's own STRUCT cast drops it silently (checked on
   2.0.1). The metadata columns of `read_invoice` (`filename`, `status`, …) are accepted and ignored, so
   `SELECT * FROM read_invoice(...)` can be written again. A row with `status = 'error'` is an error.
2. **Numbers keep their digits.** Input is cast to DECIMAL(38,10), not to the model's scale, so nothing is rounded on the
   way. Amounts with more than two decimals are an error ("round it": BR-DEC), prices and quantities are written as they
   are. All arithmetic is exact decimal arithmetic in the core; rounding is half away from zero.
3. **Missing values that follow from others are computed.** Line numbers (1..n), `lines[].net_amount`, `vat_breakdown`,
   all `totals`. `type_code` defaults to 380. Nothing else is guessed: no currency, unit, VAT category or payment means.
4. **Given values are checked, never replaced.** Sums must be equal to the cent; the VAT of a breakdown row may differ by
   less than 1.00, and a line by 0.02, as in the official rules (BR-CO-17, PEPPOL-EN16931-R120).
5. **Nothing is lost silently.** Every filled field is either written or reported as `write.not_carried` (an error, or
   with `allow_lossy := true` left out). What fits is decided by `specification_id`: `other_parties` or a line's own
   delivery note need EXTENDED in CII, sub-lines the XRechnung extension. The core keeps a list of fields it has written;
   a test sets every field of the model and proves that none is missing from both lists.
6. **All problems at once.** An invoice is checked completely, then one error names up to ten problems, each with
   field, business term and remedy. `check_invoice` returns them as rows (the same STRUCT as `warnings`).
   Rules: `write.missing`, `write.total`, `write.value`, `write.not_carried`, `write.schema`.
   We check what makes a portal reject typical invoices: the mandatory fields of EN 16931, XRechnung (BR-DE) and Peppol
   (R001, R010, R020), sums, and payment means against the payment data. This is not the Schematron; the README says so.
7. **Every document is validated** against the XSD tables before it leaves (`write.schema`). Characters XML cannot hold are
   `write.value` with the field.
8. **Document type decides the UBL root:** 381, 396, 261 and the other credit note codes give a `CreditNote`.
9. **Files.** The target is a directory (created if missing), or one `.xml` file for exactly one row. The name is the
   invoice number; characters that are not letters, digits, `.`, `-` or `_` become `_` (RE/2026/001 → RE_2026_001.xml).
   Two invoices with the same name (also if only the case differs) are an error. `file_column` gives own names; a path
   separator in it is an error. All files are written under temporary names and renamed when all rows are good, so
   a failed COPY leaves nothing behind. An existing file is an error unless `on_exists 'overwrite'`. DuckDB keeps its own
   options (`OVERWRITE`, `FILENAME_PATTERN`) to itself, hence own names; `file_column` is the name erpl_idoc uses.
10. **Where the code is.** `src/edi/edi_decimal.hpp`, `edi_complete.cpp` (defaults, sums, checks), `edi_write.cpp`
    (XML writer), `edi_write_ubl.cpp`, `edi_write_cii.cpp`: no DuckDB. `src/register_write.cpp`: SQL input, functions, COPY.

## How it is proved
- `make oracle`: KoSIT validator 1.6.3 with the XRechnung (2026-08-31) and Peppol (3.0.21) configurations, and
  Mustang 2.27.0, all pinned by SHA-256. Every file we write from the committed samples and from the SQL billing example
  must be accepted, unless the source itself is rejected.
- Read → write → read over all committed samples gives the same invoice; the reader is tested against lxml, so this
  checks the writer. Each exception is listed with its reason.
- The same invoice written as UBL and as CII reads back equal.

## Not in this step
Writing PDFs (W2), KSeF (W3), EDIFACT and X12 (E1), sending anything, a Schematron engine.
