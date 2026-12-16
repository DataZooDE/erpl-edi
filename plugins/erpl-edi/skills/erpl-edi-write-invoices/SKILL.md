---
name: erpl-edi-write-invoices
description: >
  Write e-invoices from SQL with the erpl_edi DuckDB extension: turn billing tables (ERP exports, headers and lines)
  or invoices read with read_invoice into XRechnung (UBL or CII), Peppol BIS Billing 3.0, or EN 16931 UBL/CII files
  with COPY ... (FORMAT xrechnung | peppol | ubl | cii), or into XML text with to_xrechnung/to_peppol/to_ubl/to_cii,
  or into ZUGFeRD / Factur-X PDF/A-3 invoices (a readable page with the CII XML inside) with COPY ... (FORMAT zugferd)
  or to_zugferd_pdf, or into EDIFACT INVOIC / X12 810 interchanges for EDI partners with COPY ... (FORMAT edifact | x12),
  or into Polish KSeF FA(3) files with COPY ... (FORMAT ksef) or to_ksef (details: the erpl-edi-ksef skill).
  Use when the user wants to issue e-invoices (the German e-invoicing mandate, Leitweg-ID, public buyers, Peppol),
  convert an invoice from one format to another, or find out why an invoice cannot be written: check_invoice lists
  every problem with field, business term and remedy before anything is written.
---

# Write e-invoices with erpl_edi

## Setup

```text
-- get.erpl.io builds are not DuckDB-signed: start `duckdb -unsigned` (Python: config={'allow_unsigned_extensions': 'true'})
INSTALL erpl_edi FROM 'https://get.erpl.io';
LOAD erpl_edi;
```

## The shape: one row per invoice, named like the model

Columns are named as in `erpl_edi_model()` (`SELECT path, business_terms, description FROM erpl_edi_model()`):
`number`, `issue_date`, `due_date`, `currency`, `buyer_reference`, `seller`, `buyer`, `payment`, `lines`, …
Nested parts are STRUCTs and lists. Leave out what is not there. Do **not** fill totals or the VAT breakdown unless the
source has them: they are computed from the lines (VAT per rate, rounded half up), and given values are checked.

Build the row from the user's tables with `list({...} ORDER BY pos)` and `GROUP BY`:

```sql
CREATE TABLE inv_lines AS SELECT * FROM (VALUES ('RE-1', 1, 'Pumpe', 3, 'H87', 19.99, 19), ('RE-1', 2, 'Montage', 2.5, 'HUR', 80.00, 19))
  t(number, pos, article, quantity, unit, price, vat_rate);

CREATE VIEW billing AS
SELECT number, DATE '2026-12-15' AS issue_date, DATE '2027-01-14' AS due_date, 'EUR' AS currency,
       '04011000-12345-34' AS buyer_reference,
       {'name': 'Muster GmbH', 'vat_id': 'DE123456789', 'address': {'city': 'Berlin', 'postcode': '10115', 'country': 'DE'},
        'contact': {'name': 'Erika Muster', 'phone': '+49 30 123', 'email': 'rechnung@muster.example'},
        'electronic_address': {'scheme': 'EM', 'id': 'rechnung@muster.example'}} AS seller,
       {'name': 'Kunde AG', 'address': {'city': 'Hamburg', 'postcode': '20095', 'country': 'DE'},
        'electronic_address': {'scheme': 'EM', 'id': 'eingang@kunde.example'}} AS buyer,
       {'means_code': '58', 'accounts': [{'iban': 'DE02120300000000202051'}]} AS payment,
       list({'id': pos::VARCHAR, 'quantity': quantity, 'unit': unit, 'price': {'net': price},
             'vat': {'category': 'S', 'rate': vat_rate}, 'item': {'name': article}} ORDER BY pos) AS lines
FROM inv_lines GROUP BY number;
```

Pitfalls to catch while building it:
- **LEFT JOIN of lines:** use `list(...) FILTER (WHERE l.pos IS NOT NULL)`, or an invoice without lines gets one line
  of NULLs.
- **Numbers:** use DECIMAL, not DOUBLE. DOUBLE noise (0.30000000000000004, `1e-07`) is rejected: amounts may have two
  places; prices, quantities and rates with 15 or more significant digits are taken for DOUBLE noise. Cast with `round(x, 2)::DECIMAL(18,2)`, prices with `::DECIMAL(18,4)`.
- **Dates:** DATE columns; a TIMESTAMP with a time of day is rejected, cast with `::DATE`.
- **Rates:** in percent: `19`, not `0.19`.
- **Units:** UN/ECE codes. Pieces are `H87` or `C62`, hours `HUR`, a flat rate `LS`; German `Stk` is rejected.
- **Countries:** ISO 3166 codes (`DE`, not `Deutschland`).
- **Extra columns** (ERP keys) are a bind error. Use `SELECT * EXCLUDE (customer_id)`.

## Always check first

```sql
SELECT number, check_invoice(b, 'xrechnung') AS problems FROM billing b;
```

One row per problem, here with the ERP's unit `Stk` on every line:

```sql
SELECT number, p.severity, p.rule, p.location, p.message
FROM (SELECT * REPLACE (list_transform(lines, lambda l: struct_update(l, unit := 'Stk')) AS lines) FROM billing) b,
     unnest(check_invoice(b, 'xrechnung')) AS u(p)
ORDER BY number, p.location;
```

- An empty list (`[]`) means the invoice can be written. A `warning` does not stop the write.
- `location` is the model path (`lines[2].unit`). The message names the business term (BT-…), the rule (BR-…) and the
  remedy. Give the user the message, the fix in their own column names, and a corrected query.
- The format is a constant. For several formats, run one check per format and combine with UNION ALL.

| Rule | What to do |
|---|---|
| `write.missing` | fill the field. XRechnung needs a `buyer_reference` (the Leitweg-ID for public buyers), a seller contact (name, phone, email), cities and post codes, and electronic addresses (`{'scheme': 'EM', 'id': '…@…'}`) |
| `write.total` | the given amount differs from the computed one: correct it or leave it out |
| `write.value` | follow the remedy in the message (`write 19`, `round(x, 2)`, a date as DATE or YYYY-MM-DD) |
| `write.code` | use a code from the list the message names |
| `write.not_carried` | the target format cannot hold that field: another format, drop the field, or `allow_lossy := true` (it stays listed as a warning) |
| `write.schema` | a defect of erpl_edi: report it at https://github.com/DataZooDE/erpl-edi/issues |
| `write.file` | file name, collision or existing file: `file_column`, or `OVERWRITE` |
| `write.envelope` | EDIFACT / X12 control number malformed or used twice: `control_column` with a sequence |
| `write.internal` | an EDI interchange or a KSeF file would not read back as given: a defect of erpl_edi, report it |
| `write.dropped`, `write.defaulted`, `write.converted` | KSeF infos: a field left out by `drop`, an annotation written as "no", an allowance written as a line |

## Write

```sql
COPY (SELECT * FROM billing) TO 'out/xrechnung' (FORMAT xrechnung);
```

```sql
SELECT number, totals.tax, totals.payable FROM read_invoice('out/xrechnung/*.xml');
```

- **Formats:** `xrechnung` (UBL default; `syntax 'cii'`), `peppol`, `ubl`, `cii` (EN 16931; Factur-X EXTENDED is kept).
- **Target:** a directory (created if missing; one file per invoice, named after the number with unsafe characters
  as `_`), or one `.xml` file for exactly one invoice.
- **Options:** `file_column 'col'` names the files. `OVERWRITE` replaces existing files of the same name (local and `s3://`), which are refused otherwise; other files stay.
- **All or nothing:** every invoice is checked and staged before any file appears. One bad invoice writes nothing.
- **One document as text** (for an API): `to_xrechnung(b)`, `to_peppol(b)`, `to_ubl(b)`, `to_cii(b)`, with `syntax :=` and
  `allow_lossy :=`. A problem fails the query, so check first.

## ZUGFeRD / Factur-X PDFs

For a customer who wants a PDF they can read and a system can book: the same rows, the same check.

```sql
COPY (SELECT * FROM billing) TO 'out/zugferd' (FORMAT zugferd, language 'de');
```

- **Profiles:** `profile 'en16931'` (default), `'xrechnung'` (XRechnung CII inside, Leitweg-ID required), `'extended'`.
  Check with `check_invoice(b, 'zugferd', profile := 'xrechnung')`: the CII rules plus a `specification_id` (BT-24)
  of another profile or CIUS, which is `write.not_carried` (leave it out, or pick the matching profile).
- **Look:** `language` `de`/`en`/`fr`, `logo '<path>'` (PNG, JPEG, SVG) or `logo_column 'col'` (a BLOB per invoice),
  `accent '#1F4E79'`, `footer '…'` (company register, managing directors). These options exist only for `zugferd`.
- **Errors only rendering finds**, reported when writing: a character no built-in font has (Hebrew, for example) is
  `write.value` with field and code point; a bad logo is `write.value` at `logo`; caps are `write.limit`.
- **As a BLOB** (e-mail attachment): `to_zugferd_pdf(b, language := 'en', logo := (SELECT content FROM read_blob('logo.png')))`.
- **Own Typst template:** `template 'invoice.typ'`, run in a guarded helper process (`write.template` when it fails or
  exceeds its limits; not in DuckDB-Wasm). Guide: docs/guides/07-zugferd-pdf.md.

## EDIFACT and X12 for EDI partners

```sql
COPY (SELECT * EXCLUDE (buyer_reference) FROM billing) TO 'out/edifact' (FORMAT edifact,
      sender '4012345000009', sender_scheme '14', receiver '4098765000002', receiver_scheme '14');
```

- **One interchange per invoice**, `{number}.edi`: plain UN/EDIFACT INVOIC D96A, UNOC (ISO 8859-1); `version 'D01B'`.
  X12 810: `FORMAT x12`, `version '004010'` (default) or `'005010'`, ASCII only.
- **Envelope from the options**, never from the rows: `sender`, `receiver` (required), `sender_scheme`,
  `receiver_scheme` (upper case; X12: required, e.g. `ZZ`, `01`), X12 `group_sender`/`group_receiver` (GS02/GS03, when
  the partner gives application ids), `test_indicator true`, `acknowledgement true` (asks for CONTRL / TA1),
  `prepared_at` (local time as UNB/ISA carry it: a TIMESTAMP as given, a TIMESTAMPTZ or text in the session
  `TimeZone`; default the transaction start). Ask the user for the partner ids; do not invent them.
- **Control numbers:** EDIFACT uses the invoice number when it fits (1 to 14 characters, no spaces or `+ : ' ?`). X12
  always needs `control_column`. Numbers must never repeat for a partner, and erpl_edi does not remember them: keep
  the sequence in a database file and number only rows that pass the check: `ATTACH 'partner_state.duckdb' AS partner_state;
  CREATE SEQUENCE IF NOT EXISTS partner_state.isa_control;` then `COPY (SELECT *, nextval('partner_state.isa_control') AS ctl
  FROM ready) TO 'out/x12' (FORMAT x12, …, control_column 'ctl')` where `ready` holds the rows whose
  `check_invoice(b, 'x12')` has no error; show the user the rows that fail and their problems first, they are not
  sent. Duplicates in one COPY are `write.envelope`. A re-sent invoice needs a new reference: for EDIFACT name
  `control_column` with a second sequence (`'R' || nextval('partner_state.resend')`), not a suffix on the number
  (UNB 0020 holds 14 characters).
- **Check first:** `check_invoice(b, 'edifact')` / `'x12'`. EN 16931 business rules do not apply; currency, country
  and unit codes do. `buyer_reference` and other fields without a place are `write.not_carried` (leave the column out,
  or `allow_lossy true`). Routing fields (`electronic_address`, `specification_id`) are only `info`.
- **Characters are never replaced:** `€` fails EDIFACT, anything non-ASCII fails X12, line breaks and tabs fail both.
  Repair in the query: `regexp_replace(text, '\s+', ' ', 'g')`, `strip_accents(name)` for X12.
- **X12 units** go through a closed map (C62↔EA, H87↔PC, HUR↔HR, KGM↔KG, …); the `unit` column stays Rec 20. An X12
  line with a quantity or price needs its unit. A non-zero `totals.prepaid` or `rounding` is refused for X12 even with
  `allow_lossy` (TDS01 is read as the amount due): invoice the rest, or use EDIFACT.
- **Sub-lines** (`parent_line_id`) are refused for EDI even with `allow_lossy`; fold them into the parent line.
- **Repeat limits** fail the row with `write.value` on the list: D96A 10 header notes with the terms (D01B 99), 5
  notes per line (D01B 99), 15 allowances per line; X12 100 notes, 25 allowances per line and per invoice; 10 VAT
  rates in both. Only what is written counts (an empty note, an absent party do not).
- Guide: docs/guides/06-edi.md (section "Write EDIFACT and X12"); example: examples/08_billing_to_edi.sql.

## KSeF (Poland)

`COPY (...) TO 'out' (FORMAT ksef, drop [...])` writes one FA(3) file per invoice; `to_ksef(b)` the XML of one row.
Check with `check_invoice(b, 'ksef', drop := [...])`. A field FA(3) has no place for is an error until the user names
it in `drop`; the issuer's annotations (`cash_accounting`, `self_billing`, ...) that nothing decides are written as
"no" and listed as `write.defaulted`: these are tax statements, say so, give no tax advice. Use the erpl-edi-ksef
skill; guide: docs/guides/08-ksef.md (section 5); example: examples/09_billing_to_ksef.sql.

## Converting between formats

`read_invoice` rows have the shape already: `COPY (SELECT * FROM read_invoice('in/*.xml')) TO 'out' (FORMAT xrechnung)`.
Run `check_invoice` on them first. Files from other senders often lack what XRechnung needs (buyer reference, seller
contact) or have values a stricter format rejects.

## Peppol

- **Electronic addresses** must be Peppol participant ids, not email: `{'scheme': '0088', 'id': '<GLN>'}`. The GLN
  check digit is checked. Other options: `{'scheme': '9930', 'id': 'DE…'}` (German VAT), `0204` (Leitweg-ID).
- **References:** a buyer reference or a purchase order reference.
- **Seller and buyer both in Germany:** also a buyer reference, a seller contact and payment means.

## What it is not

`check_invoice` covers the rules portals reject most: mandatory fields, sums, code lists, payment data, Skonto syntax.
It is not the full Schematron. The project's `make oracle` runs the official KoSIT validator and Mustang over every
file it writes from the test corpus, and all are accepted. For legal certainty on a new kind of invoice, point the
user to the KoSIT validator. ZUGFeRD PDFs pass veraPDF (PDF/A-3b) and Mustang in the same run.
