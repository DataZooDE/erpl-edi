# ADR 0011: IDocs to classes, INVOIC02 first (I1)

Status: proposed, 2026-12-17. Plan box I1, approved by the owner:

> INVOIC02 → invoice first. With W1 it turns SAP billing documents into XRechnung, the most useful case for the
> mandate. Then ORDERS05, ORDRSP and DESADV01, reusing the overlay mapping pattern from src/register_idoc.cpp (ADR 0003).
> An IDoc type starts only when a definition and a sample exist. A rejected field names its record in the encoded IDoc
> (crew finding F24). Done when IDoc → class → IDoc keeps every mapped field, and an invoice still posts end to end on
> the local A4H emulation. A live S/4 test still needs a system from the owner.

Every point that needs the owner is marked **[OWNER Qn]** and collected under "Open questions".

## Context
- ADR 0003 maps the invoice class → INVOIC02 as SQL macros over erpl_idoc. The IDoc is the one an SAP *receiver* reads:
  Logistics Invoice Verification (LIV, `IDOC_INPUT_INVOIC_MRM`, SOURCE-4). It uses a mapping table
  `(kind, source, target, note)` that the customer overlays row by row.
- The other direction is a different IDoc. An SAP *sender* writes it: SD billing output (`IDOC_OUTPUT_INVOIC`,
  message INVOIC, direction 1). Its partner roles, references and qualifiers are SD's. The sample below shows them:
  - RS is the seller, with LIFNR (our number at the customer) and no PARTN.
  - AG, RE, RG and WE carry PARTN (the customer number in the seller's SAP).
  - E1EDK02 has 001 (customer PO), 002 (sales order), 012 (delivery note), 017 and 087.
  - E1EDK03 has eight dates, among them 028 (due date) and 026 (billing date).
  - E1EDK05 has conditions, E1EDP26 six item amounts.
  - E1EDK18 has `002` with PRZNT 0 as its net term (LIV reads net days from `003`).
  - The tax is US tax with jurisdiction codes.

  One INVOIC02 definition therefore carries two conventions. A reader must cover both.
- HLD §12 sketched `idoc_to_document(path, dict, structure)` as a dispatcher. BRD D15 keeps all IDoc parsing in
  erpl_idoc. ADR 0003 decided on per-type names: a table macro cannot pick its body by a value.
- What erpl_idoc offers today (functions reference of v2026.12.17, read for this ADR):
  - **Records**, in the shape `document_key, record_index, record_type, raw_record`:
    - `sap_idoc_read_raw(path, filename := true)` for flat files, globs and lists;
    - `sap_idoc_sap_records(filter)` for what SAP stored (EDIDC/EDID4, over erpl_rfc);
    - `sap_idoc_xml_to_records(xml, dict)` for IDoc-XML;
    - `invoice_to_invoic02(…)` for our own output.
  - **Long rows**, one per field: `sap_idoc_read_fields(path, dict, filename := true)` for files,
    `sap_idoc_decode_fields(rel, dict)` for a records table. Columns: `document_key, segnum, psgnum, hlevel, segnam,
    field_pos, field_name, datatype, value`.
  - **One segment's fields**: `sap_idoc_read_segment` and `sap_idoc_decode(segnam, sdata, dict)`. The segment name must
    be a constant.
  - **Control record**: `sap_idoc_read_control`, and `sap_idoc_control_fields(raw_record)` as a STRUCT.
  - Since v2026.12.17 (#95), a segment *definition* in SEGNAM (`E2EDK01005`, which a file port writes) is resolved
    to its type through the dictionary's `segdef` column, or else SAP's naming rule. `sap_idoc_read` and `_read_raw`
    still show SEGNAM as written. The build in `build/erpl_idoc_ext` (2026.12.09) does not resolve it: on the
    sample below, `sap_idoc_read_segment(…, 'E1EDK01', …)` returns 0 rows. **I1 needs erpl_idoc ≥ v2026.12.17.**
  - `sap_idoc_decode_fields` keeps no input column except `document_key`. On a records table read from several
    files, two IDocs with the same `document_key` mix (erpl_idoc request R1, decision 2).

## Scope
- **This ADR:** INVOIC02 → `invoice`, the two-way mapping table, the round trip, F24, the tests, and the A4H checks.
- **Gated by "definition and sample exist"** (decision 12): ORDERS05 → `order`, ORDRSP (message type on ORDERS05)
  → `order_response`, DESADV → `despatch_advice`. None of them meets the gate today. Each gets an addendum to this ADR
  when it does.
- **Not here:** class → ORDERS05/DESADV (writing), DELFOR02, the gateway's PO matching, sending.

## Samples and definitions that exist (2026-12-17)

| IDoc type | Definition | Sample | Gate |
|---|---|---|---|
| INVOIC02 | `test/data/committed/idoc/invoic02.dict.csv` (442 fields), `.structure.csv` (29 segments), `.qualifiers.csv`. Docs-derived, release 750, unconfirmed against a live S/4 (FIXTURE-SOURCES §9). The same layout under Z names is on A4H as ZINVOIC02, compared field by field (erpl-sap-demo `idoc/`). | (1) **blueseer `sf/edi/sampledata/ACME_IDOC_INVOIC02out.txt`** (MIT; SHA-256 `cffa28d1…4b72`). This is X5 of §9, cited there but not committed. It is a real SD billing output: DOCREL 750, direction 1, CIMTYP `ZINVOIC02_EXT`, segment definitions in SEGNAM, 111 records. It is an **excerpt**: SEGNUM runs to 379 with gaps, E1EDS01 001 says 11 items and the file has 2, and the lines (781.31) do not add up to the net total (7349.68). It is USD with US jurisdiction tax. (2) Our own output: `invoice_to_invoic02` over the committed e-invoices, made at test time. (3) The IDocs A4H stored in the e2e runs, read with `sap_idoc_sap_records`. These are our output too, but taken from SAP's EDID4. | **met** (one independent, real sample) |
| ORDERS05 | **none** in this repo. Most of its segments are the same types as INVOIC02's (E1EDK01, E1EDKA1, E1EDK02/03/14/17/18, E1EDKT1/2, E1EDP01/02/19, E1EDPT1/2, E1EDS01). Missing, among others: E1EDP20 (schedule lines), E1EDK04 and E1EDP04 in ORDERS05's place, E1EDKA3, E1EDP35, E1EDPA1, E1CUREF. Candidate sources: the SAP-generated ORDERS05 XSDs X1–X3 of §9, whose licences are unstated or NOASSERTION; sapdatasheet per segment, as for DELVRY07; IDoctor DDIC files (MIT). | blueseer `ACME_IDOC_ORDERS05.txt` (MIT; `574f5fa3…0135`). **Not SAP-generated and not well-formed:** DOCREL blank, E1EDK01 without SEGNUM, PSGNUM pointing at itself, E1EDK14 QUALF `DP`, IDDAT `4`. Usable only as a hostile case. Unchecked: `Yoshiki0705/FSx-for-ONTAP-S3AccessPoints-Serverless-Patterns` `test-data/sap-erp-adjacent/sample-idoc-orders.txt`. | **not met** (no definition, no real sample) |
| ORDRSP | A message type, not a basic type: it runs on ORDERS05. The definition is ORDERS05's. | **none** found. The committed `test/data/committed/edinet/edifact.ORDRSP.edi` is an EDIFACT (BDEW) file, not an IDoc. | **not met** |
| DESADV01 | **none**. S/4 sends message type DESADV on DELVRY03/05/07; DESADV01 is the old basic type **[OWNER Q7]**. A *reduced* DELVRY07 (10 segments, 256 fields, from sapdatasheet; occurrences invented) is in erpl-sap-demo `idoc/delvry07.{dict,structure}.csv`. | **none** of DESADV01. Related: blueseer `ACME_IDOC_SHIPMNT02out.txt` (MIT, SHPMNT05 with E1EDL20/24 delivery segments, a real SAP output; shipment, not DESADV). A4H's ZDELVRY07 SHPORD outbound IDocs, from our own emulation. | **not met** |

## Surface

```text
-- an SD billing IDoc file (or a glob, or a records table) → rows shaped exactly like read_invoice
SELECT number, issue_date, buyer.name, totals.payable, status, warnings
FROM invoic02_to_invoice('inbox/billing/*.idoc', 'invoic02.dict.csv', mapping := 'my_map');

-- the seam: one row per non-blank field of every record, with the model path it fills, or the reason it does not
SELECT segnum, segnam, qualifier, field_name, value, target, code
FROM invoic02_to_invoice_fields('inbox/billing/0012345678.idoc', 'invoic02.dict.csv');

-- SAP billing → XRechnung (W1): complete what an INVOIC02 cannot carry from master data, check, write
CREATE TABLE inv AS
SELECT i.* REPLACE (c.leitweg_id AS buyer_reference,
                    struct_update(i.buyer, electronic_address := {'scheme': 'EM', 'id': c.einvoice_mail}) AS buyer)
FROM invoic02_to_invoice('out/billing.idoc', 'invoic02.dict.csv', mapping := 'my_map') i
JOIN customers c ON c.kunnr = i.buyer.ids[1].id;
SELECT number, unnest(check_invoice(inv, 'xrechnung')) FROM inv;
COPY (FROM inv) TO 'xrechnung/' (FORMAT xrechnung);

-- F24: a reviewed or edited fields relation back to records
CREATE TABLE recs AS FROM invoic02_fields_to_records('reviewed_fields', 'invoic02.dict.csv', 'invoic02.structure.csv',
                                                     control := {...});
```

| Macro | Returns | Needs erpl_idoc |
|---|---|---|
| `invoic02_to_invoice(idocs, dict, mapping := NULL, encoding := 'utf-8')` | `read_invoice`'s columns, in its order. `format` is `'idoc'`, `syntax` is the control record's IDOCTYP, `version` is DOCREL. `document_index = document_key − 1`. `envelope` is filled from EDI_DC40 (decision 9). `status`, `warnings` and `error` follow CONTRACTS §4. | yes |
| `invoic02_to_invoice_fields(idocs, dict, mapping := NULL, encoding := 'utf-8')` | `filename, document_key, docnum, segnum, psgnum, segnam, qualifier, field_name, value, target, code, kind, source, message` | yes |
| `invoic02_field_map()` | the shipped field contract of both directions: `segnam, qualifier_kind, qualifier_source, field_name, target, bt, direction, rule, note` (decision 4) | no |
| `invoic02_fields_to_records(fields, dict, structure, control := NULL)` | records in `sap_idoc_read_raw` shape, from a relation with the columns of `invoice_to_invoic02_fields` (F24, decision 11) | yes |
| `invoice_to_invoic02_fields`, `_rejections` (existing) | gain `segnum`, the record number the field has in the encoded IDoc (decision 11) | `_rejections` only |

`idocs` follows the argument rule of erpl_idoc and ADR 0003:
- A text ending in `.idoc`, `.txt` or `.dat`, a glob, a list, or a path with a directory is read with
  `sap_idoc_read_raw(…, filename := true, encoding := …)`.
- Any other text is the name of a table or view in the records shape. It may also have a `filename` column. It may
  hold any mix of the records sources listed under Context.
- IDoc-XML goes through `CREATE TABLE r AS FROM sap_idoc_xml_to_records('x.xml', dict)` first: one recipe, no second
  input path.

## Decisions

1. **Per-type table macros over erpl_idoc, named after the pair: `invoic02_to_invoice`.** The name mirrors
   `invoice_to_invoic02`.
   - Not `read_invoice('x.idoc')`. The core would need an IDoc parser, and D15 keeps that in erpl_idoc. It would
     also need a dictionary per call, because a site's segment layout (release, extension, Z names) is not ours to
     ship.
   - Not a generic `idoc_to_document` (HLD §12), for the reason ADR 0003 gives. It can become a thin dispatcher once
     two pairs exist.
   - The macros are registered from C++ (`DefaultTableMacro`) behind `__erpl_edi_require_extension`, as in
     ADR 0003.
   - Output shape: the body ends in `UNION ALL BY NAME SELECT * FROM read_invoice([]::VARCHAR[], allow_empty := true)`.
     So the columns and types are read_invoice's, and every consumer works unchanged: `check_invoice`,
     `COPY (FORMAT xrechnung)`, `invoice_to_invoic02` and stored tables (ADR 0004).
2. **Input: records, decoded to long rows; one record is one group.**
   - The body reads the input as records and decodes them with `sap_idoc_decode_fields`.
   - It pivots per record with `max(value) FILTER (field_name = …)` grouped by `(filename, document_key, segnum)`.
     The control record comes from `sap_idoc_control_fields`.
   - Long rows are used, not `sap_idoc_decode` per segment: the long form is also the seam (decision 8), and one
     decode covers every segment, the unknown ones included.
   - **erpl_idoc request R1:** `sap_idoc_decode_fields` should keep every other column of `rel`, as
     `sap_idoc_number` does. Without it, a records table from a glob mixes IDocs of different files.
   - Until R1 ships, the macro decodes one IDoc at a time: it joins the records with `sap_idoc_data_fields`
     (segnam, segnum, psgnum, sdata). It resolves a definition to its type through the dictionary's `segdef`, else
     SAP's naming rule (`E2xxxx###` → `E1xxxx`), as erpl_idoc #95 does. It decodes with `sap_idoc_decode` per
     segment type.
   - Values are read as text (`typed := false`). Every INVOIC02 field is CHAR in the dictionary, and the value must
     stay exactly as written (decision 7).
3. **One mapping table for both directions.** ADR 0003's table gets one optional column, `direction`:
   - `both` (the default; also the value when the column is missing), `out` (class → IDoc only) or `in` (IDoc → class
     only);
   - forward lookups use `both` and `out` rows and must be unique per `(kind, source)`, as today;
   - reverse lookups use `both` and `in` rows and must be unique per `(kind, target)`;
   - two such rows sharing a target stop the reverse query with `mapping.ambiguous`, naming the mapping and both rows.
     A forward-only call does not check it.

   Adding the column changes nothing for existing mappings. How each kind inverts:

   | kind | inverse | default rows added |
   |---|---|---|
   | `*_qualifier`, `partner_role`, `document_type` | exact: code → concept. Unique targets are already enforced for the qualifier kinds | `partner_role delivery → WE` (in), `reference_qualifier sales_order_reference → 002` (in), `reference_qualifier despatch_advice_reference → 012` (in), `date_qualifier due_date → 028` (in), `date_qualifier billing_date → 026` (in). Domain grade (qualifiers.csv), not documented for LIV |
   | `currency`, `country` (`* → *`) | identity | — |
   | `unit` | exact `in`/`both` row, else pass-through. A code outside Rec 20 is reported by `check_invoice` as `write.code` | `unit C62 → PCE` becomes `out`, so PCE → H87 is unique |
   | `tax_code` (`<category>/<rate>` → MWSKZ) | exact row → category and rate. Empty MWSKZ, or one without a row: rate from MSATZ, category `S` when the rate is above 0. **At 0 % the category is unknown**: `mapping.missing` (kind `tax_code`, source the MWSKZ) | — |
   | `vendor`, `buyer_partner` (party key → PARTN) | exact row → the key gives the identifier: `VAT:` → `vat_id`, `LEGAL:`/`<scheme>:` → `legal_id`/`ids`, `TAX:` → `tax_number`. A `*` row cannot be inverted. Without a row the PARTN becomes `ids[{scheme: NULL, id: PARTN}]`, with `map.assumed` info | — |
   | `po_number` (`vendor|quoted` → PO) | exact row → the quoted reference. Target `*` is the identity | — |
   | `po_item_rule` | `as_is`: ZEILE as written becomes the line reference. `po_dot_item`: `<quoted PO>.<ZEILE>`. `lookup`: the `po_item` row's source | — |
   | `not_carried` | none: forward only | — |
   | new `condition` (in) | KSCHL → `charge:<UNCL 7161 code>`, `allowance:<UNCL 5189 code>` or `skip` (a subtotal line) | none. Every E1EDK05 without a row is `map.not_carried` *warning*, and the totals check then shows the gap **[OWNER Q9]** |
   | new `text_id` (in) | TDID → UNCL 4451 subject code, or `*` (a note without a code) | none. Internal texts do not reach an invoice by default **[OWNER Q13]** |
   | new `payment_means` (in) | `*` → UNCL 4461 code for the E1EDK28 accounts | none **[OWNER Q3]** |

4. **One field contract for both directions: `invoic02_field_map()`.**
   - The forward body is not rewritten as table-driven. Its rules do not reduce to "one field ↔ one path": PO
     splitting, payment terms, `not_carried`.
   - The reverse is not written freehand either, or the two would drift.
   - The shipped field map holds one row per `(segnam, qualifier, field)`: the model path, the BT, the direction and
     the value rule (`text`, `decimal`, `date`, `code:<kind>`, `derived`).
   - The reverse macro reads it. Two tests hold the forward to it:
     - every row of `invoice_to_invoic02_fields` has a field-map row with direction `both` or `out`;
     - every `both` row is written by the forward for some committed sample.

   The INVOIC02 rows are the tables in "INVOIC02 mapping" below.
5. **Which partner is the buyer.**
   - Buyer: RE, else AG. Seller: RS, else LF. Deliver-to (BG-13): WE. **[OWNER Q2]**: AG (sold-to) or RE (bill-to)
     as BG-7 in SD billing.
   - RG (payer) and an AG next to an RE are `map.not_carried` info. They do not go to `other_parties`: there they
     would make every XRechnung COPY fail with `write.not_carried`.
6. **Payment terms.**
   - Due date (BT-9): E1EDK03 028; else the baseline date (024, else the issue date) plus the net days. Net days come
     from the E1EDK18 term whose PRZNT is 0 or blank. That is `003` in LIV's convention and `002` in the sample.
   - Each E1EDK18 with PRZNT above 0 (at most two) becomes a line `#SKONTO#TAGE=n#PROZENT=p.pp#` in `payment.terms`.
     This is the form ADR 0003 reads back and XRechnung requires (BR-DE-18).
   - Days are counted from the baseline date. A baseline date other than the issue date shifts the days, with
     `map.assumed` info.
   - ZTERM_TXT is `map.not_carried` info. Free text with `%` would make the forward reject the invoice as
     `cash_discount` again.
   - 028 and baseline + net days that disagree: 028 is kept, with `map.due_date`.
7. **Values as written; no rounding; a bad value names its record.**
   - Decimals: SAP text (`68.000`, `12-` with a trailing minus, `1.00000`). The point is the only separator; blank
     means absent.
   - Dates: `YYYYMMDD`; `00000000` and blank mean absent.
   - Text: right-trimmed only, so `ACME    #3205` keeps its inner spaces.
   - Identifiers stay text: POSEX `000010`, ZEILE `000001`, GTIN `00099999999999`.
   - A value that does not parse is NULL plus `map.value` with `location` `record 83 E1EDP26 003 BETRG`: the SEGNUM,
     the segment type, the qualifier and the field. This is the "rejected field names its record" half of F24
     (decision 11).
   - A first value wins over a repeated one (`map.repeated`, with both records named), as ADR 0006 decision 8.
8. **Nothing is lost silently.** `invoic02_to_invoice_fields` returns one row per non-blank field of every record,
   including segments the dictionary does not know.
   - Each row has a `target` (a model path, or `derived:<rule>` when it feeds a computed value) or a `code`:
     `map.not_carried` (info, or warning where totals may change), `map.value`, `map.repeated` or `mapping.*`.
   - `invoic02_to_invoice` turns the codes into `warnings` and folds `map.not_carried` per segment and qualifier
     with a count, as EDI does (guide 03).
   - A test proves the count: non-blank fields of `sap_idoc_read_fields` = rows of `_fields`.
   - Segments the dictionary does not know (extension segments such as `ZE1EDK81` in the sample) appear once per
     record, with the trimmed SDATA in `value` and `map.not_carried` warning.
9. **Identity and envelope.**
   - `filename` and `document_key` come from the records. `document_index` is `document_key − 1`.
   - `envelope.sender` is `{scheme: SNDPRT, id: SNDPRN}`, `receiver` is `{RCVPRT, RCVPRN}`, `control_reference` is
     DOCNUM, `prepared_at` is CREDAT + CRETIM, and `test` is TEST = `X`.
   - ADR 0004's consequence ("`envelope` is filled by EDIFACT and X12 only") becomes "… and IDocs". This is
     additive.
   - `raw` (with `include_raw`) is not offered. The records are the raw form, and the user already has them.
10. **Status and rules (CONTRACTS §4, guide 03 namespaces).**
    - `status`:
      - `not_an_invoice`, with `read.not_an_invoice`, when MESTYP is not INVOIC or IDOCTYP is not INVOIC02;
        extensions (CIMTYP) are accepted;
      - `warning` for any non-info warning;
      - `ok` needs number, issue date, currency, seller, buyer, one line and a gross total; otherwise `map.missing`
        with the column as location.
    - Rules: `map.value`, `map.repeated`, `map.missing`, `map.not_carried`, `map.other_tax`, `map.totals`,
      `map.due_date`, `map.assumed`, `read.not_an_invoice`, `mapping.missing`, `mapping.invalid`, and the new
      **`mapping.ambiguous`**.
    - `map.other_tax`: an E1EDK04/E1EDP04 with TXJCD (US jurisdiction tax), or several E1EDP04 under one line. The
      tax is not VAT (ADR 0004 decision 8).
    - `map.totals` compares the sum of the lines, allowances, charges and tax with E1EDS01 010/005/011. The stated
      values are kept.
    - A damaged file is not a row. erpl_idoc's reader stops the query, naming the file and the byte, as for all its
      readers. The guide shows `lenient`.
11. **F24, both halves.** The recorded F24 (crew run 20261212_174253) is "no public step from a fields relation to
    records". The plan's wording is "a rejected field names its record in the encoded IDoc" **[OWNER Q1]**. Both are
    done:
    - **Reading:** every warning names its record (decision 7), and `_fields` carries `segnum` and `psgnum`.
    - **Writing:** `invoice_to_invoic02_fields` and `_rejections` gain `segnum`, the record number the field has, or
      would have, in the encoded IDoc. `_fields` computes it from the same `ord` that `__erpl_edi_invoic02_segments`
      gives `sap_idoc_number`. `_rejections` gets an optional `structure := NULL`, and without it `segnum` is NULL.
    - `invoic02_fields_to_records(fields, dict, structure, control)` turns a reviewed or edited fields relation into
      records. It is the body's encoding half, made public. With it E1EDK14, E1EDK18 or a Z segment no longer needs
      a copy of the macro.
12. **Gate for further types.** A type starts only when there is (a) a definition committed with sources
    (FIXTURE-SOURCES), checked by `sap_idoc_dict_validate` / `sap_idoc_structure_validate`, and (b) at least one
    sample that SAP produced, with a licence that allows committing it, or one from the owner. A hand-edited sample
    counts only next to a real one. Status today: see the table above. ORDRSP is read as ORDERS05 with MESTYP ORDRSP
    into `order_response`.
13. **Names on the wire.** A4H's types are ZINVOIC02 / Z1…. Mapping the names stays with the gateway's per-target
    name map (NOTES §6). The A4H test renames in a view: `sap_idoc_encode_data_record` with the E1 name. **[OWNER Q6]**:
    should this become mapping kinds `idoc_type` and `segment_name`?

## INVOIC02 mapping (reverse; F = ADR 0003 writes it too)

**Control record and header**

| IDoc | Model | BT | F | Rule |
|---|---|---|---|---|
| EDI_DC40 MESTYP, IDOCTYP, CIMTYP, DOCREL | `status`, `syntax`, `version` | — | — | INVOIC / INVOIC02, else `not_an_invoice` |
| EDI_DC40 DOCNUM, SNDPRT/SNDPRN, RCVPRT/RCVPRN, CREDAT+CRETIM, TEST | `envelope.*` | — | yes | decision 9 |
| E1EDK02 009 BELNR, else E1EDK01 BELNR | `number` | BT-1 | yes | both present and different: `map.repeated` |
| E1EDK03 012 DATUM, else 026, else E1EDK02 009 DATUM | `issue_date` | BT-2 | yes (012) | |
| E1EDK01 BSART | `type_code` | BT-3 | yes | `document_type` inverse: INVO → 380, CRME → 381; else `mapping.missing` |
| E1EDK01 CURCY | `currency` | BT-5 | yes | identity |
| E1EDK01 HWAER, WKURS; E1EDK23 | — | (BT-6) | no | `map.not_carried` info: no BT-111 amount in INVOIC02 |
| E1EDK01 EIGENUINR / KUNDEUINR | `seller.vat_id` / `buyer.vat_id` | BT-31 / BT-48 | no **[OWNER Q14]** | in |
| E1EDK03 028, else 024 + net days | `due_date` | BT-9 | 024 + E1EDK18 | decision 6 |
| E1EDK03 001 | `delivery.date` | BT-72 | no | in |
| E1EDK03 011, 022, 048, others | — | — | no | info |
| E1EDK02 001 BELNR | `purchase_order_reference` | BT-13 | yes | `po_number` inverse |
| E1EDK02 002 BELNR | `sales_order_reference` | BT-14 | no | in |
| E1EDK02 012 BELNR | `despatch_advice_reference` | BT-16 | no (F: per line, E1EDP02 016) | in. In the sample, K02 012 (0091210686) ≠ P02 016 (0081210686) |
| E1EDK02 017, 087, others | — | — | no | info |
| E1EDK18 001/002/003 TAGE, PRZNT | `payment.terms` (`#SKONTO#` lines), net days → `due_date` | BT-20, BT-9 | yes | decision 6; ZTERM_TXT info |
| E1EDK04 MWSKZ, MSATZ, MWSBT | `vat_breakdown[]`: `category`, `rate`, `tax`; `taxable` derived | BT-118, -119, -117, -116 | yes | `tax_code` inverse; TXJCD → `map.other_tax` |
| E1EDK05 ALCKZ, KSCHL, KOTXT, BETRG, KPERC, KOBTR, MWSKZ/MSATZ | `allowances_charges[]` | BG-20/21: BT-92/99, -94/101, -93/100, -97/104, -98/105, -95/102 | no (F rejects, `not_carried`) | `condition` kind; without a row: warning |
| E1EDK14, E1EDK17, E1EDK29 | — | — | no | info (org data, Incoterms, foreign trade) |
| E1EDK28 ACNUM, BRNUM, ACNAM | `payment.accounts[]`: `iban` or `account_number` (by shape, ADR 0004 dec. 5), `bic` (BIC shape only), `name` | BT-84, -86, -85 | no (F lists `bank_account` as omitted) | in. ACNUM holds 30 characters, and IBANs are up to 34 |
| (none) | `payment.means_code` | BT-81 | — | `payment_means` row, else NULL **[OWNER Q3]** |
| E1EDKT1 TDID + E1EDKT2 TDLINE | `notes[]` | BG-1 | no | `text_id` row, else info |

**Partners (E1EDKA1, by PARVW through the `partner_role` inverse)**

| PARVW | Model | BT | F |
|---|---|---|---|
| RS (else LF) | `seller` | BG-4 | RS |
| RE (else AG) | `buyer` | BG-7 | RE |
| WE | `delivery.party` | BG-13 | no |
| RG, AG (next to RE), others | — | — | info |

| E1EDKA1 field | Party field | BT seller / buyer / deliver-to | F |
|---|---|---|---|
| PARTN | ids via `vendor` / `buyer_partner` inverse (decision 3) | BT-29/30/31 / BT-46/47/48 | yes |
| LIFNR (RS in SD: our number at the customer) | `ids[{NULL, LIFNR}]` | BT-29 | no |
| ILNNR | `ids[{'0088', ILNNR}]` (GLN) | BT-29 / BT-46 / BT-71 | no |
| NAME1 | `name` | BT-27 / BT-44 / BT-70 | yes |
| NAME2–4, PFACH, BNAME, IHREZ, SPRAS… | — | — | info. IHREZ of RE as BT-10? **[OWNER Q3]** |
| STRAS, STRS2 | `address.lines[1]`, `[2]` | BT-35, -36 / BT-50, -51 / BT-75, -76 | STRAS |
| ORT01, PSTLZ | `address.city`, `postcode` | BT-37, -38 / BT-52, -53 / BT-77, -78 | yes |
| REGIO | `address.subdivision` | BT-39 / BT-54 / BT-79 | no |
| LAND1 | `address.country` | BT-40 / BT-55 / BT-80 | yes |
| TELF1 | `contact.phone` | BT-42 / BT-57 | no |

**Items (E1EDP01 and children)**

| IDoc | Model | BT | F | Rule |
|---|---|---|---|---|
| E1EDP01 POSEX | `lines[].id` | BT-126 | position 1..n | **[OWNER Q5]**; a round-trip exception today |
| E1EDP01 UEPOS | `parent_line_id` | (sub-line) | no | F lists sub-lines as omitted |
| E1EDP01 MENGE, MENEE | `quantity`, `unit` | BT-129, -130 | yes | `unit` inverse |
| E1EDP26 003 BETRG, else 005, else E1EDP01 NETWR | `net_amount` | BT-131 | yes (003 and NETWR) | |
| E1EDP01 VPREI, PEINH, PMENE | `price.net`, `base_quantity`, `base_unit` | BT-146, -149, -150 | yes | no VPREI: `price.net` = net amount, `base_quantity` = quantity. Exact, no division (BT-131 = BT-129 × BT-146 / BT-149) |
| E1EDP02 001 BELNR, ZEILE | `purchase_order_reference`, `purchase_order_line_reference` | (line PO), BT-132 | yes | `po_number`, `po_item_rule` inverse |
| E1EDP02 016, else 012, BELNR | `despatch_advice_reference` (line) | — | yes (016) | |
| E1EDP02 002, E1EDP03, E1EDPA1 | — | — | no | info |
| E1EDP04 MWSKZ, MSATZ | `vat.category`, `vat.rate` | BT-151, -152 | yes | as E1EDK04 |
| E1EDP05 | — | (BG-27/28) | no | info: already in the net amount; `condition` rows can map it |
| E1EDP19 002 IDTNR, KTEXT | `item.seller_item_id`, `item.name` | BT-155, BT-153 | yes | name: 002's KTEXT, else any E1EDP19 KTEXT, else the first E1EDPT2 line, else `map.missing` |
| E1EDP19 001 IDTNR | `item.buyer_item_id` | BT-156 | yes | |
| E1EDP19 003 IDTNR | `item.standard_id {'0160', IDTNR}` | BT-157 | yes (GTIN only) | |
| E1EDP26 001, 002, 004, 010–014, E1EDP19 other QUALF, MATNR, weights, WERKS, PSTYV | — | — | no | info |

**Totals (E1EDS01 by SUMID through the `summary_qualifier` inverse)**

| SUMID | Model | BT | F |
|---|---|---|---|
| 010 | `totals.tax_exclusive` | BT-109 | yes |
| 005 | `totals.tax` | BT-110 | yes |
| 011 | `totals.tax_inclusive`, and `payable` (INVOIC02 has no prepaid or rounding amount) | BT-112, BT-115 | yes |
| — | `line_net` = sum of top-level lines; `allowances`, `charges` from E1EDK05 | BT-106, -107, -108 | derived |
| 001, 012, others | — | — | info |

## What is lossy
- **IDoc → class** drops: organisational data, Incoterms, item dates, payer, sold-to next to bill-to, conditions without
  a `condition` row, texts without a `text_id` row, ZTERM_TXT, the local currency and its rate, item amounts other
  than the net value, and extension segments. Each is a `map.not_carried` row. An unmappable 0 % tax code is
  `mapping.missing`. A non-VAT tax is `map.other_tax`.
- **IDoc → class: content INVOIC02 does not have,** which XRechnung requires:
  - the buyer reference / Leitweg-ID (BT-10, BR-DE-15);
  - the seller contact with email (BT-41..43, BR-DE-2);
  - the electronic addresses BT-34 and BT-49;
  - the payment means (BT-81, BR-DE-1).

  The user adds them from master data in SQL (Surface). `check_invoice` names each missing one. **[OWNER Q3]**
- **Class → IDoc** keeps ADR 0003's list (`invoice_to_invoic02_omitted`).

## Round trip, defined
For a set of IDocs X, let `F(X)` be the multiset of `(document, segnam, qualifier, parent segnam + qualifier +
occurrence, field_name, value)` over the fields `invoic02_field_map()` marks `both`. Values are compared by their
rule: decimals by value (`68.000` = `68`), dates as dates, text after right-trimming.

**IDoc → class → IDoc:** `F(invoice_to_invoic02(invoic02_to_invoice(X)))` = `F(X)`, with the same mapping, except:
1. POSEX. F numbers lines 1..n; X may hold `000010` **[OWNER Q5]**.
2. E1EDK18 qualifiers. X's net term `002` with PRZNT 0 comes back as `003`. The days and percentages are equal.
3. E1EDK03 028. F writes 024 plus net days instead; the due date is equal.
4. MWSKZ. A tax code without a two-way `tax_code` row comes back empty.
5. Records F never writes. These are the `in` rows, compared instead at the class level (next paragraph).

**Class → IDoc → class:** for every committed e-invoice I that encodes,
`invoice_to_invoic02_fields(invoic02_to_invoice(invoice_to_invoic02(I)))` equals `invoice_to_invoic02_fields(I)`
on `segnam, qualifier, field_name, value`. This is the "keeps every mapped field" criterion of the plan. Each
exception is listed in the test with its reason.

## Order of work (one PR, `phase/i1-idoc`; red `test:` commit before each `feat:`)
1. **Fixtures and oracle.**
   - Commit blueseer's INVOIC02 sample with its LICENSE under `test/data/committed/idoc/samples/`, plus the
     MANIFEST row (SHA-256) and the §9 row.
   - `codegen/golden_idoc.py`: a fixed-width slicer of about 60 lines over the dictionary CSV. It shares no code
     with erpl_idoc or erpl_edi.
   - The golden `test/data/golden/invoic02_read_blueseer.csv` holds segnum, segnam, field and value.
2. **Two-way mapping.** The `direction` column, reverse lookups, `mapping.ambiguous`, and the new default rows and
   kinds. Red tests: an ambiguous target, an unknown direction, and C62/H87.
3. **`invoic02_field_map()`**, and the test that holds the forward to it.
4. **`invoic02_to_invoice_fields`**, with the nothing-lost count test.
5. **`invoic02_to_invoice`**, with the hand-read story (below) and the derived samples against `golden_xpath.py`.
6. **Round trips**, both directions, over every sample.
7. **SAP billing → XRechnung** story and `make oracle`.
8. **F24:** `segnum` on the forward, then `invoic02_fields_to_records`.
9. **Docs in the same commits as the surface:** guide 04 §"From SAP", example `14_sap_billing_to_xrechnung.sql`,
   README, the plugin skill `erpl-edi-invoice-to-idoc` (renamed or extended), and guide 03 (`mapping.ambiguous`, IDoc
   locations).
10. **A4H checks** (local, under the shared A4H lock; below).
11. ORDERS05 / ORDRSP / DESADV: only through decision 12, each as an addendum.

## Tests and oracles
Expected values come from the IDoc file, read by hand or by `golden_idoc.py`, from SAP's documentation
(qualifiers.csv, SOURCE-4), or from `golden_xpath.py` over the original e-invoice. They never come from erpl_edi's
output. The files need erpl_idoc ≥ v2026.12.17 (`require-env ERPL_EDI_IDOC_EXT_DIR`, as `invoic02_records.test`).

1. **A real SAP billing IDoc, read by hand** (`test/sql/invoic02_read.test`). The blueseer sample gives:

   | Term | Expected | From |
   |---|---|---|
   | number, issue date, type | 0012345678, 2022-10-28, 380 | E1EDK02 009 (= E1EDK01 BELNR), E1EDK03 012, BSART INVO |
   | currency, PO, sales order | USD, XXXXTESTPO, 0001130235 | CURCY; E1EDK02 001, 002 |
   | seller | BLUESEER, 9999 MAINHWY RD, DILLON 292536, US, SC, phone 704-365-7300, id 0001234567 | E1EDKA1 RS (LIFNR, no PARTN) |
   | buyer / deliver-to | `ACME    #3205`, 2001 CANDID ST, DILLON 999992781, US | RE / WE |
   | due date, terms | 2022-12-31; `#SKONTO#TAGE=48#PROZENT=5.00#` | 028; 024 2022-10-28 + 64 days (002, PRZNT 0) = 2022-12-31 = 028. 48 days = 2022-12-15, the date ZTERM_TXT names |
   | line 1 | id 000010, 68 EA, net 474.37, price 474.37 per 68 EA, TRICYCLE, seller id 000000000099999991, buyer id 1311196, GTIN 00099999999999, PO line XXXX68505946 / 000001, delivery 0081210686 | E1EDP01, P26 003, P19 002/001/003, P02 001/016 |
   | line 2 | 000020, 44 EA, 306.94, BICYCLE, GTIN 00088888888888 | same |
   | totals | net 7349.68, tax 0, gross 7349.68, payable 7349.68 | E1EDS01 010, 005, 011 |
   | warnings | `map.totals` (lines 781.31 ≠ 7349.68: the excerpt); `map.other_tax` (O1 with TXJCD, four per line); `map.not_carried` for ZE1EDK81/ZE1EDP81, E1EDK14 ×8, E1EDK17 ×2, E1EDP03, E1EDP05, RG, AG; E1EDK05 ZFHF 1281.11 and the subtotal without KSCHL as warnings | hand count |
   | status | `warning` | |

   Plus: every non-blank field is accounted for (decision 8). The control record goes to `envelope`: LS/PENCLNT110 →
   KU/0009999999, DOCNUM 0000000010276229.
2. **SAP billing → XRechnung that passes KoSIT** (`make oracle`, `scripts/oracle.sh` gets an IDoc step):
   - (a) **Derived, available now.** Every committed XRechnung sample that encodes goes through
     `invoice_to_invoic02` → COPY to a file → `invoic02_to_invoice`. Master data supplies the four XRechnung terms
     INVOIC02 lacks; the test takes them from the original file. Then `check_invoice` gives `[]`,
     `COPY (FORMAT xrechnung)` writes, KoSIT 1.6.3 accepts each file, and `golden_terms.py` equals the original's
     terms on everything INVOIC02 carries.
   - (b) **SD billing.** Needs a consistent German SD billing IDoc **[OWNER Q4]**. The blueseer excerpt cannot pass:
     its totals do not add up, and its tax is not VAT. Until a real one exists, the proposal is a hand-edited
     synthetic from it, marked as in ADR 0008: EUR, two lines that add up, E1EDK04 V1 19 %, EIGENUINR and KUNDEUINR,
     E1EDK28 with an IBAN.
3. **Round trips** (`test/sql/invoic02_roundtrip.test`), both definitions above:
   - over every committed e-invoice that encodes with the test mapping of `invoic02_records.test`;
   - over the blueseer sample, with a mapping for its codes;
   - each exception asserted by name.
4. **Mistakes, by hand:**
   - an ORDERS05 file (blueseer) gives `not_an_invoice`;
   - an MWSBT of `1.234,56` gives `map.value` at `record n E1EDK04 MWSBT`;
   - a 0 % MWSKZ without a row gives `mapping.missing` `tax_code`;
   - `unit C62 → PCE` and `H87 → PCE` both `both` give `mapping.ambiguous`;
   - two E1EDK02 009 give `map.repeated` naming both records;
   - a truncated file gives erpl_idoc's error with file and byte;
   - two files with `document_key` 1 each stay apart (R1).
5. **F24:** an encoder rejection (a 40-character NAME1) names segnum, segnam, qualifier and field.
   `invoic02_fields_to_records` over unedited `_fields` gives byte-identical records to `invoice_to_invoic02`.
6. **Volume:** 10,000 IDocs from the derived set. Time and memory are reported next to ADR 0003's 10 s / 5 GB.
7. **Docs:** `make check_docs` and `make examples` run the new SQL.

## What A4H can verify, and how
- **The forward still posts.** The erpl-sap-demo e2e (`tests/live/idoc/`, `INVOIC E2E 9 ok`) runs against this
  branch's build. The criterion is status 53 and a ZFFD_RBKP document, as after ADR 0003.
- **Reading what SAP stored.** After the e2e send:
  1. `sap_idoc_sap_records(sap_idoc_sap_filter(mestyp := 'ZINVOIC', since := …))`;
  2. a view that renames Z1… to E1… (decision 13);
  3. `invoic02_to_invoice`;
  4. compare with the invoice that was sent, on `invoice_to_invoic02_fields`.

  This proves the EDID4 path (type names in SEGNAM, SAP's padding) and that SAP stored what was sent.
- **The dictionary.** `deploy.py idoc check` (`sap_idoc_dictionary(sap_idoc_params('ZINVOIC02'))` against the CSV)
  stays at 0 differences.
- **Not on A4H:**
  - SD billing output: there is no SD, no `IDOC_OUTPUT_INVOIC` and no output determination. erpl-sap-demo has
    billing documents (ZVF03, ZFFD mirrors) but no INVOIC output. Emulating `Z_FFD_IDOC_OUTPUT_INVOIC` would be our
    own reading of SD, marked [EMU], not an oracle **[OWNER Q10]**.
  - Real LIV behaviour.
  - ORDERS05 / ORDRSP (no types).
  - DESADV: only the reduced ZDELVRY07 [EMU].
- **A live S/4 check needs [OWNER Q11]:**
  - an S/4 or ECC with SD billing;
  - output type RD00 or BRF+ output with medium EDI;
  - a WE20 outbound profile (partner type KU) for INVOIC / INVOIC02;
  - a file port (WE21), or tRFC to a registered erpl server;
  - `/SAPDS/RFC_READ_TABLE2` for `sap_idoc_sap_records`;
  - a German company code with its VAT number (E1EDK01 EIGENUINR) and a customer with a Leitweg-ID;
  - for the inbound check: process code INVL, a vendor profile (LI), and POs with goods receipts.

  On that system: `sap_idoc_dictionary` and `sap_idoc_structure` for INVOIC02 confirm §9's definition, and real
  billing IDocs replace the synthetic in story 2b.

## Consequences
- Each new kind and the `direction` column are additive. Existing mappings, calls and stored tables are unchanged;
  `invoice_to_invoic02_fields` gains a column (`segnum`).
- erpl_edi still has no code dependency on erpl_idoc. It needs v2026.12.17+ and request R1. **[OWNER Q12]**: is R1
  done in the erpl-idoc session?
- The field map is a second place that describes INVOIC02. The two tests in decision 4 keep it and the forward
  body equal.
- A reverse that guesses nothing leaves XRechnung's four terms to the user's SQL. That is visible in
  `check_invoice`, never invented.

## Open questions (owner)
- **Q1** F24: the recorded finding (fields → records) and the plan's wording (a rejected field names its record) differ.
  This ADR does both (decision 11). Is that right?
- **Q2** Buyer in SD billing: RE (bill-to) or AG (sold-to) as BG-7?
- **Q3** XRechnung terms INVOIC02 lacks (BT-10, BT-34/49, BT-41..43, BT-81):
  - Do they come from the user's SQL (proposed), a `defaults :=` argument, or mapping kinds?
  - Does your SAP carry the Leitweg-ID in an IDoc field (E1EDKA1 RE IHREZ? an E1EDK02 qualifier?)?
- **Q4** A real German SD billing INVOIC02 (customer or S/4) for story 2b. Until then, is a hand-edited synthetic from
  the blueseer sample acceptable?
- **Q5** POSEX: keep 1..n, a round-trip exception, or write the line id when it is 1–6 digits? The latter changes the
  inbound IDoc.
- **Q6** Should type and segment name maps (ZINVOIC02, Z1…) be mapping kinds, or stay in the gateway's registry?
- **Q7** DESADV: the BRD's DESADV01, or DELVRY07 under message type DESADV (what S/4 sends)? ORDRSP: read as ORDERS05 +
  MESTYP?
- **Q8** ORDERS05: approve a two-way independent transcription, as for INVOIC02. Is there a source for real
  ORDERS05/ORDRSP/DESADV samples (a customer)?
- **Q9** SD conditions (E1EDK05/E1EDP05): a per-customer `condition` kind, unmapped → warning. Agreed?
- **Q10** Build an A4H SD billing output emulation (Z_FFD_IDOC_OUTPUT_INVOIC from ZFFD billing documents)? It would be
  [EMU], not an oracle.
- **Q11** A live S/4 system (list above).
- **Q12** erpl_idoc request R1 (`sap_idoc_decode_fields` keeps input columns): in the erpl-idoc session, released with
  erpl-edi?
- **Q13** Header and item texts to `notes` only through `text_id` rows (default off, because of internal texts)?
- **Q14** Should the forward also write EIGENUINR/KUNDEUINR? Whether LIV reads them is undocumented.

## Out of scope
Writing ORDERS05/DESADV, DELFOR02, sending, the gateway's PO matching, a generic `idoc_to_document` dispatcher (until
two pairs exist), and IDoc-XML as a direct input.
