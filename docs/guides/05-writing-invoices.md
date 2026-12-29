# 05 Writing e-invoices: XRechnung, Peppol, UBL and CII from SQL

Your billing data is in tables. `erpl_edi` turns each row into an e-invoice file: XRechnung (UBL or CII), Peppol BIS
Billing 3.0, or plain EN 16931 UBL or CII. Before anything is written, every invoice is checked, and each problem names
the invoice, the field, the business term and the remedy. A runnable version of this page is
[`examples/05_billing_to_xrechnung.sql`](../../examples/05_billing_to_xrechnung.sql).

| You want | Use |
|---|---|
| a list of what is wrong, before writing | `check_invoice(invoice, format)` |
| one file per invoice | `COPY (…) TO 'dir' (FORMAT xrechnung)` |
| the document as text, e.g. for an API | `to_xrechnung(invoice)`, `to_peppol`, `to_ubl`, `to_cii` |

## 1. One row per invoice, named like the model

An invoice is one row whose columns are named as in `erpl_edi_model()`: `number`, `issue_date`, `currency`,
`seller`, `buyer`, `payment`, `lines`, and so on. Nested parts are STRUCTs and lists. Leave out what you do not have.
`read_invoice` returns exactly this shape, so a row read from one format can be written in another.

```sql
CREATE TABLE invoice_header AS SELECT * FROM (VALUES
  ('RE-2026-0101', DATE '2026-12-15', DATE '2027-01-14', 'Stadtwerke Musterstadt', 'Hamburg', '20095', '04011000-12345-34')
) t(number, issue_date, due_date, customer, city, postcode, leitweg_id);

CREATE TABLE invoice_line AS SELECT * FROM (VALUES
  ('RE-2026-0101', 1, 'Kreiselpumpe KP-40', 4,   'H87', 249.00, 19),
  ('RE-2026-0101', 2, 'Montage',            3.5, 'HUR',  85.00, 19),
  ('RE-2026-0101', 3, 'Fachbuch Pumpen',    1,   'H87',  39.90,  7)
) t(number, pos, article, quantity, unit, price, vat_rate);

CREATE VIEW billing AS
SELECT h.number, h.issue_date, h.due_date, 'EUR' AS currency, h.leitweg_id AS buyer_reference,
       {'name': 'Muster Pumpen GmbH', 'vat_id': 'DE123456789',
        'address': {'lines': ['Industriestraße 5'], 'postcode': '10115', 'city': 'Berlin', 'country': 'DE'},
        'contact': {'name': 'Erika Muster', 'phone': '+49 30 1234567', 'email': 'rechnung@muster-pumpen.example'},
        'electronic_address': {'scheme': 'EM', 'id': 'rechnung@muster-pumpen.example'}} AS seller,
       {'name': h.customer, 'address': {'postcode': h.postcode, 'city': h.city, 'country': 'DE'},
        'electronic_address': {'scheme': 'EM', 'id': 'eingang@stadtwerke.example'}} AS buyer,
       {'means_code': '58', 'accounts': [{'iban': 'DE02120300000000202051'}]} AS payment,
       list({'id': l.pos::VARCHAR, 'quantity': l.quantity, 'unit': l.unit, 'price': {'net': l.price},
             'vat': {'category': 'S', 'rate': l.vat_rate}, 'item': {'name': l.article}} ORDER BY l.pos) AS lines
FROM invoice_header h JOIN invoice_line l USING (number)
GROUP BY ALL;
```

- **Lines from a LEFT JOIN:** an invoice without lines would get one line of NULLs. Write
  `list({…}) FILTER (WHERE l.pos IS NOT NULL)`; `check_invoice` reports an empty `lines` as `write.missing`.
- **Numbers:** use DECIMAL or integers. A DOUBLE such as `0.1 + 0.2` arrives as 0.30000000000000004 and is rejected
  (`write.value`): an amount may have two decimal places, and a price, quantity or rate with 15 or more significant digits is taken
  for DOUBLE noise. The message names the term
  (`the net price (BT-146)`) and the remedy, `round(x, 2)` for amounts or a cast to `DECIMAL(18, 4)`. A DOUBLE that
  prints in scientific notation (`1e-07`) gets the same remedy.
- **Dates:** a DATE column. A TIMESTAMP at midnight is taken as its day; one with a time of day is an error that says
  to cast with `::DATE`.
- **A column that is not part of the invoice** (an ERP key, a file name) is an error at bind time that names it and
  offers `SELECT * EXCLUDE (…)`. A misspelt name gets the nearest field (`curency` → `currency`), and common words get
  their place (`zip` → `address.postcode`).
- **Rows of a reader** can be written as they are: `filename`, `status`, `raw`, `segments`, `warnings` and the other
  reader columns are ignored. Not ignored are a column you added, such as `rule` of a
  [partner rule](06-edi.md#partner-rules), and `extraction` of `llm := 'fallback'`: `SELECT * EXCLUDE (rule)` or
  `EXCLUDE (extraction)`.

## 2. What is computed, and what is checked

**Computed when left out:**
- line amounts: quantity × price ± line allowances and charges;
- the VAT breakdown, one row per category and rate;
- every total, with the payable amount;
- the exemption codes that follow from the category;
- `type_code` 380.

VAT is rounded per rate, half up: 1293.50 × 19 % = 245.765 gives 245.77.

**Checked when given:** sums must be equal to the cent. A breakdown row's VAT may be up to 1.00 off, a line amount
0.02, as the EN 16931 and Peppol rules allow. A value is never silently replaced.

```sql
SELECT number, totals.line_net, totals.tax, totals.payable
FROM read_invoice('test/data/committed/kosit/standard/01.01a-INVOICE_ubl.xml');
```

`check_invoice` returns one row per problem as a list of STRUCT(kind, severity, rule, location, message), the same shape as
the `warnings` of `read_invoice`. An empty list means the invoice can be written:

```sql
SELECT number, check_invoice(b, 'xrechnung') AS problems FROM billing b;
```

A typical mistake is the ERP's own unit `Stk` instead of the UN/ECE code:

```sql
SELECT p.severity, p.rule, p.location, p.message
FROM (SELECT * REPLACE (list_transform(lines, lambda l: struct_update(l, unit := 'Stk')) AS lines) FROM billing) b,
     unnest(check_invoice(b, 'xrechnung')) AS u(p);
```

The message carries the remedy: *unit (BT-130): 'Stk' is not a UN/ECE Recommendation 20 and 21 unit (BR-CL-23);
pieces are H87 or C62, hours HUR, days DAY, kilograms KGM, metres MTR, litres LTR, a flat rate LS*.

What `check_invoice` covers:
- the mandatory fields of EN 16931, XRechnung (BR-DE) and Peppol, with Peppol's German rules when seller and buyer
  are both in Germany;
- the sums and the VAT categories;
- the code lists of the pinned EN 16931 Schematron: units, countries, currencies, identifier and address schemes,
  payment means, exemption codes;
- the payment data against the payment means;
- sub-line trees;
- the XRechnung Skonto line (`#SKONTO#TAGE=14#PROZENT=2.00#`).

It is not the full Schematron. What it misses, the official validators find: `make oracle` writes every committed
sample in every format and runs KoSIT (XRechnung, Peppol) and Mustang (CII) over the files. All are accepted.

## 3. Write files with COPY

```sql
COPY (SELECT * FROM billing) TO 'out/xrechnung' (FORMAT xrechnung);
```

```sql
SELECT parse_filename(file) FROM glob('out/xrechnung/*');
```

- **Formats:** `xrechnung` (UBL by default, `syntax 'cii'` for CII), `peppol` (UBL), `ubl`, `cii`. Plain `ubl` and `cii`
  write EN 16931. `cii` keeps a Factur-X EXTENDED specification id, since the CII writer holds that profile.
- **Target:**
  - A directory, created with its parents if missing: one file per invoice.
  - Or a file ending in `.xml`, for exactly one invoice. Zero rows write nothing.
- **Names:** the invoice number, with characters other than letters, digits, `.`, `-` and `_` replaced by `_`
  (`RE/2026/001` → `RE_2026_001.xml`). `file_column 'col'` takes the name from a column of the query instead; that name
  must already be safe. Two invoices with the same name, also if they differ only in case, are an error.
- **Existing files** are an error unless the statement says `OVERWRITE` (or `OVERWRITE_OR_IGNORE`):
  `(FORMAT xrechnung, OVERWRITE)`. Both replace the files of the same name and leave every other file in the
  directory alone; unlike Parquet's `OVERWRITE`, nothing else is deleted. This holds for `s3://` targets too: each
  file is looked up before anything is written.
- **All or nothing for the data:** every invoice is checked, written and validated against the XSD into a staging
  directory (inside the target if it exists, else next to it; for remote targets in the temp directory) before the
  first file appears. One bad invoice among a thousand writes none. When several invoices fail, the error lists the
  kinds of problem first, each with the number of invoices it hits (`412 × lines[].unit [write.code]: …`), then a few
  examples, and ends with a GROUP BY query that gives the full count per kind.
  Publication then renames file by file; if that fails part-way, the error says how many files were published.

```sql
COPY (SELECT *, 'rechnung-' || number AS file FROM billing) TO 'out/named' (FORMAT xrechnung, file_column 'file');
```

## 4. One document as text

`to_xrechnung`, `to_peppol`, `to_ubl` and `to_cii` return the XML of one invoice: for an API, a message queue or a
BLOB column. A NULL invoice gives NULL. A problem fails the query with the same messages as COPY, so call
`check_invoice` first when some rows may be incomplete.

```sql
SELECT number, left(to_xrechnung(b, syntax := 'cii'), 120) AS start FROM billing b;
```

## 5. From one format to another

A row of `read_invoice` is an invoice in this shape. Converting an XRechnung in CII into XRechnung in UBL is one
query:

```sql
COPY (SELECT * FROM read_invoice('test/data/committed/kosit/standard/01.01a-INVOICE_uncefact.xml'))
TO 'out/converted' (FORMAT xrechnung);
```

A ZUGFeRD PDF converts the same way, as long as it has what XRechnung asks for. Ask first: this Factur-X sample has
an attachment URL without a scheme (`url:gffter`, BR-TMP-2), and payment data that does not fit its payment means
(BR-DE-23 to -25):

```sql
SELECT p.rule, p.location, p.message
FROM read_invoice('test/data/committed/akretion/pdf/invoice_EN16931.pdf') r, unnest(check_invoice(r, 'xrechnung')) AS u(p)
WHERE p.severity = 'error';
```

The metadata columns of `read_invoice` (`filename`, `status`, `warnings`, …) are recognised and skipped. So are
`profile` and `envelope`: they say where a row came from (an IDoc's control record, an interchange's UNB/ISA), not
what the invoice says, and are neither written nor reported.

**Nothing is lost silently.**
- A field the target format cannot hold is `write.not_carried`. Examples: a second note on a UBL line, parties beyond
  seller, buyer and payee outside CII EXTENDED, or sub-lines in plain CII.
- So is a value the reader already had to drop (its `warnings`).
- `write.not_carried` is an error by default. With `allow_lossy := true` (COPY: `allow_lossy true`) it is a warning
  that `check_invoice` still lists, and the rest is written.

```sql
SELECT p.severity, p.rule, p.location
FROM read_invoice('test/data/committed/akretion/xml/factur-x-extended.xml') r,
     unnest(check_invoice(r, 'ubl', allow_lossy := true)) AS u(p)
WHERE p.rule = 'write.not_carried';
```

## 6. Peppol

Peppol needs participant ids as electronic addresses (an email address, `EM`, is not allowed), for example a GLN
`{'scheme': '0088', 'id': '4000001000005'}` or a German VAT number `{'scheme': '9930', 'id': 'DE123456789'}`. GLNs are
checked for their GS1 check digit. The business process is always Peppol's own
(`urn:fdc:peppol.eu:2017:poacc:billing:01:1.0`). The invoice needs a buyer reference or a purchase order reference.

```sql
SELECT p.location, p.message
FROM billing b, unnest(check_invoice(b, 'peppol')) AS u(p)
WHERE p.severity = 'error';
```

```sql
SELECT number, len(check_invoice(b, 'peppol')) AS problems
FROM (SELECT * REPLACE (struct_update(seller, electronic_address := {'scheme': '0088', 'id': '4000001000005'}) AS seller,
                        struct_update(buyer,  electronic_address := {'scheme': '0088', 'id': '4000001000012'}) AS buyer)
      FROM billing) b;
```

## Rules

| Rule | Meaning |
|---|---|
| `write.missing` | a required field is empty: the business term and what to put there |
| `write.total` | a given amount does not match the computed one: both values and how it was computed |
| `write.value` | a value that cannot be right: a rate of 0.19, a DOUBLE amount, a date that is not a date, a full card number (never repeated in the message) |
| `write.code` | not in the code list: the list and the usual values |
| `write.not_carried` | the format cannot hold it (an error unless `allow_lossy`) |
| `write.schema` | the written XML failed its XSD: a defect of erpl_edi, please report it |
| `write.file` | a file name or an existing file |
| `write.envelope` | EDIFACT / X12 only: a control number that is malformed or used twice ([guide 06](06-edi.md#control-numbers)) |

COPY and the `to_*` functions report the first ten problems, each with invoice number, field and remedy, then the
number of invoices with problems and the query that lists them all. See also [03 Errors](03-errors.md#writing-invoices).
