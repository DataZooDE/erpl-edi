---
name: erpl-edi-invoice-to-idoc
description: >
  Turn e-invoices read with erpl_edi (ZUGFeRD/Factur-X, XRechnung, Peppol) into SAP INVOIC02 IDocs for
  inbound invoice processing, composing the erpl_idoc extension: review the field mapping with
  invoice_to_invoic02_fields, adapt qualifiers and codes in a mapping table (invoic02_default_mapping),
  list rejections with their reasons, build records with invoice_to_invoic02, validate with
  sap_idoc_validate and write the file with COPY (FORMAT sap_idoc). Use when the user wants to post
  supplier e-invoices into SAP, map partner roles, qualifiers, units or tax codes for INVOIC02, or asks why
  an invoice was rejected or what "needs the erpl_idoc extension" means.
---

# E-invoices into SAP as INVOIC02 IDocs

## Setup

```text
INSTALL erpl_edi FROM 'https://get.erpl.io';
LOAD erpl_edi;
INSTALL erpl_idoc FROM community;   -- only for records, rejections, validation and the file
LOAD erpl_idoc;
```

For SAP connection, partner profiles and sending, use the erpl-idoc plugin
(`/plugin marketplace add DataZooDE/erpl-idoc`, then `/plugin install erpl-idoc@erpl-idoc`):
erpl-idoc-setup for dictionaries, erpl-idoc-send-and-monitor for sending and status.

## Pick the function

| Need | Use | erpl_idoc? |
|---|---|---|
| What will be written, field by field, with mapping gaps | `invoice_to_invoic02_fields(invoices, mapping := NULL)` | no |
| The qualifier and code table to start from | `invoic02_default_mapping()` | no |
| Why invoices cannot be encoded | `invoice_to_invoic02_rejections(invoices, dict, mapping := NULL)` | yes |
| The IDoc records | `invoice_to_invoic02(invoices, dict, structure, mapping := NULL, control := NULL, skip_rejected := false)` | yes |

`invoices` is a table or view of `read_invoice` rows (or e-invoice paths). `dict` and `structure` are the
INVOIC02 segment dictionary and segment tree, ideally read from the target system with erpl_idoc's
`sap_idoc_dictionary` / `sap_idoc_structure`. The repository's `test/data/committed/idoc` copy is
docs-derived (release 750) and unconfirmed against a live S/4.

## Recipe — review, adapt, build

```sql
CREATE TABLE inv AS FROM read_invoice('test/data/committed/akretion/pdf/invoice_EN16931.pdf');

-- 1. review: every value the mapping writes, before encoding
SELECT segnam, qualifier, seg_index, field_name, value, rejection
FROM invoice_to_invoic02_fields('inv') ORDER BY segnam, seg_index, qualifier, field_name;

-- 2. adapt: copy the default mapping and change rows for this SAP system
CREATE TABLE my_map AS FROM invoic02_default_mapping();
INSERT INTO my_map VALUES ('partner_number', 'FR11123456782', '0000100042', 'vendor by VAT id');
SELECT field_name, value FROM invoice_to_invoic02_fields('inv', mapping := 'my_map')
WHERE segnam = 'E1EDKA1' AND field_name IN ('PARVW', 'PARTN') ORDER BY ALL;
```

Then, with erpl_idoc loaded:

```sql
INSTALL erpl_idoc FROM community; LOAD erpl_idoc;
SELECT * FROM invoice_to_invoic02_rejections('inv', 'test/data/committed/idoc/invoic02.dict.csv', mapping := 'my_map');
CREATE TABLE recs AS FROM invoice_to_invoic02('inv', 'test/data/committed/idoc/invoic02.dict.csv',
    'test/data/committed/idoc/invoic02.structure.csv', mapping := 'my_map',
    control := {mandt: '001', sndpor: 'EINVOICE', sndprt: 'LS', sndprn: 'EINVOICE',
                rcvpor: 'SAPS4H', rcvprt: 'LS', rcvprn: 'S4HCLNT100'});
SELECT * FROM sap_idoc_validate('recs', 'test/data/committed/idoc/invoic02.structure.csv',
                                'test/data/committed/idoc/invoic02.dict.csv');
COPY (SELECT raw_record FROM recs ORDER BY document_key, record_index)
  TO 'invoices.idoc' (FORMAT sap_idoc, framing 'lf', dict 'test/data/committed/idoc/invoic02.dict.csv');
```

## The mapping table

Columns `kind, source, target, note`. Kinds: `document_type` (E1EDK01-BSART), `partner_role`
(E1EDKA1-PARVW, sources `seller`/`buyer`), `partner_number` (PARTN, source = the party's VAT id),
`reference_qualifier` (E1EDK02), `date_qualifier` (E1EDK03), `item_reference_qualifier` (E1EDP02),
`item_id_qualifier` (E1EDP19, `seller_id`/`buyer_id`), `line_amount_qualifier` (E1EDP26),
`summary_qualifier` (E1EDS01, `tax`/`tax_exclusive`/`tax_inclusive`), `tax_code` (MWSKZ, source
`<category>/<rate>` such as `S/19`), `unit`, `currency`, `country`.

- `source = '*'` is the fallback; `target = '*'` passes the value through; an empty target writes nothing.
- No row and no fallback: the invoice is rejected (`mapping my_map has no unit for 'XPP'`). Add the row.
- Two rows for one `(kind, source)`: the query stops (`partner_role 'seller' has 2 targets`).
- The `note` column of the default says which codes are documented for inbound invoices and which are
  only domain fixed values or choices: confirm those on the target system before the first posting.

## When it fails

| Message | Cause | Fix |
|---|---|---|
| `invoice_to_invoic02 needs the erpl_idoc extension` | erpl_idoc not loaded | `INSTALL erpl_idoc FROM community; LOAD erpl_idoc;` |
| `mapping … has no <kind> for '<value>'` | the mapping table lacks a row | insert the row (or a `*` fallback) |
| `… is N characters, the field holds M` | a value too long for its segment field (never cut) | shorten at the source or send the invoice back |
| `not an invoice (read.not_an_invoice)` | a file of the inbox is not an invoice | leave it out; see erpl-edi-read-inbox |
| `invoice_to_invoic02: N invoice(s) rejected` | at least one rejection | list them with `invoice_to_invoic02_rejections`, or `skip_rejected := true` |
| `control has fields EDI_DC40 does not have` | a typo in `control`, or `idoctyp`/`arckey` (set by the macro) | use `sap_idoc_read_control`'s column names |
| `sap_idoc_validate` rows | the dictionary or tree does not match the target system | read both from the system with erpl_idoc |
