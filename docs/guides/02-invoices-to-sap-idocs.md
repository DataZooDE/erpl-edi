# 02 Invoices into SAP as INVOIC02 IDocs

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
| E1EDKA1 | seller and buyer: partner role, partner number, name, street, city, postcode, country |
| E1EDK02 | invoice number and date; the purchase order reference |
| E1EDK03 | issue date |
| E1EDK04 | one per VAT breakdown row: rate, tax amount, tax code |
| E1EDP01 | one per line: position, quantity, unit, net amount, net price |
| E1EDP02, E1EDP04, E1EDP19, E1EDP26 | per line: PO number and item, VAT rate, seller and buyer item ids with the name, net amount |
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

Copy the default, change what your system needs, and pass the table (or a CSV file) as `mapping`:

```sql
CREATE TABLE my_map AS FROM invoic02_default_mapping();
UPDATE my_map SET target = 'LF' WHERE kind = 'partner_role' AND source = 'seller';
INSERT INTO my_map VALUES ('partner_number', 'FR11123456782', '0000100042', 'vendor master, by VAT id'),
                          ('unit', 'C62', 'PCE', 'SAP ISO code for piece');

SELECT DISTINCT field_name, value FROM invoice_to_invoic02_fields('inv', mapping := 'my_map')
WHERE number = 'F20260023' AND field_name IN ('PARVW', 'PARTN', 'MENEE') AND value <> ''
ORDER BY ALL;
```

A gap is a rejection, never a guessed code:

```sql
DELETE FROM my_map WHERE kind = 'unit' AND source = '*';
SELECT DISTINCT number, rejection FROM invoice_to_invoic02_fields('inv', mapping := 'my_map')
WHERE rejection IS NOT NULL ORDER BY ALL;
```

## 3. Records, validation and the file

With erpl_idoc loaded: check the rejections, build the records, validate them and write the file a
Unicode file port reads.

```sql
INSTALL erpl_idoc FROM community; LOAD erpl_idoc;
SET VARIABLE run_at = TIMESTAMP '2026-12-11 09:30:00';

-- no rows: every invoice encodes
SELECT * FROM invoice_to_invoic02_rejections('inv', 'test/data/committed/idoc/invoic02.dict.csv');

-- sender = the partner profile SAP knows (WE20), receiver = your SAP system, ports as in WE21
CREATE TABLE recs AS FROM invoice_to_invoic02('inv', 'test/data/committed/idoc/invoic02.dict.csv',
    'test/data/committed/idoc/invoic02.structure.csv',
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
- which partner role identifies the vendor (RS or LF) and how the company code is found (RE);
- the tax code: empty by default, so SAP must derive it from the rate, or map `tax_code` rows;
- the partner profile (WE20) and port (WE21) for the sender in `control`.
