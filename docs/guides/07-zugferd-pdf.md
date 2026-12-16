# 07 ZUGFeRD / Factur-X PDFs from SQL

A ZUGFeRD (Factur-X) invoice is a PDF/A-3 that a person can read, with the e-invoice inside it as CII XML. The XML is
the legal invoice; the page shows the same content. `erpl_edi` writes both from one row: the XML is exactly what
`to_cii` writes for the chosen profile (guide [05](05-writing-invoices.md)), with the same checks, and the page is
rendered from the completed invoice, so computed totals and defaults appear on it. A runnable version of this page is
[`examples/07_billing_to_zugferd.sql`](../../examples/07_billing_to_zugferd.sql).

| You want | Use |
|---|---|
| one PDF per invoice | `COPY (…) TO 'dir' (FORMAT zugferd)` |
| one PDF as a BLOB, e.g. to attach to an e-mail | `to_zugferd_pdf(invoice)` |
| what is wrong, before writing | `check_invoice(invoice, 'zugferd')` |

## 1. A billing table

The rows are shaped as in guide 05: columns named like `erpl_edi_model()`.

```sql
CREATE TABLE billing AS SELECT * FROM (VALUES ('RE-2026-0201'), ('RE-2026-0202')) t(number)
CROSS JOIN LATERAL (SELECT
  DATE '2026-12-15' AS issue_date, DATE '2027-01-14' AS due_date, 'EUR' AS currency,
  '04011000-12345-34' AS buyer_reference,
  {'name': 'Muster Pumpen GmbH', 'vat_id': 'DE123456789',
   'address': {'lines': ['Industriestraße 5'], 'postcode': '10115', 'city': 'Berlin', 'country': 'DE'},
   'contact': {'name': 'Erika Muster', 'phone': '+49 30 1234567', 'email': 'rechnung@muster-pumpen.example'},
   'electronic_address': {'scheme': 'EM', 'id': 'rechnung@muster-pumpen.example'}} AS seller,
  {'name': 'Stadtwerke Musterstadt', 'address': {'postcode': '20095', 'city': 'Hamburg', 'country': 'DE'},
   'electronic_address': {'scheme': 'EM', 'id': 'eingang@stadtwerke.example'}} AS buyer,
  {'means_code': '58', 'accounts': [{'iban': 'DE02120300000000202051'}]} AS payment,
  [{'id': '1', 'quantity': 4, 'unit': 'H87', 'price': {'net': 249.00}, 'vat': {'category': 'S', 'rate': 19},
    'item': {'name': 'Kreiselpumpe KP-40'}},
   {'id': '2', 'quantity': 1, 'unit': 'H87', 'price': {'net': 39.90}, 'vat': {'category': 'S', 'rate': 7},
    'item': {'name': 'Fachbuch Pumpen'}}] AS lines);
```

## 2. Write the PDFs

```sql
COPY (SELECT * FROM billing) TO 'out/zugferd' (FORMAT zugferd, logo 'test/data/assets/logo.png',
                                               footer 'Muster Pumpen GmbH · Amtsgericht Berlin HRB 12345');
```

The reader reads them back as the invoices they were written from:

```sql
SELECT parse_filename(filename) AS file, status, format, profile, number, totals.payable
FROM read_invoice('out/zugferd/*.pdf') ORDER BY number;
```

- **Profiles:** `profile 'en16931'` (the default), `'xrechnung'` (the XML is XRechnung CII, attached as
  `xrechnung.xml`; the Leitweg-ID is required), `'extended'` (Factur-X EXTENDED: sub-lines and other parties).
  MINIMUM and BASIC WL are not invoices in Germany and are not offered.
- **The page:** a DIN 5008 letter with the address window, invoice number, dates and references, the lines (sub-lines
  indented), allowances and charges, the VAT breakdown, the totals and the payment details with the IBAN.
  `language 'de'` (default), `'en'` or `'fr'` sets the labels and how dates and amounts are written.
- **Your look:** `logo '<path>'` (PNG, JPEG or SVG; at most 5 MB and 4096 × 4096 px) or `logo_column 'col'` with each
  invoice's logo as BLOB, `accent '#1F4E79'` for rules and totals, `footer '…'` for a line of your own.
- **Fonts** are built in (Noto Sans with Arabic, Chinese/Japanese/Korean and emoji). A character none of them has,
  such as Hebrew, is `write.value` naming the field and the code point (`U+05D0`); nothing is written.
- **Target, names, existing files, all or nothing:** as for the XML formats (guide 05, section 3), with `.pdf`:
  a directory, or one file ending in `.pdf` for exactly one invoice.
- **The same row gives the same bytes.** The PDF's dates come from the issue date and its id from the XML, so a
  rerun does not change a file.

## 3. One PDF as a BLOB

```sql
SELECT number, octet_length(to_zugferd_pdf(b, language := 'en')) > 0 AS rendered FROM billing b;
```

`to_zugferd_pdf(invoice, profile, language, logo, accent, footer, template, allow_lossy)` takes the options as named
arguments; `logo` is a BLOB (`(SELECT content FROM read_blob('logo.png'))`). Like `to_cii`, a problem fails the query
with the messages of COPY.

## 4. Check first

`check_invoice(b, 'zugferd')` is `check_invoice(b, 'cii')` for the profile: the PDF adds no rule of its own. What only
rendering finds (a character no font has, a logo, a template) is reported when the PDF is written.

```sql
-- without the Leitweg-ID, the XRechnung profile cannot be written; each invoice says so
SELECT number, p.location, p.message
FROM (SELECT * REPLACE (NULL AS buyer_reference) FROM billing) b,
     unnest(check_invoice(b, 'zugferd', profile := 'xrechnung')) AS u(p)
WHERE p.severity = 'error';
```

## 5. Your own template

`template 'invoice.typ'` renders the page with your own [Typst](https://typst.app) template instead of the built-in
one. The template reads the invoice as data, `json(bytes(sys.inputs.view))`, never as markup, so an item named
`#import` prints as text. The view holds what the built-in template shows, with labels in the chosen language and
dates and amounts already written out; start from the built-in template,
[`rust/erpl-edi-rs/templates/invoice.typ`](../../rust/erpl-edi-rs/templates/invoice.typ). The XML attachment, the PDF/A settings and the Factur-X metadata are added by `erpl_edi`,
not by the template.

A template is treated as untrusted. It runs in a separate helper process, written once to `~/.cache/erpl_edi/`, with
operating-system limits: 1 GiB of memory, 10 s of CPU, 15 s in all, no files or network apart from the built-in fonts.
A template that exceeds a limit or crashes is `write.template` with the cause, and nothing is written. Templates may
have at most 256 KB. DuckDB-Wasm cannot start processes, so there `template` is refused.

## Rules

| Rule | When |
|---|---|
| `write.value` (location `buyer.name` …) | a character no built-in font has; a logo that is not PNG, JPEG or SVG, is damaged, or an SVG that loads files or URLs |
| `write.limit` | more than 5 000 lines, a logo over 5 MB or 4096 × 4096 px, a PDF over 50 MB, a template over 256 KB |
| `write.template` | an own template failed: time, memory, stack, crash, or the helper cannot run |
| everything else | as for `to_cii` (guide 05 and [03](03-errors.md)) |
