# ADR 0003: edi_invoice → INVOIC02 as macros over erpl_idoc, with a mapping table

Status: proposed, 2026-12-11 (P6 slice pulled forward; HLD §12, D15, BRD FR-I1). The dictionary-free
half has red tests; the encoding half waits for a real INVOIC02 definition (see "Waiting for").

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
`sap_idoc_encode_segment`. `value` is the text of the typed value handed to the encoder: dates
`YYYY-MM-DD`, decimals as DuckDB prints them, text unchanged. Nothing is cut or rounded here:
length and precision are the encoder's (dictionary's) business, and a value that does not fit is
a rejection with the encoder's reason.

### Mapping table
`(kind VARCHAR, source VARCHAR, target VARCHAR, note VARCHAR)`, one row per conversion:
- lookup by `(kind, source)`; a `source` of `*` is the fallback for any value;
- a `target` of `*` passes the source through; an empty target means "do not write this";
- no row and no fallback: the invoice is rejected (`mapping <name> has no <kind> for '<source>'`);
- two rows for one `(kind, source)`: the query fails (`<kind> '<source>' has 2 targets`), never
  resolved by row order.

Customers copy the default (`CREATE TABLE my_map AS FROM invoic02_default_mapping()`), edit rows and
pass `mapping := 'my_map'`. In the agentic set-up the table lives next to the mapping macro in an
anofox-scenario branch and is merged with it.

Shipped default (every row carries its note; **none of the qualifier codes could be verified
against a real INVOIC02 definition yet**, so every qualifier row is noted "assumption"):

| kind | source | target | segment / field | basis |
|---|---|---|---|---|
| document_type | 380 | INVO | E1EDK01-BSART | assumption: INVO/CRME as used by MM inbound invoice processing |
| document_type | 381 | CRME | E1EDK01-BSART | assumption, as above |
| partner_role | seller | RS | E1EDKA1-PARVW | assumption: RS = invoicing party, by which SAP finds the vendor |
| partner_role | buyer | RE | E1EDKA1-PARVW | assumption: RE = bill-to party (AG = sold-to is the alternative) |
| partner_number | * | (empty) | E1EDKA1-PARTN | by design: customers map the seller's VAT id to their vendor number |
| reference_qualifier | invoice_number | 009 | E1EDK02-QUALF | assumption |
| reference_qualifier | order_reference | 001 | E1EDK02-QUALF | assumption: 001 = customer purchase order |
| date_qualifier | issue_date | 012 | E1EDK03-IDDAT | assumption: 012 = document date |
| item_reference_qualifier | order_reference | 001 | E1EDP02-QUALF (BELNR = PO, ZEILE = PO item) | assumption |
| item_id_qualifier | buyer_id | 001 | E1EDP19-QUALF | assumption: 001 = customer's material number |
| item_id_qualifier | seller_id | 002 | E1EDP19-QUALF | assumption: 002 = vendor's material number |
| line_amount_qualifier | net_amount | 003 | E1EDP26-QUALF | assumption |
| summary_qualifier | tax | 005 | E1EDS01-SUMID | assumption |
| summary_qualifier | tax_exclusive | 010 | E1EDS01-SUMID | assumption |
| summary_qualifier | tax_inclusive | 011 | E1EDS01-SUMID | assumption |
| tax_code | * | (empty) | E1EDK04/E1EDP04-MWSKZ | by design: left empty, SAP converts rate → tax code (assumption: its EDI tax-code table) |
| unit | * | * | E1EDP01-MENEE | identity: UN/ECE Rec 20 codes pass through |
| currency | * | * | E1EDK01-CURCY | identity: ISO 4217 |
| country | * | * | E1EDKA1-LAND1 | identity: ISO 3166 alpha-2 |

### Segments and fields (the slice)
Field names are SAP's segment field names as far as we know them; they are checked at bind time by
`sap_idoc_encode_segment` against the real dictionary, so a wrong name fails loudly, never silently.

| Segment | From the model | Fields |
|---|---|---|
| E1EDK01 | header | CURCY, BSART, BELNR |
| E1EDKA1 ×2 | seller (RS), buyer (RE) | PARVW, PARTN, NAME1, STRAS, ORT01, PSTLZ, LAND1 |
| E1EDK02 | invoice number (009), order reference (001, if any) | QUALF, BELNR, DATUM |
| E1EDK03 | issue date (012) | IDDAT, DATUM |
| E1EDK04 ×VAT rows | vat_breakdown | MWSKZ, MSATZ, MWSBT |
| E1EDP01 ×lines | lines (top-level) | POSEX (line position 1..n), MENGE, MENEE, NETWR, VPREI |
| E1EDP02 | header order reference + line's order_line_reference (if either) | QUALF, BELNR, ZEILE |
| E1EDP04 | line VAT rate | MWSKZ, MSATZ |
| E1EDP19 | seller id (002, with the item name in KTEXT), buyer id (001) | QUALF, IDTNR, KTEXT |
| E1EDP26 | line net amount (003) | QUALF, BETRG |
| E1EDS01 ×3 | totals.tax (005), tax_exclusive (010), tax_inclusive (011) | SUMID, SUMME |

Segment order inside an IDoc follows the structure's `nr` (from `sap_idoc_structure`), not a
hard-coded list; `ord` is `nr(top) * 10^12 + instance * 10^6 + nr(child) * 10^3 + child instance`.
SEGNUM/PSGNUM/HLEVEL come from `sap_idoc_number`, which `invoice_to_invoic02` calls with a
parenthesised query over `invoice_to_invoic02_segments` text built from quoted literals (erpl_idoc's
argument rule; the arguments are SQL-quoted, so no user value reaches SQL unquoted).

### Rejections, never truncation
A rejection is an invoice-level verdict with reasons: a mapping gap, a non-invoice row of
`read_invoice` (`not an invoice (read.not_an_invoice)`), or an encoder reason
(`… is 40 characters, the field holds 35`). By default `invoice_to_invoic02` fails when any
invoice is rejected and names `invoice_to_invoic02_rejections`; `skip_rejected := true` leaves the
rejected invoices out (and only them). A rejected invoice never yields a partial IDoc.

### Lazy binding and the error without erpl_idoc
The macros are registered from C++ (`DefaultTableMacro`), which does not bind the body at load: in
DuckDB 2.0.1 a SQL `CREATE MACRO` *does* bind its body and would fail without erpl_idoc. The
erpl_idoc-dependent macros start with `FROM __erpl_edi_require_extension('erpl_idoc', '<macro>')`,
a table function whose bind throws `<macro> needs the erpl_idoc extension: INSTALL erpl_idoc FROM
community; LOAD erpl_idoc;` when it is not loaded. DuckDB binds the FROM clause left to right and
CTEs on use (checked on 2.0.1), so this error comes before any "function does not exist".

### Tests and CI
- `test/sql/invoic02_fields.test`: no erpl_idoc, committed samples only; runs everywhere (CI).
  Oracle: `codegen/golden_xpath.py --detail` → `test/data/golden/invoic02_detail.csv` (lxml).
- `test/sql/invoic02_records.test`: `require-env ERPL_EDI_IDOC_EXT_DIR` and
  `require-env ERPL_EDI_INVOIC02_DIR`, then `SET extension_directory`; `LOAD erpl_idoc`.
  `make idoc_extension` INSTALLs the signed community build into `build/erpl_idoc_ext` (a bare
  downloaded file is refused: LOAD needs the `.info` that records the community repository), and
  edi.mk exports the variable when it is there. Without either variable the file is skipped, so CI
  does not break; `require erpl_idoc` is not used because the 2.0.1 runner fails, not skips, on an
  extension it does not know.

## Waiting for
A real INVOIC02 dictionary and segment tree (`sap_idoc_dictionary` / `sap_idoc_structure` on a
system that has the type). The a4h trial has no INVOIC basic or message type. They are never
written by hand. Until then: no `feat:` for the encoding half, and the qualifier codes stay
assumptions. To verify on the source system, besides the files: the fixed values of the domains
behind E1EDKA1-PARVW (TPAR), E1EDK02-QUALF, E1EDK03-IDDAT, E1EDP19-QUALF, E1EDP26-QUALF and
E1EDS01-SUMID (DD07L/DD07T), and which fields the inbound function reads.

## Consequences
- erpl_edi gains no code dependency on erpl_idoc; one small table function guards the macros.
- Customers change qualifiers by editing rows; an unmapped code stops an invoice with a reason.
- `sap_idoc_number` reads its input twice, so the segments are built twice per call: acceptable for
  the slice, revisit with volume.
