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

-- 2. adapt: the default knows no partners (every invoice is rejected: "has no vendor for the seller (...)");
--    copy it and add the partners and codes of this SAP system
CREATE TABLE my_map AS FROM invoic02_default_mapping();
INSERT INTO my_map VALUES
  ('vendor', '0088:587451236587', '0000100042', 'supplier by GLN'),
  ('buyer_partner', '*', '1000', 'our company code'),
  ('po_item_rule', '0000100042', 'as_is', 'order line ids are the PO items'),
  ('po_number', '0000100042|*', '*', 'this supplier quotes our PO numbers');
-- this invoice has charges on the whole invoice and another payee; INVOIC02 carries neither. Ask the user
-- who handles them before accepting: 'accept' sends the IDoc without them
UPDATE my_map SET target = 'accept', note = 'the clerk books charges and sets the payee'
WHERE kind = 'not_carried' AND source IN ('allowance_charge', 'payee');
SELECT field_name, value, rejection FROM invoice_to_invoic02_fields('inv', mapping := 'my_map')
WHERE field_name IN ('PARVW', 'PARTN', 'ZEILE') ORDER BY ALL;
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
(E1EDKA1-PARVW, sources `seller`/`buyer`), `vendor` and `buyer_partner` (E1EDKA1-PARTN of RS and RE; source
= a party id as `VAT:<id>`, `<scheme>:<legal id>` or `LEGAL:<id>`, `<scheme>:<id>` or `ID:<id>`, `TAX:<id>`,
tried in that order; `buyer_partner` may use `*`), `po_number` (E1EDK02/E1EDP02-BELNR; source = `<vendor>|<quoted reference>`, tried as vendor|ref, \*|ref,
vendor|\*, \*|\*; target = your PO number, or `*` to keep the reference when the vendor quotes your numbers),
`po_item_rule` (source = vendor number or `*`; target =
rules tried in order: `as_is` for 1-6 digits, `po_dot_item` for `<PO>.<item>`, `lookup` for `po_item`
rows with source = the reference),
`reference_qualifier` (E1EDK02), `date_qualifier` (E1EDK03), `item_reference_qualifier` (E1EDP02),
`item_id_qualifier` (E1EDP19, `seller_id`/`buyer_id`), `line_amount_qualifier` (E1EDP26),
`summary_qualifier` (E1EDS01, `tax`/`tax_exclusive`/`tax_inclusive`), `tax_code` (MWSKZ, source
`<category>/<rate>` such as `S/19`), `not_carried` (content SAP's invoice inbound does not read:
`allowance_charge`, `payee`, `prepaid`, `rounding`, `negative_amount`; target `reject` or `accept`), `unit` (UN/ECE → SAP ISO; defaults only C62 and H87 → PCE), `currency`,
`country`.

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
| `mapping … has no vendor for the seller (VAT:…, 0088:…)` | the seller is not mapped to a vendor number | add a `vendor` row for one of the listed ids; the raw id is never sent |
| `order line reference '…' gives no PO item by the po_item_rule …` | no rule turns the reference into a PO item | add a rule for the vendor (`po_dot_item`, `lookup` with `po_item` rows); otherwise the line must be matched against the PO's items in SAP (material, quantity) — not done by erpl_edi |
| `has no po_number for the order reference '…' of vendor …` | the vendor quoted a reference you have not mapped | add `po_number` `<vendor>\|<reference>` → your PO number, or `<vendor>\|*` → `*` if the vendor quotes your own numbers |
| `has an unknown po_item_rule` | a typo in the rule list | use `as_is`, `po_dot_item`, `lookup` |
| `… not taken over by SAP's INVOIC02 invoice inbound; mapping … has not_carried '<kind>' = 'reject'` | the invoice has content the IDoc cannot carry | book it by hand, or set that `not_carried` row to `accept` once someone handles it outside the IDoc; never accept it only to make the batch pass |
| `the invoice has no lines` / `the lines add up to …` | a header-only profile (MINIMUM, BASIC WL), or an inconsistent invoice | not configurable: book it by hand or send it back |
| `… is N characters, the field holds M` | a value too long for its segment field (never cut) | shorten at the source or send the invoice back |
| `not an invoice (read.not_an_invoice)` | a file of the inbox is not an invoice | leave it out; see erpl-edi-read-inbox |
| `invoice_to_invoic02: N invoice(s) rejected` | at least one rejection | list them with `invoice_to_invoic02_rejections`, or `skip_rejected := true` |
| `control has fields EDI_DC40 does not have` | a typo in `control`, or `idoctyp`/`arckey` (set by the macro) | use `sap_idoc_read_control`'s column names |
| `sap_idoc_validate` rows | the dictionary or tree does not match the target system | read both from the system with erpl_idoc |
