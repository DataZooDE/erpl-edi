# ADR 0005: writing XRechnung, Peppol, CII and UBL

Status: accepted, 2026-12-15.

## Context
From 1 January 2027 larger German companies must issue e-invoices. Their data is in tables. The user is a data engineer
or an accounts receivable clerk with SQL, not an expert in EN 16931. An invoice the recipient's portal rejects is worse
than an error here, and a value that disappears without a word is worse than both.

## The surface

```sql
-- the usual source: an invoice header table and a line table
CREATE VIEW billing AS
SELECT h.number, h.issue_date, h.currency, h.buyer_reference,
       {'name': h.seller_name, 'vat_id': h.seller_vat_id, ...} AS seller,
       list({'quantity': l.qty, 'unit': l.unit, 'price': {'net': l.price}, 'vat': {'category': 'S', 'rate': 19},
             'item': {'name': l.text}} ORDER BY l.pos) FILTER (l.pos IS NOT NULL) AS lines
FROM invoice_header h LEFT JOIN invoice_line l USING (number) GROUP BY ALL;

-- every problem of every invoice, before anything is written ([] for a good one, never NULL)
SELECT number, unnest(check_invoice(b, 'xrechnung')) AS problem FROM billing b;

-- one file per row, named after the invoice number
COPY (SELECT * FROM billing) TO 'out' (FORMAT xrechnung);
COPY (SELECT * FROM billing) TO 'out' (FORMAT xrechnung, syntax 'cii', file_column 'target_name', OVERWRITE);
COPY (SELECT * FROM billing WHERE number = 'R-1') TO 'r1.xml' (FORMAT peppol);

-- the XML text in a query
SELECT number, to_xrechnung(b) AS xml FROM billing b;
```

| Format | Syntax | `specification_id` written | `business_process` if NULL | Document types |
|---|---|---|---|---|
| `xrechnung` | `ubl` (default), `cii` | XRechnung 3.0; a row naming the XRechnung extension keeps it | Peppol billing 01 | 326 380 384 389 381 875 876 877 (BR-DE-17) |
| `peppol` | `ubl` | BIS Billing 3.0 | Peppol billing 01 | as PEPPOL-EN16931-P0100/P0101 |
| `ubl`, `cii` | fixed | the row's own; NULL: `urn:cen.eu:en16931:2017` | not written | UNTDID 1001 subset of EN 16931 |

Every entry point takes the same options: `syntax`, `allow_lossy` (default false). `to_xrechnung(invoice, …)`,
`to_peppol`, `to_ubl`, `to_cii`, `check_invoice(invoice, format, …)`, and COPY.

## Decisions

1. **Input by name, strictly, with help for the usual mistakes.** Fields are matched by name with the invoice model at
   every level, case-insensitively; a missing one is NULL. An unknown name is a binder error with the nearest known name
   and common aliases (`street` → `address.lines`, `zip` → `postcode`). A wrong shape says what is expected
   (`lines[].price is a STRUCT, got DOUBLE: write {'net': price}`). The metadata columns of `read_invoice` and the
   column named by `file_column` are not invoice fields. Any other extra column: the error shows
   `SELECT * EXCLUDE (customer_id) FROM …`. DuckDB's own STRUCT cast would drop unknown names silently (checked on 2.0.1).
2. **Values arrive as text and keep their digits.** Every scalar is cast to VARCHAR first (DECIMAL exactly, DOUBLE as
   its shortest text, so 1234567.89 stays 1234567.89), then parsed by the core. A value that does not parse
   (`'1.234,56'`, `'12.12.2026'`) is `write.value` with invoice, field, the text found and the expected form; it never
   stops the other invoices. Amounts with more than two decimals are `write.value` (BR-DEC), with the remedy
   `round(x, 2)`. Prices and quantities are written as given. Arithmetic is exact (`edi_decimal`), rounding half away
   from zero.
3. **Absent means absent.** A string that is empty or only spaces, and a STRUCT whose fields are all absent, count as
   absent at every level. So a `LEFT JOIN` phantom line is no line, and an invoice without lines is `write.missing`.
4. **Values that follow from others are computed field by field.** Line ids (1..n where all are NULL), line net amounts,
   the VAT breakdown and every total. Given `vat_breakdown` rows are matched on category and rate: a row with only
   `{'category': 'AE', 'exemption_reason': …}` gets its amounts. `prepaid` and `rounding` default to 0. Not
   computable, so required: `totals.tax_in_tax_currency` when `tax_currency` is set (there is no exchange rate).
   For AE, K, G and O the exemption code follows from the category (VATEX-EU-AE, …-IC, …-G, …-O); E needs a reason.
   `type_code` defaults to 380, but a negative amount due without a type code is an error that names both remedies
   (381 with positive amounts, or a negative 380 on purpose). Nothing else is guessed.
5. **Given values are checked, never replaced.** Sums equal to the cent; a breakdown row's VAT may differ by less than
   1.00 and a line by 0.02, as in BR-CO-17 and PEPPOL-EN16931-R120, except where a category fixes the value: E, AE, K,
   G, O and Z have VAT 0, O has no rate. A VAT rate above 0 and below 1 is an error (`0.19 means 0.19 %`). The one value
   a format replaces is `specification_id`; replacing an ID that carries more (an extension, a national CIUS) is
   `write.not_carried`.
6. **Nothing is lost silently.** Every filled field is written or reported as `write.not_carried`: an error, or with
   `allow_lossy` a warning that `check_invoice` still lists. What fits follows the specification: `other_parties` or a
   line's own delivery note need EXTENDED (CII), sub-lines EXTENDED or the XRechnung extension. A row from
   `read_invoice` whose `warnings` say that the reader already lost something (`map.value`, `map.repeated`,
   `map.other_tax`, `map.base64`, rounded decimals) counts the same way. A row whose `status` is `error`, `unmapped`,
   `not_an_invoice` or `unrecognised` gives one problem: it is not an invoice.
7. **Code lists.** Units (UN/ECE Rec 20/21), countries, currencies, VAT categories, document types, payment means,
   allowance and charge reasons, exemption codes, identifier schemes (ICD, EAS) and MIME types are checked against the
   lists in the pinned EN 16931 Schematron (generated by `codegen/codelists.py`, committed with their source).
   The message gives the remedy: `lines[2].unit (BT-130): 'Stk' is not a UN/ECE unit; pieces are H87 or C62`.
8. **What a portal rejects is checked before writing.** Mandatory fields of EN 16931, XRechnung (BR-DE) and Peppol (R001,
   R010, R020), sums, categories, code lists, payment means against the payment data (BR-DE-23 to -25), sub-line trees
   (missing parent, cycle, duplicate id; only top-level lines are summed). This is not the Schematron, and the README
   says so; `make oracle` runs the real one.
9. **All problems at once.** Each invoice is checked completely. `check_invoice` returns them as rows (the STRUCT of
   `warnings`). COPY and `to_*` fail with the first ten problems, each with invoice number, field, business term and
   remedy, the count of invoices with problems, and the query that lists them all. Rules: `write.missing`,
   `write.total`, `write.value`, `write.code`, `write.not_carried`, `write.schema`, `write.file`.
10. **Privacy.** A card number with more than the first six and last four digits is `write.value`, and the message does
    not repeat it.
11. **Every document is validated** against the XSD tables before it leaves (`write.schema`). Characters XML cannot hold
    are `write.value`. The XML writer escapes all text; nothing is inserted raw.
12. **The UBL root follows the document type:** the credit note codes give a `CreditNote`, with its own element order.
13. **Files.**
    - The target is a directory (created if missing), or a file ending in `.xml` (any case) for exactly one row. Any other
      extension on a target that does not exist is an error. Zero rows write nothing.
    - The name is the invoice number. Characters other than letters, digits, `.`, `-` and `_` become `_`
      (RE/2026/001 → `RE_2026_001.xml`). Windows device names (`CON`, `NUL`, …), trailing dots and names over 200
      bytes get a `_`. A name from `file_column` must already satisfy this policy, else `write.file`.
    - Two invoices with the same final name, also if only the case differs, are an error.
    - Existing files are an error unless `OVERWRITE` or `OVERWRITE_OR_IGNORE` (read from the statement as erpl_idoc
      does; a prepared statement that hides them refuses existing files).
    - **What is guaranteed:** every invoice is checked, written and validated into a staging directory next to the
      target before the first file is published, so any problem with the data, a name or an existing file leaves the
      target untouched. Publication renames file by file; if a rename fails or the process dies then, the files
      published so far stay, and the error says how many. Overwritten files cannot be restored. Remote targets
      (`s3://` and others without rename) are written only after all invoices passed, directly, with the same limit.
    - The destination directory is trusted to the user: we do not defend against another process changing it during
      the COPY.
    - Staging streams one invoice at a time, so memory does not grow with the number of invoices. Cancellation is
      checked between invoices and removes the staging directory.
14. **Where the code is.** `src/edi/edi_decimal.*`, `edi_codelists_gen.cpp`, `edi_complete.*` (absent, defaults, sums,
    checks), `edi_write.*` (XML writer, UBL, CII): no DuckDB. `src/register_write.cpp`: SQL input, functions, COPY.

## How it is proved
- **Values, independently:** an invoice with every field of the model filled, every list with two different values,
  is written; `codegen/golden_terms.py` (lxml) extracts the terms from the file, and they must equal the input.
- **Validity:** `make oracle` runs KoSIT validator 1.6.3 with the XRechnung (2026-08-31) and Peppol (3.0.21)
  configurations, and Mustang 2.27.0, pinned by SHA-256. Every file written from a committed sample the validator
  accepts, and from the example billing tables, must be accepted.
- **Round trip:** read → write → read over the committed samples gives the same invoice; each exception has a reason.
  UBL and CII of the same invoice read back equal.
- **Mistakes, by hand:** a dirty billing table with one defect per row (`Stk`, `Deutschland`, 0.19, a DOUBLE amount, a
  German date, `price: 19.99`, a phantom line, a negative 380, AE without lines in the breakdown, a full card number,
  a hostile file name, an existing file, two numbers that collide). Rule, location and remedy are written by hand.
- `examples/05_billing_to_xrechnung.sql` and guide 05 use the header and line tables above.

## Not in this step
Writing PDFs (W2), KSeF (W3), EDIFACT and X12 (E1), sending anything, a Schematron engine.

## Review
Design crew 2026-12-12 (usability, correctness, security; the design reviewer did not finish): all findings adopted.
