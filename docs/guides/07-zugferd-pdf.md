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

- **Profiles** (`read_invoice` reports them as the PDF names them, in capitals: `EN16931`, `XRECHNUNG`, `EXTENDED`):
  `profile 'en16931'` (the default), `'xrechnung'` (the XML is XRechnung CII, attached as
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

`check_invoice(b, 'zugferd')` is the CII check of the profile plus one rule: a `specification_id` (BT-24) that names
another profile or CIUS is `write.not_carried` (a smaller Factur-X profile such as BASIC only a warning). What only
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
one. The XML attachment, the PDF/A settings and the Factur-X metadata are added by `erpl_edi`, not by the template.
The smallest template that works ([`test/data/assets/minimal.typ`](../../test/data/assets/minimal.typ)):

```text
#let inv = json(bytes(sys.inputs.view))
#set text(font: inv.fonts)
= #inv.title #inv.number
#for line in inv.lines [
  - #line.name: #line.net
]
```

```sql
COPY (SELECT * FROM billing) TO 'out/own' (FORMAT zugferd, template 'test/data/assets/minimal.typ');
```

The template reads the invoice as data, never as markup, so an item named `#import` prints as text. The view holds
what the built-in template shows: labels in the chosen language, dates and amounts written out, empty parts as `none`.
`#set text(font: inv.fonts)` is needed, or Typst uses a font that is not there. The keys are a contract, versioned with
erpl_edi; the built-in template [`invoice.typ`](../../rust/erpl-edi-rs/templates/invoice.typ) uses every one.

| Key | Holds |
|---|---|
| `lang`, `title`, `number`, `doc_title`, `author` | language code; "Rechnung", "Invoice", "Gutschrift" …; the number |
| `fonts` | the font list for `#set text(font: …)` |
| `logo`, `accent` | the logo's path for `image(inv.logo)` (or `none`), the accent colour `#RRGGBB` (or `none`) |
| `sender_line`, `seller`, `buyer`, `delivery`, `contact` | the return line; `{name, lines}` of the parties; contact rows |
| `info` | `[label, value]` rows: number, dates, references (the Leitweg-ID for XRechnung in German) |
| `head`, `lines` | column labels; per line `pos`, `depth` (0, or deeper for sub-lines), `name`, `details`, `acs`, `qty`, `unit`, `price`, `vat`, `net` |
| `allowances`, `vat`, `totals` | document allowances and charges; the VAT breakdown `{title, head, rows}`; total rows |
| `payment`, `notes`, `attachments` | `{title, rows, terms_label, terms}`; `{title, items}` |
| `footer`, `page`, `currency` | `{cols, text}` (your `footer`); the "Seite" / "von" labels; the currency code |

**Limits.** A template is treated as untrusted. It runs in a separate helper process with operating-system limits:
1 GiB of memory, 10 s of CPU, 15 s in all, at most 1000 pages, and no files or network apart from the built-in fonts
and the logo. A template that exceeds a limit or crashes is `write.template` with the cause, and nothing is written.
Templates may have at most 256 KB.

- **macOS** does not enforce the memory limit, so there a template that allocates without end is stopped by the CPU
  and time limits only, after up to 15 s and with as much memory as the system gives it.
- **The helper** (about 27 MB) is written once per version to the per-user cache directory: `~/.cache/erpl_edi`
  (or `$XDG_CACHE_HOME/erpl_edi`), `~/Library/Caches/erpl_edi` on macOS, `%LOCALAPPDATA%\erpl_edi` on Windows. Another
  place is `SET erpl_edi_helper_dir = '…'`; it must be a directory only you can write, and on a file system that
  allows running programs. The helper's hash is checked before every start; older helpers are removed. The same
  helper inspects a PDF before it is sent to an LLM ([guide 10](10-llm-extraction.md)); where it cannot run, no PDF
  is sent.
- **On Windows** the helper's hash is checked before every start; a directory you set must be private to you (its
  access rights are not checked, only that it is no link).
- **Many rows at once:** at most 4 helpers run at a time per process; other rows wait, so a template that hits the
  15 s limit on every row makes a large COPY slow before it fails.
- **DuckDB-Wasm** cannot start processes, so there `template` is refused.

## Rules

| Rule | When |
|---|---|
| `write.value` (location `buyer.name` …) | a character no built-in font has; a logo that is not PNG, JPEG or SVG, is damaged, or an SVG that loads files or URLs |
| `write.limit` | more than 5 000 lines or 20 000 list entries in all; a text field over 64 KB, a word over 1 000 characters, over 2 MB of text in all; a logo over 5 MB or 4096 × 4096 px, an SVG logo that expands to more than 50 000 elements; a PDF over 50 MB; a template over 256 KB |
| `write.template` | an own template failed: time, memory, stack, crash, or the helper cannot run (a directory that is not private, or does not allow running programs) |
| `write.usage` | an option that cannot work: language, accent, a footer over 2000 bytes, an unknown profile |
| `write.not_carried` (location `specification_id`) | the row names another profile or CIUS in BT-24 than the one written; `allow_lossy` makes it a warning |
| everything else | as for `to_cii` (guide 05 and [03](03-errors.md)) |
