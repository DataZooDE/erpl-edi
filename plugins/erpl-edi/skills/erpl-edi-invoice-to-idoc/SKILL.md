---
name: erpl-edi-invoice-to-idoc
description: >
  Turn e-invoices read with erpl_edi (ZUGFeRD/Factur-X, XRechnung, Peppol, KSeF FA(3), EDIFACT INVOIC, X12 810) into SAP INVOIC02 IDocs for
  inbound invoice processing, composing the erpl_idoc extension: review the field mapping with
  invoice_to_invoic02_fields, adapt qualifiers and codes in a mapping table (invoic02_default_mapping),
  list rejections with their reasons, build records with invoice_to_invoic02, validate with
  sap_idoc_validate and write the file with COPY (FORMAT sap_idoc). Use when the user wants to post
  supplier e-invoices into SAP, map partner roles, qualifiers, units or tax codes for INVOIC02, or asks why
  an invoice was rejected or what "needs the erpl_idoc extension" means. Also the other way: read INVOIC02
  IDocs that SAP writes (SD billing output) back into invoices with invoic02_to_invoice (SAP billing to XRechnung),
  field by field with invoic02_to_invoice_fields.
---

# E-invoices into SAP as INVOIC02 IDocs

## Setup

```text
-- get.erpl.io builds are not DuckDB-signed: start `duckdb -unsigned` (Python: config={'allow_unsigned_extensions': 'true'})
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
| What will be written, field by field, with mapping gaps (and with `structure`, each field's `segnum`/`psgnum`) | `invoice_to_invoic02_fields(invoices, mapping := NULL, structure := NULL)` | no |
| The qualifier and code table to start from | `invoic02_default_mapping()` | no |
| What the IDoc leaves out (bank accounts, notes, accepted content) | `invoice_to_invoic02_omitted(invoices, mapping := NULL)` | no |
| Why invoices cannot be encoded, and in which record (`location`: `segnum 3 E1EDKA1+RS NAME1`) | `invoice_to_invoic02_rejections(invoices, dict, mapping := NULL, structure := NULL)` | yes (v2026.12.18+) |
| The IDoc records | `invoice_to_invoic02(invoices, dict, structure, mapping := NULL, control := NULL, skip_rejected := false)` | yes (v2026.12.18+) |
| Reviewed or edited fields (of either direction) as IDoc records | `invoic02_fields_to_records(fields, dict, structure, control := NULL)` | yes (v2026.12.18+) |
| SAP's INVOIC02 IDocs (SD billing) as invoices | `invoic02_to_invoice(idocs, dict, mapping := NULL, encoding := 'utf-8', ignore_errors := false, allow_empty := false)` | yes (v2026.12.18+) |
| ... field by field, with what is not read | `invoic02_to_invoice_fields(idocs, dict, mapping := NULL, …)` | yes (v2026.12.18+) |
| The fields both directions know | `invoic02_field_contract()` | no |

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

-- 2. adapt: the shipped mapping knows no partners (every invoice is rejected: "has no vendor for the seller
--    (...)"). This lists the rows to add:
SELECT code, kind, source, count(DISTINCT document_key) AS invoices, any_value(rejection) AS reason
FROM invoice_to_invoic02_fields('inv') WHERE rejection IS NOT NULL GROUP BY ALL ORDER BY ALL;

--    your table holds only your own rows; it lies over the shipped ones
CREATE TABLE my_map (kind VARCHAR, source VARCHAR, target VARCHAR, note VARCHAR);
INSERT INTO my_map (kind, source, target, note) VALUES
  ('vendor', '0088:587451236587', '0000100042', 'supplier by GLN'),
  ('buyer_partner', '*', '1000', 'our company code'),
  ('po_number', '0000100042|*', '*', 'this supplier quotes our PO numbers'),
  ('tax_code', 'E/0', 'V0', 'exempt'),
  ('tax_code', 'K/0', 'VE', 'intra-community supply'),
  -- this invoice has charges on the whole invoice and another payee; INVOIC02 carries neither. Ask the user
  -- who handles them before accepting: 'accept' sends the IDoc without them
  ('not_carried', 'allowance_charge', 'accept', 'the clerk books the charges'),
  ('not_carried', 'payee', 'accept', 'the clerk sets the payee');
SELECT field_name, value, rejection FROM invoice_to_invoic02_fields('inv', mapping := 'my_map')
WHERE field_name IN ('PARVW', 'PARTN', 'ZEILE') ORDER BY ALL;
```

The mapping's optional `direction` column (`both`, `out`, `in`) says whether a row is written, read back from an
IDoc, or both; a row without one is written only (or takes the shipped row's direction). Keep the receiving mapping
(vendors) and an SD billing mapping (customers) as two tables (guide 04, "Writing and reading back").

**Before building records: the pre-booking checks.** No rejection means encodable, not approved. The macros (and
`skip_rejected`) do not look for duplicates, VAT arithmetic or schema errors: run the checks of
erpl-edi-read-inbox first and pass only the approved invoices.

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
-- which invoice is in which IDoc (document_key is valid within this run only)
SELECT DISTINCT document_key, filename, number FROM recs ORDER BY document_key;
```

Convert a night's invoices in one call: planning costs seconds per call, 10,000 invoices about ten. One mapping and
one call per company code. Never build the `invoices`, `mapping`, `dict` or `structure` arguments from untrusted
text: a query in parentheses runs as SQL.

## The other way: SAP's INVOIC02 back into invoices

```sql
INSTALL erpl_idoc FROM community; LOAD erpl_idoc;
-- one row per IDoc, read_invoice's columns: check_invoice and COPY (FORMAT xrechnung) work on it
CREATE TABLE billed AS FROM invoic02_to_invoice('test/data/committed/idoc/samples/synthetic/invoic02_de_sd_billing.idoc',
                                                'test/data/committed/idoc/invoic02.dict.csv');
SELECT number, buyer.name, totals.tax_inclusive, status FROM billed;
-- what was not read, by record (segnum N SEG+QUAL FIELD)
SELECT w.severity, w.rule, w.location FROM billed, unnest(warnings) AS t(w) ORDER BY ALL;
```

- `idocs`: files (path, glob, list), a records table or view (`sap_idoc_read_raw` columns; `staging.recs` works), or
  a query in parentheses. A bare name is a file if one exists, else a table (`'./name'` forces the file).
- `ignore_errors := true` here is lenient reading (erpl_idoc's `lenient`), not an error row per file: a file under
  524 bytes or one erpl_idoc cannot frame still stops the batch. Tell the user so for a scheduled job.
- The mapping is read backwards: only `in` and `both` rows. Use a separate SD mapping (customers, output tax codes),
  not the receiving one. Seller RS else LF, buyer RE else AG, WE = `delivery.party`.
- A tax code without an `in`/`both` `tax_code` row is category `S` from its rate (`map.assumed`), at 0 % unknown
  (`mapping.missing`; the message carries `INSERT INTO <mapping> (kind, source, target, direction) VALUES ('tax_code',
  'E/0', '<MWSKZ>', 'in')`: ask the user for the VAT category, never pick one). An E1EDK05 condition needs a
  `condition` row (`charge:<code>`, `allowance:<code>`, `skip`), else it is a `map.not_carried` warning.
- `invoic02_to_invoice_fields` has `document_index`: join it with `invoic02_to_invoice` on `(filename,
  document_index)`. A blank record is a row with `field_name` NULL and `value` `''`.
- `invoic02_default_mapping()` is `(kind, source, target, note, direction)`: name the columns when inserting four
  values into a copy of it.
- `map.totals`, `map.other_tax` (US jurisdiction tax), `map.missing` (a cut file) make the status `warning`; another
  IDoc type is `not_an_invoice`. Every rule: guide 03, "IDocs read back".
- `invoic02_to_invoice needs erpl_idoc >= v2026.12.18 (loaded: …)`: `FORCE INSTALL erpl_idoc FROM 'https://get.erpl.io';` and
  restart DuckDB.
- Only INVOIC02. ORDERS05, ORDRSP and DESADV IDocs are not supported (no committed definition and SAP-produced
  sample yet, ADR 0011): say so, do not map them by hand into `read_order` columns.

SAP billing to XRechnung: `check_invoice(i, 'xrechnung')` names what an IDoc lacks (BT-10 Leitweg-ID, BT-34/BT-49
electronic addresses, BT-41/BT-43 seller contact; BT-81 without a `payment_means` row). Ask the user for the master
data table that holds them (by customer number: the RE's PARTN, `list_filter(buyer.ids, lambda x: x.scheme IS NULL)[1].id`),
add them with `struct_update` in SQL, set the lines' `despatch_advice_reference` to NULL (XRechnung cannot hold it;
the `envelope` can stay, the writers ignore it), and write only rows with `status = 'ok'` and an empty
`check_invoice`. Never invent a Leitweg-ID.

## The mapping table

Columns `kind, source, target, note`. Keep only your own rows: each replaces the shipped row of the same kind and
source. Kinds: `document_type` (E1EDK01-BSART), `partner_role`
(E1EDKA1-PARVW, sources `seller`/`buyer`), `vendor` and `buyer_partner` (E1EDKA1-PARTN of RS and RE; source
= a party id as `VAT:<id>`, `<scheme>:<legal id>` or `LEGAL:<id>`, `<scheme>:<id>` or `ID:<id>`, `TAX:<id>`,
tried in that order; `buyer_partner` may use `*`), `po_number` (E1EDK02/E1EDP02-BELNR; source = `<vendor>|<quoted reference>`, tried as vendor|ref, \*|ref,
vendor|\*, \*|\*; target = your PO number, or `*` to keep the reference when the vendor quotes your numbers),
`po_item_rule` (source = vendor number or `*`; target =
rules tried in order: `as_is` for 1-6 digits, `po_dot_item` for `<PO>.<item>`, `lookup` for `po_item`
rows with source = the reference),
`reference_qualifier` (E1EDK02), `date_qualifier` (E1EDK03, `issue_date`/`baseline_date`), `payment_term_qualifier` (E1EDK18,
`discount_1`/`discount_2`/`net`), `item_reference_qualifier` (E1EDP02: 001 PO, 016 delivery note),
`item_id_qualifier` (E1EDP19, `seller_item_id`/`buyer_item_id`/`standard_item_id` for GTINs), `line_amount_qualifier` (E1EDP26),
`summary_qualifier` (E1EDS01, `tax`/`tax_exclusive`/`tax_inclusive`), `tax_code` (MWSKZ, source
`<category>/<rate>` such as `S/19`, `O/` without a rate; every 0% category needs a row, `''` leaves it to SAP), `not_carried` (content SAP's invoice inbound does not read:
`allowance_charge`, `payee`, `prepaid`, `rounding`, `payable`, `negative_amount`, `reader_warning`, `payment_terms`,
`cash_discount`, `due_date`, `seller_collects`; target `reject` or `accept`), `unit` (UN/ECE → SAP ISO; defaults only C62 and H87 → PCE), `currency`,
`country`.

- `source = '*'` is the fallback (an exact row always wins, also a shipped one); `target = '*'` passes the value through; an empty target writes nothing.
- No row and no fallback: the invoice is rejected (`mapping my_map has no unit for 'XPP'`). Add the row.
- A broken table stops the query and names the row: an unknown kind or source, a NULL target, two rows for one
  `(kind, source)` (`partner_role 'seller' has 2 targets`), two sources with one qualifier.
- An empty `vendor` or `buyer_partner` target is "still to fill in": those invoices are rejected.
- The IDoc carries the due date as baseline date (issue date) plus net days; without them SAP uses the vendor's
  terms. Bank accounts are never sent: SAP pays the master's account. `invoice_to_invoic02_omitted` lists both.
- The `note` column of the default says which codes are documented for inbound invoices and which are
  only domain fixed values or choices: confirm those on the target system before the first posting.

## When it fails

Route by `code`: `mapping.*` is the customer's own mapping (add the row, run again, do not write to the supplier);
`invoice.incomplete` and `invoice.lines_total` go back to the supplier; `invoice.not_carried`, `invoice.po_conflict`
and `invoice.no_lines` need a person; `invoice.unreadable` is the file; `encode.value` is a value too long for SAP.

| Message | Cause | Fix |
|---|---|---|
| `invoice_to_invoic02 needs the erpl_idoc extension` | erpl_idoc not loaded | `INSTALL erpl_idoc FROM community; LOAD erpl_idoc;` |
| `mapping … has no <kind> for '<value>'` | the mapping table lacks a row | insert the row (or a `*` fallback) |
| `mapping … has no vendor for the seller (VAT:…, 0088:…)` | the seller is not mapped to a vendor number | add a `vendor` row for one of the listed ids; the raw id is never sent |
| `order line reference '…' gives no PO item by the po_item_rule …` | no rule turns the reference into a PO item | add a rule for the vendor (`po_dot_item`, `lookup` with `po_item` rows); otherwise the line must be matched against the PO's items in SAP (material, quantity) — not done by erpl_edi |
| `has no po_number for the order reference '…' of vendor …` | the vendor quoted a reference you have not mapped | add `po_number` `<vendor>\|<reference>` → your PO number, or `<vendor>\|*` → `*` if the vendor quotes your own numbers |
| `has an unknown po_item_rule` | a typo in the rule list | use `as_is`, `po_dot_item`, `lookup` |
| `… not taken over by SAP's INVOIC02 invoice inbound; mapping … has not_carried '<kind>' = 'reject'` | the invoice has content the IDoc cannot carry | book it by hand, or set that `not_carried` row to `accept` once someone handles it outside the IDoc; never accept it only to make the batch pass |
| `payment terms '…' without a due date: SAP would take the vendor's terms` | terms only as text | accept `payment_terms` if you pay by the vendor's terms in SAP; otherwise ask for a due date. Discounts are written only from `#SKONTO#TAGE=..#PROZENT=..#` |
| `the seller collects the amount (payment means 59)` | direct debit or card | book it without payment (payment block), never accept it blindly: SAP would pay twice |
| `the invoice has no currency (BT-5)` (or number, issue date, seller, totals, …) | the invoice is incomplete | ask the supplier for a correct one; not configurable |
| `has no tax_code for 'AE/0'; without VAT the rate does not tell SAP …` | a 0% category without a row | add a `tax_code` row with the customer's tax code (`''` leaves it to SAP) |
| `the reader warned at …` | `read_invoice` lost or rounded a value, or the file is damaged | look at the value; `not_carried`/`reader_warning` = `accept` only if it does not matter |
| `order line reference '…' names PO …` | header and line name different purchase orders | clarify; map both references to one PO if they are the same |
| `unknown kind`, `has no source`, `has a NULL target` | a typo or gap in the mapping table (the query stops) | correct the named row |
| `the invoice has no lines` / `the lines add up to …` | a header-only profile (MINIMUM, BASIC WL), or an inconsistent invoice | not configurable: book it by hand or send it back |
| `… is N characters, the field holds M` | a value too long for its segment field (never cut) | shorten at the source or send the invoice back |
| `not an invoice: …` | a file of the inbox is not an invoice | leave it out; see erpl-edi-read-inbox |
| `invoice_to_invoic02: N invoice(s) rejected, e.g. <number> at segnum 3 E1EDKA1+RS NAME1: …` | at least one rejection; the location names the record of one | list them with `invoice_to_invoic02_rejections` (pass `structure` for the segnum), or `skip_rejected := true` |
| `invoic02_fields_to_records: N problem(s), e.g. <file> IDoc 1 segnum 3 E1EDKA1+RS NAME1: …` | an edited field the segment cannot hold, a row with a rejection, a field given twice, or a segment the tree lacks | correct that row of the fields relation |
| `… needs erpl_idoc >= v2026.12.18 (loaded: …)` | an older erpl_idoc | `FORCE INSTALL erpl_idoc FROM 'https://get.erpl.io';`, then restart DuckDB (the message says so) |
| `control has fields EDI_DC40 does not have` (upper or lower case both work) | a typo in `control`, or `idoctyp`/`arckey` (set by the macro) | use `sap_idoc_read_control`'s column names |
| `sap_idoc_validate` rows | the dictionary or tree does not match the target system | read both from the system with erpl_idoc |

Runnable examples: examples/04_invoic02_mapping.sql (the mapping table, rejections, fields; no erpl_idoc needed),
examples/13_invoices_to_idoc_file.sql (records, validation and the IDoc file with erpl_idoc) and
examples/14_sap_billing_to_xrechnung.sql (SAP's billing IDocs into checked XRechnung files).
