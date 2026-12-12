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
| E1EDK03 | issue date |
| E1EDK04 | one per VAT breakdown row: rate, tax amount, tax code |
| E1EDP01 | one per line: position, quantity, unit, net amount, net price |
| E1EDP02, E1EDP04, E1EDP19, E1EDP26 | per line: PO number and item (by the vendor's PO item rule), VAT rate, seller and buyer item ids with the name, net amount |
| E1EDS01 | totals: tax, net, gross |

Dates show as `YYYY-MM-DD` here; they are written as `YYYYMMDD`. Amounts are written as they are, without
rounding. A value too long for its field is never cut: the invoice is rejected (step 3).

## 2. The mapping table

Every qualifier and code conversion is a row of a table, never part of the macro. The default is
`invoic02_default_mapping()`; its `note` column says, row by row, whether the code is documented
for inbound invoices, only a fixed value of its domain, or a choice:

```sql
SELECT kind, source, target, note FROM invoic02_default_mapping() ORDER BY kind, source;
```

Rules:
- a row maps `(kind, source)` to `target`;
- a `source` of `*` is the fallback for any value, and a `target` of `*` passes the value through;
- an empty `target` means "do not write" (the field stays blank, or a qualified segment is left out);
- a value with no row and no fallback rejects the invoice with the reason;
- two rows for one `(kind, source)` stop the query.

The default knows none of your partners, so with it every invoice is rejected until you add them:

| kind | source | target |
|---|---|---|
| `vendor` | a seller identifier as `<scheme>:<id>`: `VAT:<VAT id>`, `<scheme>:<legal id>` (`LEGAL:` without a scheme), `<scheme>:<id>` for further ids such as a GLN `0088:…` (`ID:` without a scheme), `TAX:<tax number>`; tried in that order | the SAP vendor number for E1EDKA1-PARTN of the invoicing party (RS) |
| `buyer_partner` | the same for the buyer, or `*` | the partner number for the bill-to party (RE), from which SAP finds the company code |
| `unit` | a UN/ECE Rec 20 unit (`C62`, `H87`, `XPP`, …) | the SAP ISO unit code; only C62 and H87 have defaults (PCE) |
| `po_number` | `<vendor>\|<quoted order reference>`, tried as vendor\|ref, `*`\|ref, vendor\|`*`, `*`\|`*` | your SAP PO number for E1EDK02 (QUALF 001) and E1EDP02-BELNR, or `*` to keep the reference when this vendor quotes your own PO numbers |
| `po_item_rule` | the SAP vendor number, or `*` | a comma-separated rule list for the line's order reference (E1EDP02-ZEILE), tried in order: `as_is` (1-6 digits), `po_dot_item` (`<PO>.<item>`: PO number before the last dot, item after it), `lookup` (a `po_item` row for the reference) |

The raw seller id is never sent as the vendor number: no row is a rejection.

```sql
CREATE TABLE my_map AS FROM invoic02_default_mapping();
INSERT INTO my_map VALUES
  ('vendor', '0088:587451236587', '0000100042', 'akretion, by GLN'),
  ('vendor', 'VAT:DE 123456789', '0000100001', 'KoSIT 01.01a seller'),
  ('vendor', 'VAT:DE123456789', '0000100002', 'KoSIT 01.02a seller'),
  ('buyer_partner', '*', '1000', 'one company code receives every invoice'),
  ('unit', 'XPP', 'PCE', 'we book XPP as piece'),
  ('po_item_rule', '0000100001', 'as_is,po_dot_item', 'this vendor writes <PO>.<item>'),
  ('po_number', '0000100042|*', '*', 'akretion quotes our PO numbers'),
  ('po_number', '0000100001|*', '*', 'the KoSIT 01.01a seller quotes our PO numbers'),
  ('po_number', '0000100002|Dummywert', '4500000123', 'their reference for our PO 4500000123');

-- the samples name another payee and one has charges on the whole invoice: see "What INVOIC02 cannot carry"
UPDATE my_map SET target = 'accept', note = 'the clerk books charges and sets the payee'
WHERE kind = 'not_carried' AND source IN ('allowance_charge', 'payee');

SELECT number, segnam, qualifier, field_name, value FROM invoice_to_invoic02_fields('inv', mapping := 'my_map')
WHERE field_name IN ('PARTN', 'MENEE', 'BELNR', 'ZEILE') AND segnam <> 'E1EDK01'
ORDER BY number, segnam, qualifier, field_name;
```

The PO number in E1EDP02-BELNR (and E1EDK02, QUALF 001) is the reference the sender quotes: the header's
order reference, else the `<PO>` part that `po_dot_item` takes from a `<PO>.<item>` line reference. It is
written only through a `po_number` row, so a supplier's own or foreign reference never arrives in SAP as a
PO number. KoSIT 01.02a and 01.10a quote `Dummywert`; the row above makes it PO `4500000123`. 01.10a has no
order line reference, so E1EDP02 carries the PO with an empty item (ZEILE): SAP has to find the item.

KoSIT 01.01a refers to order line `6171175.1` and has no PO number in its header. With `po_dot_item` it
becomes PO `6171175` (kept by the `0000100001|*` row), item `1`. An order line reference that no rule turns into an item is a rejection:
the line has to be matched against the purchase order's items by material and quantity, which needs reads
from SAP. erpl_edi does not do that; it belongs to the runtime that talks to SAP.

A gap is a rejection, never a guessed code:

```sql
DELETE FROM my_map WHERE kind = 'unit' AND source = 'XPP';
SELECT DISTINCT number, rejection FROM invoice_to_invoic02_fields('inv', mapping := 'my_map')
WHERE rejection IS NOT NULL ORDER BY ALL;
INSERT INTO my_map VALUES ('unit', 'XPP', 'PCE', 'we book XPP as piece');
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
| `negative_amount` | a negative gross or line amount | undocumented; a credit belongs in a credit memo (381) |

```sql
SELECT DISTINCT number, rejection FROM invoice_to_invoic02_fields('inv')
WHERE rejection LIKE '%not_carried%' ORDER BY ALL;
```

- `reject` is the default. `accept` sends the IDoc without this content, so set it only when someone or
  something handles it outside the IDoc. A missing row or any other target also rejects.
- An invoice without lines, or whose lines do not add up to its line total, is always rejected.
- These are not rejected and do not reach SAP either: notes, attachments, delivery details, payment terms
  and due date, bank accounts, references to earlier invoices, and the VAT total in a second currency.

A price per several units is written: KoSIT 03.05a's 386.52 per 366 days becomes VPREI `386.52`, PEINH `366`.

## 3. Records, validation and the file

With erpl_idoc loaded: check the rejections, build the records, validate them and write the file a
Unicode file port reads.

```sql
INSTALL erpl_idoc FROM community; LOAD erpl_idoc;
SET VARIABLE run_at = TIMESTAMP '2026-12-11 09:30:00';

-- no rows: every invoice encodes
SELECT * FROM invoice_to_invoic02_rejections('inv', 'test/data/committed/idoc/invoic02.dict.csv', mapping := 'my_map');

-- sender = the partner profile SAP knows (WE20), receiver = your SAP system, ports as in WE21
CREATE TABLE recs AS FROM invoice_to_invoic02('inv', 'test/data/committed/idoc/invoic02.dict.csv',
    'test/data/committed/idoc/invoic02.structure.csv', mapping := 'my_map',
    control := {mandt: '001', sndpor: 'EINVOICE', sndprt: 'LS', sndprn: 'EINVOICE',
                rcvpor: 'SAPS4H', rcvprt: 'LS', rcvprn: 'S4HCLNT100', credat: DATE '2026-12-11'});

-- no rows: sound against the type's syntax and the dictionary
SELECT * FROM sap_idoc_validate('recs', 'test/data/committed/idoc/invoic02.structure.csv',
                                'test/data/committed/idoc/invoic02.dict.csv');

COPY (SELECT raw_record FROM recs ORDER BY document_key, record_index)
  TO 'invoices.idoc' (FORMAT sap_idoc, framing 'lf', dict 'test/data/committed/idoc/invoic02.dict.csv');
```

- **Control record.** `control` sets `EDI_DC40` fields by name. `direct` defaults to `'2'` (inbound),
  `mestyp` to `INVOIC`. The macro sets `idoctyp` (`INVOIC02`) and `arckey` (the invoice number, to find
  the IDoc in SAP later). DOCNUM stays empty: SAP numbers an inbound IDoc. An unknown field name stops
  the query.
- **Rejections.** By default `invoice_to_invoic02` fails when any invoice is rejected and names
  `invoice_to_invoic02_rejections`. `skip_rejected := true` leaves the rejected invoices out (only
  them); send those back to the supplier with their reason.
- **Without erpl_idoc** the record macros fail with
  `invoice_to_invoic02 needs the erpl_idoc extension: INSTALL erpl_idoc FROM community; LOAD erpl_idoc;`.

## 4. Before the first real posting

The INVOIC02 definition here is transcribed from documentation, and some qualifiers are only
fixed values of their domain (see the `note` column and
[ADR 0003](../adr/0003-invoic02-mapping-macros.md)). On the target system, check:
- the dictionary and segment tree (`sap_idoc_dictionary`, `sap_idoc_structure`) against the committed ones;
- which partner role identifies the vendor (RS or LF) and that SAP finds the company code from RE's PARTN;
- that SAP's ISO unit codes are the targets of your `unit` rows (T006/T006I);
- the tax code: empty by default, so SAP must derive it from the rate, or map `tax_code` rows;
- the partner profile (WE20) and port (WE21) for the sender in `control`.
