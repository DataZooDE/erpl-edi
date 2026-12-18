# 04 Invoices into SAP as INVOIC02 IDocs

Incoming e-invoices go into SAP through inbound invoice processing (Logistics Invoice Verification)
as INVOIC02 IDocs. `erpl_edi` maps the invoices; the separate
[`erpl_idoc`](https://github.com/DataZooDE/erpl-idoc) extension encodes the segments, numbers them,
validates them and writes the file. erpl_edi does not depend on erpl_idoc: the IDoc macros exist
without it and say so when it is missing.

This guide uses the committed sample invoices and the committed INVOIC02 definition in
`test/data/committed/idoc`. That definition is **docs-derived, release 750, unconfirmed against a
live S/4**. For production, read your own system's with erpl_idoc's `sap_idoc_dictionary` and
`sap_idoc_structure`.

## 1. What will be written

`invoice_to_invoic02_fields` shows every segment field the mapping will write, before anything is
encoded. It needs no erpl_idoc, so it is the place to review a mapping:

```sql
CREATE TABLE inv AS FROM read_invoice(['test/data/committed/kosit/standard/01.01a-INVOICE_uncefact.xml',
                                       'test/data/committed/kosit/standard/01.02a-INVOICE_ubl.xml',
                                       'test/data/committed/akretion/pdf/invoice_EN16931.pdf']);

SELECT number, segnam, qualifier, seg_index, field_name, value
FROM invoice_to_invoic02_fields('inv')
WHERE number = 'F20260023' AND segnam IN ('E1EDK01', 'E1EDKA1', 'E1EDK02', 'E1EDK03')
ORDER BY segnam, qualifier, field_name;
```

| Segment | From the invoice |
|---|---|
| E1EDK01 | currency, document type (BSART), number |
| E1EDKA1 | seller and buyer: partner role, vendor / company-code partner number (mapped), name, street, city, postcode, country |
| E1EDK02 | invoice number and date; the purchase order reference |
| E1EDK03 | issue date (012); the baseline date for payment (024) when the terms can be written |
| E1EDK04 | one per VAT breakdown row: rate, tax amount, tax code |
| E1EDK18 | payment terms: up to two cash discounts (001, 002) and the net days (003), see [Payment terms](#payment-terms) |
| E1EDP01 | one per line: position, quantity, unit, net amount, net price |
| E1EDP02, E1EDP04, E1EDP19, E1EDP26 | per line: PO number and item (by the vendor's PO item rule), the delivery note (QUALF 016: the line's despatch advice reference, else the invoice's), VAT rate, seller and buyer item ids with the name, the GTIN (003, scheme 0160 only), net amount |
| E1EDS01 | totals: tax, net, gross |

Dates show as `YYYY-MM-DD` here; they are written as `YYYYMMDD`. Amounts are written as they are, without
rounding. A value too long for its field is never cut: the invoice is rejected (step 3).

With the segment tree (`structure := ...`), every row also has the record it will be: `segnum` (the record's SEGNUM
in its IDoc), `psgnum` (its parent's, 0 at the top) and, for a rejection, `severity` `error`. A rejected invoice is
numbered too, so a problem can be found in the records it would have had. Without the tree both stay NULL, and the
macro still needs no erpl_idoc:

```sql
SELECT segnum, psgnum, segnam, qualifier, field_name, value
FROM invoice_to_invoic02_fields('inv', structure := 'test/data/committed/idoc/invoic02.structure.csv')
WHERE number = 'F20260023' AND segnum <= 3
ORDER BY segnum, field_name;
```

Not transferred, because SAP's documented invoice inbound does not read it or this mapping does not write it:

| Content | What happens |
|---|---|
| allowances and charges on the whole invoice, another payee, prepaid, rounding or otherwise unexplained amounts due, negative amounts, values the reader warned about, payment terms that cannot be written, collection by the seller | a rejection until you accept it (["What INVOIC02 cannot carry"](#what-invoic02-cannot-carry)) |
| bank accounts (IBAN), notes, attachments, delivery details, references other than the purchase order and the delivery note, preceding invoices, parties in other roles, the VAT total in a second currency, other item ids, sub-lines | left out without a rejection, and listed by `invoice_to_invoic02_omitted` ([what the IDoc leaves out](#what-the-idoc-leaves-out)) |

SAP pays to the bank account of its vendor master, never to the one on the invoice: a changed account on an invoice
is a classic fraud pattern, so compare the listed accounts with the master before you pay.

### Payment terms

SAP counts the payment terms from the baseline date. The IDoc carries the issue date as baseline date (E1EDK03 024)
and the days up to the due date (BT-9) as net days (E1EDK18 003). Cash discounts are written only from the
structured form of XRechnung (one `#SKONTO#TAGE=7#PROZENT=2.00#` per line; `PROZENT=0.00` gives the net days when
the invoice has no due date), up to two, in order of their days. KoSIT 01.10a: 2 % in 7 days, 1 % in 14, net 30.

```sql
SELECT segnam, qualifier, field_name, value FROM invoice_to_invoic02_fields(
    '(FROM read_invoice(''test/data/committed/kosit/standard/01.10a-INVOICE_ubl.xml''))')
WHERE segnam = 'E1EDK18' OR qualifier = '024' ORDER BY ALL;
```

Without values in E1EDK18, SAP takes the vendor's terms. So terms that cannot be written are rejections
(`not_carried`): terms only as text and no due date (`payment_terms`), a discount only in text, with a basis amount
of its own, a third one or one that ends after the due date (`cash_discount`), and a due date on or before the issue
date (`due_date`: SAP may read 0 days as no terms). If you always pay by the vendor's terms in SAP, say so once:

```sql
CREATE TABLE vendor_terms (kind VARCHAR, source VARCHAR, target VARCHAR);
INSERT INTO vendor_terms VALUES
  ('date_qualifier', 'baseline_date', ''), ('payment_term_qualifier', 'discount_1', ''),
  ('payment_term_qualifier', 'discount_2', ''), ('payment_term_qualifier', 'net', ''),
  ('not_carried', 'payment_terms', 'accept'), ('not_carried', 'cash_discount', 'accept'),
  ('not_carried', 'due_date', 'accept');
```

A direct debit or card payment (payment means 48, 49, 54, 55, 59) is a rejection too (`seller_collects`): the
seller collects the amount, and SAP would pay it a second time. Credit notes (CRME) are not rejected for their
payment terms or means.

## 2. The mapping table

Every qualifier and code conversion is a row of a table, never part of the macro. The shipped rows are
`invoic02_default_mapping()`; the `note` column says, row by row, whether the code is documented
for inbound invoices, only a fixed value of its domain, or a choice:

```sql
SELECT kind, source, target, note FROM invoic02_default_mapping() ORDER BY kind, source;
```

**Your table holds only your own rows.** It lies over the shipped one: a row of yours replaces the shipped row
with the same `kind` and `source`, and everything else stays as shipped, also after an upgrade.

Rules:
- a row maps `(kind, source)` to `target`; the columns `kind`, `source` and `target` are required, others are ignored;
- a `source` of `*` is the fallback for any value. An exact row always wins over a fallback, also a shipped exact
  row over your fallback: `('unit', '*', 'EA')` leaves the shipped `C62` → `PCE` alone, so add a `C62` row to change it;
- a `target` of `*` passes the value through (not for `vendor` and `buyer_partner`);
- an empty `target` means "do not write": the field stays blank, or a qualified segment is left out. For `vendor`
  and `buyer_partner` it means "not filled in yet" and rejects;
- a value with no row and no fallback rejects the invoice with the reason;
- a broken table stops the query and names the row: an unknown `kind` or `source`, a NULL target, two rows for one
  `(kind, source)`, two sources with the same qualifier, an unknown `direction`
  ([Writing and reading back](#writing-and-reading-back-the-direction-column)).

The mapping can be a table, a view, a `.csv` file (an empty cell is an empty target) or a query in parentheses.
Several company codes: keep one mapping per company code and make one call for each.

No shipped row knows your partners, so without your table every invoice is rejected. What to add:

| kind | source | target |
|---|---|---|
| `vendor` | a seller identifier as `<scheme>:<id>`: `VAT:<VAT id>`, `<scheme>:<legal id>` (`LEGAL:` without a scheme), `<scheme>:<id>` for further ids such as a GLN `0088:…` (`ID:` without a scheme), `TAX:<tax number>`; tried in that order | the SAP vendor number for E1EDKA1-PARTN of the invoicing party (RS) |
| `buyer_partner` | the same for the buyer, or `*` | the partner number for the bill-to party (RE), from which SAP finds the company code |
| `unit` | a UN/ECE Rec 20 unit (`C62`, `H87`, `XPP`, …) | the SAP ISO unit code; only C62 and H87 have defaults (PCE) |
| `po_number` | `<vendor>\|<quoted order reference>`, tried as vendor\|ref, `*`\|ref, vendor\|`*`, `*`\|`*` | your SAP PO number for E1EDK02 (QUALF 001) and E1EDP02-BELNR, or `*` to keep the reference when this vendor quotes your own PO numbers |
| `tax_code` | `<VAT category>/<rate>`: `S/19`, `E/0`, `O/` (no rate) | your tax code. With VAT the shipped row leaves it empty, so SAP derives it from the rate. At 0% the rate does not say which case it is (reverse charge `AE`, exempt `E`, zero-rated `Z`, intra-community `K`, export `G`), so each needs a row; an empty target leaves it to SAP |
| `po_item_rule` | the SAP vendor number, or `*` | a comma-separated rule list for the line's order reference (E1EDP02-ZEILE), tried in order: `as_is` (1-6 digits), `po_dot_item` (`<PO>.<item>`: PO number before the last dot, item after it), `lookup` (a `po_item` row for the reference) |

The raw seller id is never sent as the vendor number: no row is a rejection.

```sql
CREATE TABLE my_map (kind VARCHAR, source VARCHAR, target VARCHAR, note VARCHAR);
INSERT INTO my_map (kind, source, target, note) VALUES
  ('vendor', '0088:587451236587', '0000100042', 'akretion, by GLN'),
  ('vendor', 'VAT:DE 123456789', '0000100001', 'KoSIT 01.01a seller'),
  ('vendor', 'VAT:DE123456789', '0000100002', 'KoSIT 01.02a seller'),
  ('buyer_partner', '*', '1000', 'one company code receives every invoice'),
  ('unit', 'XPP', 'PCE', 'we book XPP as piece'),
  ('po_item_rule', '0000100001', 'as_is,po_dot_item', 'this vendor writes <PO>.<item>'),
  ('po_number', '0000100042|*', '*', 'akretion quotes our PO numbers'),
  ('po_number', '0000100001|*', '*', 'the KoSIT 01.01a seller quotes our PO numbers'),
  ('po_number', '0000100002|Dummywert', '4500000123', 'their reference for our PO 4500000123'),
  ('tax_code', 'E/0', 'V0', 'exempt'),
  ('tax_code', 'K/0', 'VE', 'intra-community supply'),
  -- the samples name another payee and one has charges on the whole invoice: see "What INVOIC02 cannot carry"
  ('not_carried', 'allowance_charge', 'accept', 'the clerk books the charges'),
  ('not_carried', 'payee', 'accept', 'the clerk sets the payee'),
  -- 01.02a gives its terms only as text: we pay by the vendor's terms in SAP (see Payment terms)
  ('not_carried', 'payment_terms', 'accept', 'vendor terms');

SELECT number, segnam, qualifier, field_name, value FROM invoice_to_invoic02_fields('inv', mapping := 'my_map')
WHERE field_name IN ('PARTN', 'MENEE', 'BELNR', 'ZEILE') AND segnam <> 'E1EDK01'
ORDER BY number, segnam, qualifier, field_name;
```

The PO number in E1EDP02-BELNR (and E1EDK02, QUALF 001) is the reference the sender quotes. In E1EDP02 that
is the order the line names itself (`lines[].purchase_order_reference`, collective invoices), else the header's
order reference, else the `<PO>` part that `po_dot_item` takes from a `<PO>.<item>` line reference. It is
written only through a `po_number` row, so a supplier's own or foreign reference never arrives in SAP as a
PO number. KoSIT 01.02a and 01.10a quote `Dummywert`; the row above makes it PO `4500000123`. 01.10a has no
order line reference, so E1EDP02 carries the PO with an empty item (ZEILE): SAP has to find the item.

The delivery note goes into a second E1EDP02 (QUALF 016, BELNR): the line's despatch advice reference, else the
invoice's (BT-16). SAP's documented inbound uses it to find the goods receipt and, when the IDoc names no PO item,
the item: by the EAN in E1EDP19 003 (a GTIN), else by the vendor's material number in 002 (the seller's item id).
SAP requires the delivery note to exist only once for the vendor and each material, EAN or vendor material only
once in it; otherwise the IDoc fails in SAP. SAP's domain text for 016 is "Number of Preceding Document"; its
invoice documentation reads it as the delivery note.

KoSIT 01.01a refers to order line `6171175.1` and has no PO number in its header. With `po_dot_item` it
becomes PO `6171175` (kept by the `0000100001|*` row), item `1`. An order line reference that no rule turns into an item is a rejection:
the line has to be matched against the purchase order's items by material and quantity, which needs reads
from SAP. erpl_edi does not do that; it belongs to the runtime that talks to SAP.

If the line references an item of one PO, but the line itself (or else the header) names another PO, the invoice is
rejected (`invoice.po_conflict`): a PO is never combined with an item of another.

A gap is a rejection, never a guessed code. `code`, `kind` and `source` say which row to add:

```sql
DELETE FROM my_map WHERE kind = 'unit' AND source = 'XPP';
SELECT code, kind, source, count(DISTINCT document_key) AS invoices, any_value(rejection) AS reason
FROM invoice_to_invoic02_fields('inv', mapping := 'my_map')
WHERE rejection IS NOT NULL GROUP BY ALL ORDER BY ALL;
INSERT INTO my_map (kind, source, target, note) VALUES ('unit', 'XPP', 'PCE', 'we book XPP as piece');
```

### What INVOIC02 cannot carry

SAP documents which fields its invoice inbound reads. Some content of an e-invoice has no place there, and
an IDoc without it would look complete and post wrongly. Each kind is therefore a rejection until you
accept it with a `not_carried` row:

| source | When | What SAP would do without it |
|---|---|---|
| `allowance_charge` | an allowance or charge on the whole invoice (freight, discount) | the items do not add up to the net total |
| `payee` | a payee other than the seller, as with factoring | pay the vendor, not the payee |
| `prepaid` | a prepaid amount | post and pay the gross amount |
| `rounding` | a rounding amount | the amount due differs from the gross amount |
| `payable` | an amount due that gross, prepaid and rounding do not explain (third-party payments) | pay the gross amount |
| `reader_warning` | `read_invoice` warned: a value it could not take over or had to round, a damaged PDF, a doubtful encoding | post without that value, or with a doubtful one |
| `negative_amount` | a negative gross or line amount | undocumented; a credit belongs in a credit memo (381) |
| `payment_terms` | payment terms as text, without a due date | pay by the vendor's terms |
| `cash_discount` | a cash discount that cannot be written (see [Payment terms](#payment-terms)) | pay without the discount |
| `due_date` | a due date on or before the issue date | possibly pay by the vendor's terms; `accept` writes 0 days |
| `seller_collects` | direct debit or card payment | pay what the seller collects itself |

```sql
SELECT DISTINCT number, rejection FROM invoice_to_invoic02_fields('inv')
WHERE rejection LIKE '%not_carried%' ORDER BY ALL;
```

- `reject` is the default. `accept` sends the IDoc without this content, so set it only when someone or
  something handles it outside the IDoc. Any other target also rejects.
- Always rejected, whatever the mapping says: an invoice without lines, whose lines do not add up to its line
  total, or without a number, issue date, document type, currency, seller, buyer, net or gross total or amount due.

A price per several units is written: KoSIT 03.05a's 386.52 per 366 days becomes VPREI `386.52`, PEINH `366`.

### What the IDoc leaves out

`invoice_to_invoic02_omitted` lists, per invoice and line, what the invoice says and the IDoc does not: the
content of the second table above, and every `not_carried` kind you accept. Give it to whoever handles that
content, or keep it with the posting:

```sql
SELECT number, line, kind, content
FROM invoice_to_invoic02_omitted('(FROM read_invoice(''test/data/committed/kosit/standard/01.10a-INVOICE_ubl.xml''))')
ORDER BY ALL;
```

### Writing and reading back: the direction column

The same mapping table also serves the other direction: reading INVOIC02 IDocs that SAP writes (SD billing output)
back into invoices. An optional `direction` column says which way a row is used:

| direction | Used when |
|---|---|
| `both` | writing an IDoc and reading one |
| `out` | only writing (invoice → INVOIC02) |
| `in` | only reading (INVOIC02 → invoice) |

A row **without a direction** (no column, NULL or empty) takes the direction of the shipped row with the same
`kind` and `source`, and is `out` when there is none. So every table written before the column existed means what it
meant: your `('unit', 'XPP', 'PCE')` above is written only. A row you also want read back says `in` or `both`.

`direction` is the last column of `invoic02_default_mapping()`: `(kind, source, target, note, direction)`. A full copy
of it (`CREATE TABLE m AS FROM invoic02_default_mapping()`) has five columns, so an `INSERT` of four values names
them: `INSERT INTO m (kind, source, target, note) VALUES …` (DuckDB refuses four positional values for five columns).

Most shipped rows are `both`. These are not:

```sql
SELECT kind, source, target, direction FROM invoic02_default_mapping()
WHERE direction <> 'both' AND kind <> 'not_carried' ORDER BY ALL;
```

- `in`: what SD billing writes and the invoice inbound does not read: the dates 026 (billing date), 028 (due date)
  and 001 (delivery date), the sales order (002) and delivery note (012) references, the partners LF and AG (the
  seller and buyer when RS or RE is missing) and WE (deliver-to), the line's delivery note 012 and the net value 005.
  Their codes are fixed values of SAP's domains, not documented for the invoice inbound.
- `out`: every `not_carried` row (they only decide what is written), the tax code fallback, and `C62` → `PCE`, so
  that `PCE` reads back as one unit, `H87`.

Each direction has its own key, and your row replaces a shipped row only on the sides both rows have, by that side's
key:
- **writing:** one row per `kind` and `source`, as above;
- **reading:** one row per SAP code, that is per `kind` and `target`. The read-only kinds below are keyed by the SAP
  code in `source`.

An `in` row never removes a row that is written, and an `out` row never removes one that is read. `('unit', 'H87',
'ST', 'in')` adds "ST is H87" to the reading and leaves the writing of `H87` as `PCE` alone:

```sql
CREATE TABLE sd_map (kind VARCHAR, source VARCHAR, target VARCHAR, note VARCHAR, direction VARCHAR);
INSERT INTO sd_map VALUES
  ('unit', 'H87', 'ST', 'our SD bills pieces as ST', 'in'),
  ('partner_role', 'buyer', 'AG', 'the sold-to party is the buyer', 'in'),
  ('partner_role', 'buyer_alt', 'RE', 'the bill-to party only when there is no AG', 'in'),
  ('condition', 'ZFHF', 'charge:FC', 'freight', NULL),
  ('condition', 'ZFR1', 'charge:FC', 'freight, second condition type', NULL),
  ('text_id', '0001', '*', 'header text: a note without a subject', NULL),
  ('payment_means', '*', '58', 'SEPA credit transfer to the accounts in E1EDK28', NULL);

-- none of these rows is written: the IDoc fields are the same with them as without (rejection texts aside,
-- which name the mapping)
SELECT count(*) AS differences FROM (
  SELECT * EXCLUDE (rejection) FROM invoice_to_invoic02_fields('inv', mapping := 'my_map')
  EXCEPT SELECT * EXCLUDE (rejection) FROM invoice_to_invoic02_fields('inv', mapping := '(FROM my_map UNION ALL BY NAME FROM sd_map)'));
```

Kinds that are only read (their rows are `in`; without a direction they are `in`, and `out` or `both` stops the query):

| kind | source | target |
|---|---|---|
| `condition` | an SD condition type in E1EDK05 (KSCHL) | `charge:<UNCL 7161 code>`, `allowance:<UNCL 5189 code>`, or `skip` for a subtotal. Several condition types may share one code |
| `text_id` | a text ID in E1EDKT1 (TDID) | a UNCL 4451 subject code, or `*` for a note without one. Texts are internal by default: only text IDs with a row are read |
| `payment_means` | `*` | the UNCL 4461 payment means code for the bank accounts of E1EDK28 (`58` SEPA credit transfer, `30` credit transfer) |

**One code, one meaning.** Reading needs each SAP code to mean one thing:
- For a qualifier, a partner role or a document type, two rows that are read with one code stop the reading query
  with `mapping.ambiguous`, naming the mapping and both rows:
  `mapping sd_map: partner_role 'AG' inverts to buyer and buyer_alt; mark one of them 'out' [mapping.ambiguous]`.
  Writing does not check it: many document types may be written as `INVO`, but `INVO` reads back as one.
- For a unit, a tax code or a PO number, the one code is ambiguous, not the table: it is read as NULL with a
  `mapping.ambiguous` warning, `mapping sd_map: unit 'PCE' inverts to C62 and H87; mark one of them 'out'`.
- Partner rows (`vendor`, `buyer_partner`) of one partner number all apply: each gives the partner one identifier
  (`VAT:` its VAT id, `TAX:` its tax number, `LEGAL:` its legal id, any other scheme an id). Two that fill one of the
  first three are `mapping.ambiguous`. A `*` row cannot be read back.
- A `condition` or `text_id` read two ways (two rows for one KSCHL or TDID) stops the query with `mapping.ambiguous`.

**One table per flow.** Invoices you receive (the invoice inbound: your vendors, your input tax codes) and invoices
SAP sends (SD billing: your customers, your output tax codes) are two different mappings. Keep two tables and pass
each to the calls of its flow. The `direction` column is for codes that differ by direction (C62 and H87 are both
written as PCE, PCE is read as H87) and for reading back what you wrote, not for holding both flows in one table.

## 3. Only what may be booked

**No rejections means an invoice can be encoded, not that it is approved.** The IDoc macros do not check for
duplicates, VAT arithmetic or the schema, and neither does `skip_rejected`. Convert only what passed the pre-booking
checks of [guide 01, section 6](01-reading-an-inbox.md), and keep the rest with its reasons:

```sql
CREATE TABLE checked AS
WITH findings AS (
    SELECT filename, count(*) AS violations
    FROM validate_document(['test/data/committed/kosit/standard/01.01a-INVOICE_uncefact.xml',
                            'test/data/committed/kosit/standard/01.02a-INVOICE_ubl.xml',
                            'test/data/committed/akretion/pdf/invoice_EN16931.pdf'])
    WHERE severity = 'error' GROUP BY filename
)
SELECT inv.*,
       coalesce(violations, 0) = 0 AS valid,
       abs(totals.tax_exclusive + totals.tax - totals.tax_inclusive) <= 0.01 AS vat_adds_up,
       count(*) OVER (PARTITION BY coalesce(seller.vat_id, seller.name), number, currency) = 1 AS unique_in_batch
FROM inv LEFT JOIN findings USING (filename);

-- in a real run, also leave out what you have posted before (seller, number, currency)
CREATE VIEW approved AS FROM checked WHERE valid AND vat_adds_up AND unique_in_batch;
SELECT count(*) AS approved FROM approved;
```

## 4. Records, validation and the file

With erpl_idoc loaded: check the rejections, build the records, validate them and write the file a
Unicode file port reads. [`examples/13_invoices_to_idoc_file.sql`](../../examples/13_invoices_to_idoc_file.sql) runs
this section end to end and reads the file back.

```sql
INSTALL erpl_idoc FROM community; LOAD erpl_idoc;
SET VARIABLE run_at = TIMESTAMP '2026-12-11 09:30:00';

-- no rows: every approved invoice encodes
SELECT * FROM invoice_to_invoic02_rejections('approved', 'test/data/committed/idoc/invoic02.dict.csv', mapping := 'my_map');

-- sender = the partner profile SAP knows (WE20), receiver = your SAP system, ports as in WE21
CREATE TABLE recs AS FROM invoice_to_invoic02('approved', 'test/data/committed/idoc/invoic02.dict.csv',
    'test/data/committed/idoc/invoic02.structure.csv', mapping := 'my_map',
    control := {mandt: '001', sndpor: 'EINVOICE', sndprt: 'LS', sndprn: 'EINVOICE',
                rcvpor: 'SAPS4H', rcvprt: 'LS', rcvprn: 'S4HCLNT100', credat: DATE '2026-12-11'});

-- no rows: sound against the type's syntax and the dictionary
SELECT * FROM sap_idoc_validate('recs', 'test/data/committed/idoc/invoic02.structure.csv',
                                'test/data/committed/idoc/invoic02.dict.csv');

COPY (SELECT raw_record FROM recs ORDER BY document_key, record_index)
  TO 'invoices.idoc' (FORMAT sap_idoc, framing 'lf', dict 'test/data/committed/idoc/invoic02.dict.csv');

-- which invoice went into which IDoc: keep this with the run
SELECT DISTINCT document_key, filename, document_index, number FROM recs ORDER BY document_key;
```

- **Control record.** `control` sets `EDI_DC40` fields by name, in upper or lower case (`MANDT` or `mandt`). `direct` defaults to `'2'` (inbound),
  `mestyp` to `INVOIC`. The macro sets `idoctyp` (`INVOIC02`) and `arckey` (the invoice number, to find
  the IDoc in SAP later). DOCNUM stays empty: SAP numbers an inbound IDoc. An unknown field name stops
  the query.
- **Rejections.** By default `invoice_to_invoic02` fails when any invoice is rejected and names
  `invoice_to_invoic02_rejections`. `skip_rejected := true` leaves the rejected invoices out (only
  them). Keep those in a review queue and route them by `code`: `mapping.*` is yours to fix (add the row,
  run again), `invoice.incomplete` and `invoice.lines_total` go back to the supplier, `invoice.not_carried`
  needs a decision. [Every code](03-errors.md#rejections-an-invoice-that-cannot-become-an-idoc).
- **Every invoice is accounted for.** Each input row ends either in `recs` or in the rejections, with its
  `filename`, `document_index` and `number`. `document_key` numbers the invoices of one call: use it
  within a run, not across runs.
- **Batches, not single calls.** Planning costs a few seconds per call, the data little: 10,000 invoices with
  10,000 vendor rows take about ten seconds and 5 GB. Convert a night's invoices in one call.
- **Names are SQL.** `invoices`, `mapping`, `dict` and `structure` take a table or view name, a file, or a
  query in parentheses, which runs with your connection's rights. Never fill them from untrusted input. Any name
  works except those that start with `__erpl_edi_`, which the macros use inside.
- **Where a problem is.** A rejection names its record: `location` in `invoice_to_invoic02_rejections` is
  `segnum 3 E1EDKA1+RS NAME1` (the SEGNUM, the segment, `+` and the qualifier, the field) when you pass
  `structure := ...`, else `E1EDKA1+RS NAME1`. The error of `invoice_to_invoic02` carries it as well:
  `invoice(s) rejected, e.g. 123456XX at segnum 3 E1EDKA1+RS NAME1: ...`.
- **Without erpl_idoc** the record macros fail with
  `invoice_to_invoic02 needs the erpl_idoc extension: INSTALL erpl_idoc FROM community; LOAD erpl_idoc;`. They
  encode with erpl_idoc v2026.12.18 or later; an older one stops the query with
  `invoice_to_invoic02 needs erpl_idoc >= v2026.12.18 (loaded: v2026.12.15)`.

### Reviewed or edited fields back into records

`invoice_to_invoic02` is `invoic02_fields_to_records` over the fields of the invoices without a rejection. Call it
yourself to write fields you have reviewed or changed: the rows of `invoice_to_invoic02_fields`, or those of
`invoic02_to_invoice_fields` (an IDoc read from SAP). It needs `document_key`, `segnam`, `field_name` and `value`;
`filename`, `number` (written to ARCKEY) and `document_index` are kept when given. The records are numbered by
`segnum` and `psgnum` when every row of an IDoc has them, else in the order of the segment tree from `qualifier`,
`seg_index` and `parent_index`. Other columns are ignored, and so are the control record's rows (`EDI_DC40`): the
control record comes from `control`, as for `invoice_to_invoic02`.

```sql
CREATE TABLE reviewed AS
FROM invoice_to_invoic02_fields('approved', mapping := 'my_map',
                                structure := 'test/data/committed/idoc/invoic02.structure.csv');

-- an edit: the buyer's name as SAP's company-code master has it
UPDATE reviewed SET value = 'Kunden AG' WHERE segnam = 'E1EDKA1' AND qualifier = 'RE' AND field_name = 'NAME1';

CREATE TABLE recs2 AS FROM invoic02_fields_to_records('reviewed', 'test/data/committed/idoc/invoic02.dict.csv',
    'test/data/committed/idoc/invoic02.structure.csv',
    control := {mandt: '001', sndpor: 'EINVOICE', sndprt: 'LS', sndprn: 'EINVOICE',
                rcvpor: 'SAPS4H', rcvprt: 'LS', rcvprn: 'S4HCLNT100', credat: DATE '2026-12-11'});

-- no rows: sound against the type's syntax and the dictionary
SELECT * FROM sap_idoc_validate('recs2', 'test/data/committed/idoc/invoic02.structure.csv',
                                'test/data/committed/idoc/invoic02.dict.csv');

-- the edited name is in the buyer's record
SELECT number, record_index, rtrim(substr(CAST(raw_record AS VARCHAR), 64, 48)) AS sdata
FROM recs2 WHERE CAST(raw_record AS VARCHAR) LIKE 'E1EDKA1%' AND substr(CAST(raw_record AS VARCHAR), 64, 3) = 'RE '
ORDER BY number;
```

A row with a `rejection`, a value its field cannot hold, a field given twice or a segment the tree does not have
(without a `segnum`) stops the query and names the record:
`invoic02_fields_to_records: 1 problem(s), e.g. in.xml IDoc 1 segnum 3 E1EDKA1+RS NAME1: sap_idoc_encode_segment: E1EDKA1-NAME1: '...' is 40 characters, the field holds 35`.
A row whose `field_name` is NULL is a segment the dictionary does not know (`invoic02_to_invoice_fields` keeps a Z
segment that way): its `value` is written back as the record's data, as it was read.

## 5. Before the first real posting

The INVOIC02 definition here is transcribed from documentation, and some qualifiers are only
fixed values of their domain (see the `note` column and the
[design note on the mapping](../adr/0003-invoic02-mapping-macros.md), which lists which qualifiers are documented and
which are assumptions). On the target system, check:
- the dictionary and segment tree (`sap_idoc_dictionary`, `sap_idoc_structure`) against the committed ones;
- which partner role identifies the vendor (RS or LF) and that SAP finds the company code from RE's PARTN;
- that SAP's ISO unit codes are the targets of your `unit` rows (T006/T006I);
- the tax code: empty by default, so SAP must derive it from the rate, or map `tax_code` rows;
- that SAP takes the baseline date and E1EDK18 days as sent, and what it does with 0 net days;
- the partner profile (WE20) and port (WE21) for the sender in `control`.

## 6. From SAP: INVOIC02 IDocs back into invoices

SAP's SD billing writes the invoices it sends as INVOIC02 IDocs. `invoic02_to_invoice` reads them into the same
columns as `read_invoice`, so `check_invoice`, the writers (`COPY … (FORMAT xrechnung)`) and your stored tables work
on them unchanged. It needs erpl_idoc (as section 4), the dictionary of the type, and the mapping, now read backwards:
the `in` and `both` rows.

```sql
SELECT number, issue_date, type_code, currency, seller.name AS seller, buyer.name AS buyer,
       len(lines) AS lines, totals.tax_inclusive, status
FROM invoic02_to_invoice('test/data/committed/idoc/samples/synthetic/invoic02_de_sd_billing.idoc',
                         'test/data/committed/idoc/invoic02.dict.csv');
```

- **What it reads.** `idocs` is a file, a glob or a list of files (read with `sap_idoc_read_raw`), a table or view of
  records in `sap_idoc_read_raw`'s columns, or a query in parentheses. A bare name is a file when one of that name
  exists, else a table or view (schema-qualified too: `staging.recs`); write `'./name'` to mean the file.
  `allow_empty := true` gives no rows for an empty inbox (in a list, a pattern that matches nothing is left out), and
  `ignore_errors := true` reads damaged files leniently (erpl_idoc's `lenient`: the complete records of a damaged
  file). It is not `read_invoice`'s error row: a file erpl_idoc cannot frame, such as one under 524 bytes, still
  stops the batch. One row per IDoc, with
  `filename` and `document_index` (the IDoc's place in its file), `format` `idoc`, `syntax` the IDoc type, `version`
  DOCREL, `profile` the extension type (CIMTYP), and the control record in `envelope` (sender, receiver, DOCNUM as
  `control_reference`, creation time, test flag).
- **Which partner is which.** The seller is the RS (invoicing party), else the LF; the buyer the RE (bill-to party),
  else the AG; the WE is `delivery.party`. The RG (payer) and an AG next to an RE are notes. To read the AG as the
  buyer, overlay `('partner_role', 'buyer', 'AG', 'in')` and `('partner_role', 'buyer_alt', 'RE', 'in')`.
- **Amounts and dates as written.** SAP's `12-` is −12, blanks are absent, nothing is rounded. A line's amount is its
  E1EDP26 003, else 005, else NETWR. The due date is E1EDK03 028, else the baseline date (024, else the issue date)
  plus the net days of the E1EDK18 term without a discount; the terms with a discount become `payment.terms` as
  `#SKONTO#TAGE=14#PROZENT=2.00#` lines.
- **VAT.** A tax code (MWSKZ) is read through your `tax_code` rows (`('tax_code', 'S/19', 'A1', 'in')`). Without a row
  the category is `S` when the rate is above 0, with a `map.assumed` note; at 0 % it stays NULL with
  `mapping.missing`, because the rate does not tell exempt from reverse charge. A tax with a jurisdiction code (US
  sales tax) is not VAT: `map.other_tax`, and the VAT columns stay empty.
- **Nothing is lost silently.** Whatever the columns cannot hold is a `map.not_carried` warning or note that names
  the record (`segnum 24 E1EDK05+ZFHF`), and the totals are checked against E1EDS01 (`map.totals`). Every rule:
  [guide 03](03-errors.md#idocs-read-back-invoic02-into-invoices).

The warnings of an IDoc, and what the totals say:

```sql
SELECT w.severity, w.rule, w.location
FROM invoic02_to_invoice('test/data/committed/idoc/samples/blueseer/ACME_IDOC_INVOIC02out.txt',
                         'test/data/committed/idoc/invoic02.dict.csv'), unnest(warnings) AS t(w)
WHERE w.severity <> 'info'
ORDER BY ALL;
```

That file is an excerpt of a real SD billing IDoc (two of eleven items), so its lines do not add up to E1EDS01 010,
its extension segments (`ZE1EDK81…`) are not in the dictionary, its US jurisdiction tax is no VAT, and its freight
condition ZFHF has no `condition` row. With the separate SD mapping of section 2 (`sd_map`: ZFHF is freight, AG the
buyer) the freight becomes a charge:

```sql
SELECT buyer.name AS buyer, a.is_charge, a.reason_code, a.amount
FROM invoic02_to_invoice('test/data/committed/idoc/samples/blueseer/ACME_IDOC_INVOIC02out.txt',
                         'test/data/committed/idoc/invoic02.dict.csv', mapping := 'sd_map'),
     unnest(allowances_charges) AS t(a);
```

**Field by field.** `invoic02_to_invoice_fields` is the seam under it: one row per non-blank field of every record
(and one per record of a segment the dictionary does not know, its SDATA in `value`, and one per record whose every
field is blank, `value` `''`), with the `document_index` of `invoic02_to_invoice` (join the two on `filename` and
`document_index`), the invoice column it fills (`target`) or why it does not (`code`, `severity`, `message`), and the
mapping row it was read through (`kind`, `source`). It answers "where did this value come from" and "what did the
invoice leave out":

```sql
SELECT segnum, segnam, qualifier, field_name, value, target, code
FROM invoic02_to_invoice_fields('test/data/committed/idoc/samples/synthetic/invoic02_de_sd_billing.idoc',
                                'test/data/committed/idoc/invoic02.dict.csv')
WHERE segnam = 'E1EDKA1' AND qualifier = 'RE'
ORDER BY segnum, field_name;
```

`invoic02_field_contract()` lists every field both directions know: the column it fills, the EN 16931 term, whether
`invoice_to_invoic02` writes it (`both`, `out`) or only the reading uses it (`in`), and its value rule.

```sql
SELECT segnam, qualifier_source, field_name, target, bt, direction
FROM invoic02_field_contract()
WHERE segnam = 'E1EDS01' AND field_name = 'SUMME';
```

- **Only INVOIC02.** Another IDoc type (an ORDERS05) is a row with status `not_an_invoice` and the rule
  `read.not_an_invoice`. ORDERS, ORDRSP and DESADV IDocs are not read yet.
- **Version.** The reverse needs erpl_idoc v2026.12.18 or later; an older one stops the query with
  `invoic02_to_invoice needs erpl_idoc >= v2026.12.18 (loaded: …): FORCE INSTALL erpl_idoc FROM
  'https://get.erpl.io'; then restart DuckDB`. get.erpl.io has each erpl_idoc release first; DuckDB's community
  repository follows.

### SAP billing to XRechnung

A German public customer wants your SD invoices as XRechnung. SAP sends them as INVOIC02 IDocs; read them, add what
an IDoc does not carry, check and write. First the mapping of your SD output: what your output tax codes mean, and
how the customer pays (the bank accounts of E1EDK28 are read; the payment means is not in the IDoc):

```sql
CREATE TABLE sd_billing_map (kind VARCHAR, source VARCHAR, target VARCHAR, note VARCHAR, direction VARCHAR);
INSERT INTO sd_billing_map VALUES
  ('tax_code', 'S/19', 'A1', 'output tax, 19 %', 'in'),
  ('tax_code', 'S/7', 'A2', 'output tax, 7 %', 'in'),
  ('payment_means', '*', '58', 'SEPA credit transfer to the accounts in E1EDK28', NULL);

CREATE TABLE idoc AS
FROM invoic02_to_invoice('test/data/committed/idoc/samples/synthetic/invoic02_de_sd_billing.idoc',
                         'test/data/committed/idoc/invoic02.dict.csv', mapping := 'sd_billing_map');

SELECT p.rule, p.location FROM idoc i, unnest(check_invoice(i, 'xrechnung')) AS t(p) ORDER BY ALL;
```

`check_invoice` names what XRechnung needs and INVOIC02 does not have: the buyer reference (BT-10, for a public
customer the Leitweg-ID), both parties' electronic addresses (BT-34, BT-49) and a contact at the seller (BT-41, BT-43).
They come from your master data. Here a customer table, joined by the customer number (the RE partner's PARTN, an id
without a scheme), and your own billing contact:

```sql
CREATE TABLE customers (kunnr VARCHAR, leitweg_id VARCHAR, einvoice_mail VARCHAR);
INSERT INTO customers VALUES ('0000200100', '04011000-12345-03', 'eingangsrechnungen@stadtwerke.example');

CREATE TABLE completed AS
SELECT i.* REPLACE (
         c.leitweg_id AS buyer_reference,
         struct_update(i.buyer, electronic_address := {'scheme': 'EM', 'id': c.einvoice_mail}) AS buyer,
         struct_update(i.seller, electronic_address := {'scheme': 'EM', 'id': 'rechnung@pumpenwerk.example'},
                       contact := {'name': 'Debitorenbuchhaltung', 'phone': i.seller.contact.phone,
                                   'email': 'rechnung@pumpenwerk.example'}) AS seller)
FROM idoc i
LEFT JOIN customers c ON c.kunnr = list_filter(i.buyer.ids, lambda x: x.scheme IS NULL)[1].id;

SELECT p.rule, p.location FROM completed i, unnest(check_invoice(i, 'xrechnung')) AS t(p) ORDER BY ALL;
```

A customer without a row in `customers` keeps its BT-10 and BT-49 errors, so it is never written half done. Then
`check_invoice` names what XRechnung cannot hold (`write.not_carried`): the delivery note per line (XRechnung has one
per invoice, BT-16, which E1EDK02 012 fills). The IDoc's control record (`envelope`, SAP's transport data) is not
reported: the writers ignore it, as they ignore `profile`, and the table keeps it. Leave the delivery notes out, check
again, and write:

```sql
CREATE TABLE billing AS
SELECT * REPLACE (list_transform(lines, lambda l: struct_update(l, despatch_advice_reference := NULL)) AS lines)
FROM completed;

SELECT number, len(check_invoice(b, 'xrechnung')) AS problems FROM billing b;

COPY (FROM billing) TO 'xrechnung' (FORMAT xrechnung, OVERWRITE);

SELECT number, buyer_reference, buyer.name AS buyer, totals.payable, payment.means_code, payment.accounts[1].iban, status
FROM read_invoice('xrechnung/0090012345.xml');
```

Or keep them in the table and pass `allow_lossy true` to the `COPY`, which leaves them out of the file. The file passes
the KoSIT validator (XRechnung 3.0.2; `make oracle` checks it) and reads back with the IDoc's values. For CII (`syntax 'cii'`), clear the
lines' `purchase_order_reference` as well: CII has the PO line but not the PO number per line.

### What a round trip keeps

Read an IDoc and write it again with the same mapping, and every field both directions know comes back
(`invoic02_field_contract()`, direction `both`), compared by value (`68.000` is `68`). Six things do not, by design:
- **POSEX** is written 1, 2, …: `000010` comes back as `1`.
- **The net term** E1EDK18 `002` (SD billing) is written as `003` (the invoice inbound's); the days are the same.
- **The due date** E1EDK03 028 is written as the baseline date 024 plus the net days; the date is the same.
- **A tax code without an `in` or `both` row** (`A1` read as category `S` assumed from the rate) is written empty.
- **A line without a price** (VPREI) is read with the net amount as its price, and written back with VPREI.
- **An SD seller has no PARTN** (RS carries LIFNR, which is only read); the writer puts your `vendor` row's number in
  PARTN, as the invoice inbound expects.

An IDoc read with `invoic02_to_invoice_fields` and written with `invoic02_fields_to_records` keeps more: every record
comes back with its SEGNUM, PSGNUM and data, Z segments included (only the control record is the one you give).

Writing an invoice as an IDoc and reading it back keeps every IDoc field as well (`invoice_to_invoic02_fields` of
both are equal), but for the price above. In the invoice, a 0 % VAT category whose tax code your mapping leaves empty
comes back NULL with `mapping.missing`: give it an `in` or `both` `tax_code` row.
