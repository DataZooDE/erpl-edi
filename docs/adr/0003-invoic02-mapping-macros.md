# ADR 0003: edi_invoice → INVOIC02 as macros over erpl_idoc, with a mapping table

Status: accepted for the P6 slice, 2026-12-11 (HLD §12, D15, BRD FR-I1). Implemented against the INVOIC02
definition in `test/data/committed/idoc`: docs-derived, release 750, unconfirmed against a live S/4
(docs/dev/FIXTURE-SOURCES.md §9).

## Context
Use case 1 of the agentic integration work sends incoming e-invoices into SAP as INVOIC02 IDocs.
HLD §12 sketches `document_to_idoc_records(document, idoctyp, dict, structure)`. erpl_idoc
(v2026.12.09+) already has everything below the business mapping: `sap_idoc_encode_segment` and
`…_error`, `sap_idoc_number`, `sap_idoc_encode_control`, `sap_idoc_encode_data_record`,
`sap_idoc_validate` and `COPY … (FORMAT sap_idoc)`. Every erpl_idoc function that reads a relation
takes a **name** (table, view, file by extension, or a parenthesised query), not a value.

IDoc meaning sits in qualifiers (partner role `PARVW`, reference `QUALF`, date `IDDAT`, total
`SUMID`) and code values (document type, units, tax codes, partner numbers). They differ per
customer: hard-coded qualifiers do not survive the first customer (user decision 2026-12-11).

## Decision

### Names
Invoice-specific names, not the generic `document_to_idoc_records`:

| Macro | Returns | Needs erpl_idoc |
|---|---|---|
| `invoic02_default_mapping()` | the shipped mapping table: `kind, source, target, note` | no |
| `invoice_to_invoic02_fields(invoices, mapping := NULL)` | one row per segment field the mapping will write: `document_key, filename, document_index, number, segnam, qualifier, seg_index, parent_index, field_name, value, rejection` | no |
| `invoice_to_invoic02_rejections(invoices, dict, mapping := NULL)` | one row per problem: `document_key, filename, number, segnam, field_name, rejection` — mapping gaps from the fields relation plus `sap_idoc_encode_segment_error` reasons | yes |
| `invoice_to_invoic02(invoices, dict, structure, mapping := NULL, control := NULL, skip_rejected := false)` | records in `sap_idoc_read_raw` shape: `document_key, record_index, record_type, raw_record`, for `sap_idoc_validate` and `COPY (FORMAT sap_idoc)` | yes |

Why not one generic function: the mapping kinds, the qualifier fields and the rejection rules are
per (class, IDoc type). A generic `document_to_idoc_records(…, idoctyp, …)` would be a dispatcher
over bodies with different inputs, and a DuckDB table macro cannot pick a body by a value without
building SQL text. When a second pair exists (ORDERS05 → `edi_order`), `document_to_idoc_records`
can become that thin dispatcher; the per-type macros stay the documented building blocks.

### Arguments are relation names, like erpl_idoc's
- `invoices`: a table or view with `read_invoice`'s columns (`filename` and `document_index` are
  optional), or a path / glob / list of e-invoice files, which is read with `read_invoice`.
  `document_key` numbers the invoices by `(filename, document_index)`.
- `mapping`: NULL (the shipped default), a table or view name, or a `.csv` file.
- `dict`, `structure`: passed through to erpl_idoc unchanged (its own argument rule).

### The fields relation is the seam
`invoice_to_invoic02_fields` is pure erpl_edi: the canonical model plus the mapping table, no
dictionary. It is what an agent or a mapping owner reviews ("what will be written?"), what the
tests compare with the XPath oracle, and what the encoding half turns into `STRUCT`s for
`sap_idoc_encode_segment`. `value` is the text of the value handed to the encoder: dates
`YYYY-MM-DD` (written as `YYYYMMDD`), decimals without trailing zeros, text unchanged. Nothing is cut or rounded here:
length and precision are the encoder's (dictionary's) business, and a value that does not fit is
a rejection with the encoder's reason.

### Mapping table
`(kind VARCHAR, source VARCHAR, target VARCHAR, note VARCHAR)`, one row per conversion:
- lookup by `(kind, source)`; a `source` of `*` is the fallback for any value;
- an exact row wins over `*`, also a shipped exact row over a customer's `*`: otherwise `document_type, *, INVO`
  would turn credit notes (shipped `381`) into invoices;
- a `target` of `*` passes the source through; an empty target means "do not write this", and for `vendor` and
  `buyer_partner` "not filled in yet" (a rejection);
- no row and no fallback: the invoice is rejected (`mapping <name> has no <kind> for '<source>'`);
- two rows for one `(kind, source)`: the query fails (`<kind> '<source>' has 2 targets`), never
  resolved by row order.

**The customer's mapping overlays the shipped one** (user decision 2026-12-12, before the first release): it holds only
the customer's rows, each replaces the shipped row of the same `(kind, source)`. A full copy would be frozen at its
version and miss every kind a later release adds. The price of an overlay is that a typo would silently mean "the
shipped row", so an unknown kind, an unknown source of a closed kind, a NULL target, a missing column, a duplicate
row or two sources sharing a qualifier stop the query and name the mapping and the row. `scope` is reserved as a
column name (rows per company code, if a customer needs them); today it is one mapping and one call per company code.

Customers pass `mapping := 'my_map'`. In the agentic set-up the table lives next to the mapping macro in an
anofox-scenario branch and is merged with it.

Shipped default. The evidence is kept in three grades, because a fixed value of a domain is not the
same as what the inbound function reads:
- **documented**: SAP Help, Logistics Invoice Verification, "Inbound Processing of IDocs Received"
  (SOURCE-4 in FIXTURE-SOURCES §9) names the code for inbound invoices;
- **domain only**: the code is a fixed value of the field's domain (SOURCE-2, a CRM-system DDIC snapshot,
  `test/data/committed/idoc/invoic02.qualifiers.csv`), but no source says inbound processing reads it;
- **choice**: our convention, no SAP code involved.

None of these is confirmed on a live system yet.

| kind | source | target | segment / field | grade |
|---|---|---|---|---|
| document_type | 380 | INVO | E1EDK01-BSART | documented (INVO = invoice; BSART has no domain fixed values, value table T161) |
| document_type | 381 | CRME | E1EDK01-BSART | documented (CRME = credit memo) |
| partner_role | seller | RS | E1EDKA1-PARVW | documented that inbound uses LF/RS/RE; RS = invoicing party. **Assumption:** RS, not LF, is the partner that identifies the vendor |
| partner_role | buyer | RE | E1EDKA1-PARVW | documented (RE = invoice recipient) |
| po_item_rule | * | as_is | E1EDP02-ZEILE | choice: a 1-6 digit order line reference is the PO item |
| reference_qualifier | invoice_number | 009 | E1EDK02-QUALF | documented (009 = invoice number) |
| reference_qualifier | purchase_order_reference | 001 | E1EDK02-QUALF | domain only (001 = customer purchase order); inbound reads the PO per item from E1EDP02 |
| date_qualifier | issue_date | 012 | E1EDK03-IDDAT | documented (012 = document date) |
| date_qualifier | baseline_date | 024 | E1EDK03-IDDAT | documented (024 = baseline date for payment) |
| payment_term_qualifier | discount_1, discount_2, net | 001, 002, 003 | E1EDK18-QUALF (TAGE, PRZNT) | documented (001/002 = days and percentage of cash discount 1/2, 003 = net days) |
| item_reference_qualifier | purchase_order_reference | 001 | E1EDP02-QUALF (BELNR = PO, ZEILE = item) | documented (001) |
| item_reference_qualifier | despatch_advice_reference | 016 | E1EDP02-QUALF (BELNR = delivery note: the line's, else BT-16) | documented: SOURCE-4 reads 016 as the delivery note that finds the goods receipt (domain text "preceding document"); added 2026-12-15 |
| item_id_qualifier | seller_item_id | 002 | E1EDP19-QUALF | documented (002 = vendor material number) |
| item_id_qualifier | standard_item_id | 003 | E1EDP19-QUALF | documented (003 = EAN); written for GTINs (scheme 0160) only |
| item_id_qualifier | buyer_item_id | 001 | E1EDP19-QUALF | domain only (001 = customer material number) |
| line_amount_qualifier | net_amount | 003 | E1EDP26-QUALF | documented (003 = net value; 005 = absolute net value, not mapped) |
| summary_qualifier | tax | 005 | E1EDS01-SUMID | domain only (005 = sales tax total) |
| summary_qualifier | tax_exclusive | 010 | E1EDS01-SUMID | documented (010 = net invoice value) |
| summary_qualifier | tax_inclusive | 011 | E1EDS01-SUMID | documented (011 = invoiced value) |
| tax_code | * | (empty) | E1EDK04/E1EDP04-MWSKZ, source `<category>/<rate>` | choice; **assumption** that SAP derives the tax code from the rate |
| unit | C62 | PCE | E1EDP01-MENEE | **assumption:** PCE is the ISO code of SAP's piece unit (T006/T006I) |
| unit | H87 | PCE | E1EDP01-MENEE | as C62. No default for XPP: Rec 20's XPP is a package code (Rec 21 PP, piece) with no documented SAP ISO equivalent, so it is a rejection until a customer maps it |
| not_carried | allowance_charge, payee, prepaid, rounding, payable, reader_warning, negative_amount, payment_terms, cash_discount, due_date, seller_collects | reject | none | choice: see "Content the inbound does not read" and "Payment terms" |
| currency | * | * | E1EDK01-CURCY | choice: ISO 4217 |
| country | * | * | E1EDKA1-LAND1 | choice: ISO 3166 alpha-2 |

### Segments and fields (the slice)
Every field name exists in `invoic02.dict.csv` (checked at bind time by `sap_idoc_encode_segment`, so a
dictionary without one fails loudly). All of them are CHAR fields there: dates are written as `YYYYMMDD`,
amounts as their decimal text without trailing zeros, never rounded.

| Segment | From the model | Fields |
|---|---|---|
| E1EDK01 | header | CURCY, BSART, BELNR |
| E1EDKA1 ×2 | seller (RS, PARTN = vendor), buyer (RE, PARTN = buyer_partner) | PARVW, PARTN, NAME1, STRAS, ORT01, PSTLZ, LAND1 |
| E1EDK02 | invoice number (009), order reference (001, if any) | QUALF, BELNR, DATUM |
| E1EDK03 | issue date (012), baseline date (024) | IDDAT, DATUM |
| E1EDK18 ×≤3 | cash discounts 1 and 2 (001, 002), net days (003) | QUALF, TAGE, PRZNT |
| E1EDK04 ×VAT rows | vat_breakdown | MWSKZ, MSATZ, MWSBT |
| E1EDP01 ×lines | lines (top-level) | POSEX (line position 1..n), MENGE, MENEE, NETWR, VPREI, PEINH and PMENE (price base quantity and its unit) |
| E1EDP02 | PO number (header order reference, else from `po_dot_item`) + PO item by the vendor's `po_item_rule`; a second one (016) with the delivery note | QUALF, BELNR, ZEILE |
| E1EDP04 | line VAT rate | MWSKZ, MSATZ |
| E1EDP19 | seller id (002, with the item name in KTEXT), buyer id (001), GTIN (003) | QUALF, IDTNR, KTEXT |
| E1EDP26 | line net amount (003) | QUALF, BETRG |
| E1EDS01 ×3 | totals.tax (005), tax_exclusive (010), tax_inclusive (011) | SUMID, SUMME |

Segment order inside an IDoc follows the structure's `nr` (from `sap_idoc_structure`), not a
hard-coded list; `ord` is `nr(top) * 10^12 + instance * 10^6 + nr(child) * 10^3 + child instance`.
SEGNUM/PSGNUM/HLEVEL come from `sap_idoc_number`, which `invoice_to_invoic02` calls with a
parenthesised query over `__erpl_edi_invoic02_segments` text built from quoted literals (erpl_idoc's
argument rule; the arguments are SQL-quoted, so no user value reaches SQL unquoted).

### Rejections, never truncation
A rejection is an invoice-level verdict with reasons: a mapping gap, a non-invoice row of
`read_invoice` (`invoice.not_an_invoice`), or an encoder reason
(`… is 40 characters, the field holds 35`). By default `invoice_to_invoic02` fails when any
invoice is rejected and names `invoice_to_invoic02_rejections`; `skip_rejected := true` leaves the
rejected invoices out (and only them). A rejected invoice never yields a partial IDoc.

### Stable codes, admission and identity (2026-12-12, hands-on crew review)
- `_fields` and `_rejections` carry `code` (`mapping.missing`, `mapping.invalid`, `invoice.*`, `encode.value`; the
  table is in docs/guides/03-errors.md), `kind` and `source` (the mapping row that would settle it) and the place
  (`segnam`, `qualifier`, `seg_index`, `parent_index`). Match on the code; messages may change.
- An invoice without number, issue date, document type, currency, seller, buyer, net or gross total or amount due is
  rejected. A reader warning and an unexplained amount due are `not_carried` kinds (`reader_warning`, `payable`).
- `invoice.po_conflict`: the order the line names itself, or else the header's order reference, and the `<PO>` of a `<PO>.<item>` line reference must map to
  the same PO. The header does not win over the line: the item number belongs to the line's PO.
- At 0% VAT the category decides the tax code, not the rate, so the shipped empty `tax_code` fallback does not count
  there: the customer needs a row per category.
- Records carry `filename`, `document_index` and `number`. `document_key` numbers the rows of one call in a stable
  order. Duplicates, arithmetic beyond the line total and XSD validity stay outside the macros (guide 01 and 04).
- The kinds that grow with the customer (`vendor`, `buyer_partner`, `po_number`, `po_item`, `po_item_rule`) are joined
  per invoice instead of carried as one map per row: 10,000 invoices with 10,000 vendors take 10 s and 5 GB (before:
  out of memory at 16 GB with 1,000 vendors).
- A string is SQL only in parentheses. Everything else is a file or a name, and a name is always quoted.

### Content the inbound does not read (2026-12-12)
SOURCE-4 lists the fields the invoice inbound takes from an INVOIC02. It names no E1EDK05/E1EDP05
(allowances and charges), no payee, no prepaid or rounding amount and no rule for negative amounts. Of 144
sample invoices, 36 have document-level allowances or charges (some cancel to zero), 25 a payee and 23 a
prepaid amount. The first version of the slice dropped all of it without a word, among them the payee of
KoSIT 01.02a, one of its own test invoices.

- Each kind is a whole-invoice rejection (no segment, no field) unless the mapping's `not_carried` row says
  `accept`. Any other target rejects.
- E1EDK05 is not written instead: the segment exists, but nothing documented reads it, so writing it would
  only move the loss into SAP. A target with an exit (EXIT_SAPLMRMH_011 covers only vendor, company code and tax
  code) can get a third `not_carried` target when a customer has one.
- No lines, or top-level lines that do not add up to the line total, are always rejections: no configuration
  makes such an invoice postable.
- Not rejected and not written, because they do not change what is posted or paid: notes, attachments, delivery,
  bank accounts, preceding invoices, VAT in the tax currency. `invoice_to_invoic02_omitted` lists them (below).

### Payment terms (2026-12-15)
SOURCE-4: E1EDK03 024 fills the baseline date (ZFBDT), E1EDK18 001/002 the days and percentages of the two cash
discounts (ZBD1T/ZBD1P, ZBD2T/ZBD2P), 003 the net days (ZBD3T). If E1EDK18 has no values, the inbound takes the
vendor's terms. Writing only the due date would therefore still pay by the vendor's terms; until 2026-12-15 the
slice wrote neither, without a word, although 61 of 134 sample invoices give their terms only as text.

- Baseline date = issue date, net days = due date - issue date. The discount days of EN 16931 and XRechnung count
  from the issue date too.
- Discounts only from the XRechnung form (BR-DE-18, `#SKONTO#TAGE=n#PROZENT=p#[BASISBETRAG=b#]`). Free text is never
  parsed: "3% Skonto innerhalb 10 Tagen bis 15.03.2018" is not machine-readable with certainty. `PROZENT=0.00` is the
  net term. `#VERZUG#` (default interest) is ignored.
- Rejections (`not_carried`, default `reject`): `payment_terms` (text, no due date, no 0 % term), `cash_discount`
  (a discount in the remaining text, recognised by `%`, Skonto, Prozent, percent, escompte, discount; a basis amount;
  more than two; days beyond the net days), `due_date` (on or before the issue date: whether SAP reads 0 days as a
  value is undocumented; `accept` writes 0), `seller_collects` (UNCL 4461 48, 49, 54, 55, 59: card and direct debit;
  SAP would pay again). Credit notes (BSART CRME) are exempt from these four.
- A customer who pays by the vendor's terms empties the qualifier rows and accepts the kinds (guide 04).

### What the IDoc leaves out (2026-12-15)
`invoice_to_invoic02_omitted(invoices, mapping := NULL)`: one row per piece of content the IDoc does not carry
(`document_key, filename, document_index, number, line, kind, content`): bank accounts, notes, preceding invoices,
attachments, delivery, period, tax point, references other than the PO, other parties, the tax representative, the
VAT total in the tax currency, payment reference and mandate, text terms beside written ones, and per line notes,
sub-lines, non-GTIN item ids, periods and references; plus every `not_carried` kind the mapping accepts. Not listed:
party contacts and further address lines, item descriptions, classifications and attributes, gross prices, line
allowances (already in the net amount). It reads the same relation as `_fields`, through the internal
`__erpl_edi_invoic02_content`, so both always agree.

### Lazy binding and the error without erpl_idoc
The macros are registered from C++ (`DefaultTableMacro`), which does not bind the body at load: in
DuckDB 2.0.1 a SQL `CREATE MACRO` *does* bind its body and would fail without erpl_idoc. The
erpl_idoc-dependent macros start with `FROM __erpl_edi_require_extension('erpl_idoc', '<macro>')`,
a table function whose bind throws `<macro> needs the erpl_idoc extension: INSTALL erpl_idoc FROM
community; LOAD erpl_idoc;` when it is not loaded. DuckDB binds the FROM clause left to right and
CTEs on use (checked on 2.0.1), so this error comes before any "function does not exist".

### Tests and CI
- `test/sql/invoic02_fields.test`: no erpl_idoc, committed samples only; runs everywhere (CI).
  Oracle: `codegen/golden_xpath.py --detail` → the golden file `test/data/golden/invoic02_detail.csv` (lxml).
- `test/sql/invoic02_records.test`: `require-env ERPL_EDI_IDOC_EXT_DIR`, then `SET extension_directory`;
  `LOAD erpl_idoc`. Dictionary and tree: `test/data/committed/idoc`.
  `make idoc_extension` INSTALLs the signed community build into `build/erpl_idoc_ext` (a bare
  downloaded file is refused: LOAD needs the `.info` that records the community repository), and
  edi.mk exports the variable when it is there. Without it the file is skipped in an ad-hoc run; CI and
  `make gate` install erpl_idoc and set `ERPL_EDI_REQUIRE_IDOC=1`, which fails instead. `require erpl_idoc` is not used because the 2.0.1 runner fails, not skips, on an
  extension it does not know.

### Partners, units and PO items are the sender's mapping (user decision 2026-12-11)
- **vendor / buyer_partner** (E1EDKA1-PARTN of RS / RE). Source: the party's identifiers as `<scheme>:<id>`:
  `VAT:<vat id>`, `<scheme>:<legal id>` (`LEGAL:` without a scheme), `<scheme>:<id>` per further id (`ID:`
  without a scheme), `TAX:<tax number>`, tried in that order; then a `*` row. A `*` target never passes the
  raw id through. No row: rejection listing the ids tried. The default has no rows for either kind, so the
  default mapping rejects every invoice: a customer must name its partners.
- **unit**: UN/ECE Rec 20 → SAP ISO code, rows only (no pass-through). Defaults C62 and H87 → PCE.
- **po_item_rule** (E1EDP02-ZEILE, 6 characters). Source: the SAP vendor number (after the vendor mapping),
  else `*`. Target: a comma-separated list of rules, tried in order:
  - `as_is`: the reference is 1-6 digits;
  - `po_dot_item`: `<PO>.<item>`: the item is the 1-6 digits after the last dot, the PO number (E1EDP02-BELNR)
    the part before it when the invoice header has no order reference;
  - `lookup`: a `po_item` row whose source is the reference.

  An unknown rule name is a rejection. A reference no rule resolves is a rejection saying the line needs
  matching against the purchase order's items by material and quantity. That matching reads SAP (EKPO) and
  belongs to the gateway runtime; erpl_edi does not do it.

- **po_number** (E1EDK02 QUALF 001 and E1EDP02-BELNR; user decision 2026-12-12 after the a4h end-to-end run,
  where KoSIT 01.10a quoted its customer's reference `Dummywert`). The *quoted* PO number is the invoice's
  order reference (BT-13), else the `<PO>` part `po_dot_item` takes from a `<PO>.<item>` line reference
  (BT-132; EN 16931 has no line-level PO number). Source: `<vendor>|<quoted>`, tried as vendor|quoted,
  `*`|quoted, vendor|`*`, `*`|`*`. Target: the SAP PO number, or `*` to keep the quoted value (the vendor
  quotes the customer's own numbers). No row: rejection; the quoted reference is never written as BELNR by
  default. The default mapping has no rows.

  Interplay:
  - `po_dot_item` splits a line reference into a quoted PO and an item; the PO part then goes through
    `po_number` like a header reference, the item through `po_item_rule` as before. A header reference wins
    over the PO part of a line reference.
  - BELNR and ZEILE are resolved independently: an unmapped PO number rejects the invoice even when the item
    resolves, and an unresolved line reference rejects it even when the PO number is mapped.
  - No line reference (01.10a): E1EDP02 carries the mapped PO with an empty ZEILE. Finding the item (material,
    quantity against EKPO) is left to SAP's inbound processing or the gateway runtime.
  - A `lookup` item without any quoted PO gives an E1EDP02 with ZEILE and no BELNR.

**Why `po_dot_item` for KoSIT 01.01a.** Its line 1 refers to order line `6171175.1` (BT-132) and the invoice
has no header order reference (BT-13). The value reads as PO `6171175`, item `1`: a document number, a dot,
a short position number, the common shape of a "PO.line" reference. Splitting at the *last* dot keeps PO
numbers that contain dots, and the item must be 1-6 digits (ZEILE's width), so a reference that is not of
that shape does not match by accident. It is a per-vendor rule in the test mapping, not a default: whether
`1` means SAP item 00001 or the first item (00010) is the vendor's convention, which the customer knows.

## Open before a real posting
- The INVOIC02 definition is docs-derived (two transcriptions of third-party copies of SAP documentation,
  extended to release 750); confirm it with `sap_idoc_dictionary` / `sap_idoc_structure` on the target.
- The "domain only" and "assumption" rows above: what IDOC_INPUT_INVOIC_MRM reads on the target
  (vendor via RS or LF, company code via RE's PARTN, tax code from MSATZ or from a mapped MWSKZ, PCE as the
  ISO code of the piece unit).
- Whether an E1EDP02 with ZEILE but no BELNR (a `lookup` item without a PO number) is accepted.
- Whether the inbound function finds the PO item when ZEILE is empty (01.10a end to end: the a4h test set
  item 10 by hand; with po_number only the BELNR patch is gone).
- PO line matching by material and quantity (gateway runtime, reads SAP).
- POSEX is the line position 1..n (EN 16931 line ids are free text that does not fit 6 characters).
- E1IDOCENHANCEMENT and the S/4 additions to E1EDP01/02/19 are not written.

## Consequences
- erpl_edi gains no code dependency on erpl_idoc; one small table function guards the macros.
- Customers change qualifiers by editing rows; an unmapped code stops an invoice with a reason.
- `sap_idoc_number` reads its input twice, so the segments are built twice per call: acceptable for
  the slice, revisit with volume.
