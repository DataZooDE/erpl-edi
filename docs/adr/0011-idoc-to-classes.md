# ADR 0011: IDocs to classes, INVOIC02 first (I1)

Status: accepted, 2026-12-17 (proposed and accepted the same day). Revised the same day after the crew review (run 20261217_161208, action items 1–8,
findings F1–F16) and the owner's decisions of 2026-12-17. Plan box I1, approved by the owner:

> INVOIC02 → invoice first. With W1 it turns SAP billing documents into XRechnung, the most useful case for the
> mandate. Then ORDERS05, ORDRSP and DESADV01, reusing the overlay mapping pattern from src/register_idoc.cpp (ADR 0003).
> An IDoc type starts only when a definition and a sample exist. A rejected field names its record in the encoded IDoc
> (crew finding F24). Done when IDoc → class → IDoc keeps every mapped field, and an invoice still posts end to end on
> the local A4H emulation. A live S/4 test still needs a system from the owner.

Decisions marked **(default, overridable)** were taken without the owner; the owner may change them before code is
written. Decisions marked **(owner, 2026-12-17)** are the owner's. One question stays open (Q11, last section).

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
- What erpl_idoc offers (functions reference of v2026.12.17):
  - **Records**, in the shape `document_key, record_index, record_type, raw_record`: `sap_idoc_read_raw(path,
    filename := true)` for files, globs and lists; `sap_idoc_sap_records(filter)` for EDIDC/EDID4 (over erpl_rfc;
    there `document_key` is the DOCNUM); `sap_idoc_xml_to_records(xml, dict)`; `invoice_to_invoic02(…)`.
  - **Long rows**: `sap_idoc_decode_fields(rel, dict)`, columns `document_key, segnum, psgnum, hlevel, segnam,
    field_pos, field_name, datatype, value`.
  - **Encoding**: `sap_idoc_encode_segment(segnam, values, dict)` and `_error`, `sap_idoc_encode_data_record`,
    `sap_idoc_encode_control`, `sap_idoc_number(rel, structure)`.
  - Since v2026.12.17 (#95) a segment *definition* in SEGNAM (`E2EDK01005`, as a file port writes it) reads as its
    type in the dictionary-driven functions.

### Probed (2026-12-17)
Run with erpl-idoc's own `build/release/duckdb` (DuckDB v1.5.6, erpl_idoc at `1ccccba`, which contains #95) and with
DuckDB v2.0.1 plus erpl_idoc from the community repository. Inputs: the blueseer sample as `a.idoc`, and a copy
`b.idoc` with `BLUESEER` replaced by `OTHERSEL`. The source reads are from erpl-idoc at tag v2026.12.17.
1. **`document_key` is per file.** `sap_idoc_read_raw('in/*.idoc', filename := true)` gives `a.idoc` and
   `b.idoc` each `document_key` 1 (112 records each, 111 data records). The functions reference says the same
   ("numbers the IDocs within each file"). `sap_idoc_sap_records` uses the DOCNUM instead.
2. **`sap_idoc_decode_fields` mixes files.** Its columns are the nine above, without `filename`. Over the two files
   it gives two E1EDK01 BELNR rows and the RS NAME1s `BLUESEER` and `OTHERSEL`, all under `document_key` 1, with
   equal `segnum`s. Nothing can separate them. This is request **R1**.
3. **`sap_idoc_encode_segment` needs a constant segment name.** A segment name from a column gives
   `Binder Error: sap_idoc_encode_segment: segnam and dict must be constant (the dictionary is read once per call
   site)`. A MAP for `values` gives `values must be a STRUCT`. The source checks `IsFoldable()` on both arguments
   (`src/idoc_encode_segment.cpp:107`). `sap_idoc_encode_sdata(offsets, lengths, values)` takes columns, but it
   truncates without a check and is no substitute. Encoding any segment from a fields relation therefore needs
   request **R2**.
4. **The version is visible at bind time, but not through a function.** `sap_idoc_version(tag)` returns only
   `'erpl_idoc ' || tag`. `duckdb_extensions().extension_version` shows `v2026.12.15` for the community build and
   `1ccccba` for a local build. C++ reads the same value as
   `ExtensionManager::GetExtensionInfo(name)->install_info->version`.
5. **An old erpl_idoc gives wrong results without an error.** With the community build (v2026.12.15, which
   does not contain #95), `sap_idoc_read_segment('a.idoc', 'E1EDK01', dict)` returns 0 rows. As of today
   `INSTALL erpl_idoc FROM community` (and so `make idoc_extension`) installs that version.
6. **Unknown segments** come out of `sap_idoc_decode_fields` as one row per record: `field_name` NULL, `value`
   the SDATA, `segnam` as written (`ZE1EDK810000`).
7. **Damaged and missing input.** A glob without matches stops at bind (`sap_idoc: no files match the pattern`).
   An empty list gives 0 rows. A file under 524 bytes stops (`IDoc image too short to detect framing`). The sample
   cut at byte 3000 (LF framing) reads 4 records **without an error**, with or without `lenient`.

## Scope
- **This ADR:** INVOIC02 → `invoice`, the two-way mapping table, the round trip, F24, the tests, and the A4H checks.
- **Parked (owner, 2026-12-17):** ORDERS05 → `order`, ORDRSP → `order_response`, DESADV → `despatch_advice` stay
  behind the gate of decision 12. None meets it today (table below). The README lists them as not supported.
- **Not here:** class → ORDERS05/DESADV (writing), DELFOR02, the gateway's PO matching, sending.

## Samples and definitions that exist (2026-12-17)

| IDoc type | Definition | Sample | Gate |
|---|---|---|---|
| INVOIC02 | `test/data/committed/idoc/invoic02.{dict,structure,qualifiers}.csv` (442 fields, 29 segments). Docs-derived, release 750, unconfirmed against a live S/4 (FIXTURE-SOURCES §9). The same layout under Z names is on A4H as ZINVOIC02. | (1) **blueseer `sf/edi/sampledata/ACME_IDOC_INVOIC02out.txt`** (MIT; SHA-256 `cffa28d1…4b72`), X5 of §9, not yet committed. A real SD billing output: DOCREL 750, direction 1, CIMTYP `ZINVOIC02_EXT`, segment definitions in SEGNAM, 111 data records. An **excerpt**: SEGNUM runs to 379 with gaps, E1EDS01 says 11 items and the file has 2, and the lines (781.31) do not add up to the net total (7349.68). USD with US jurisdiction tax. (2) Our own output (`invoice_to_invoic02` over the committed e-invoices). (3) What A4H stored in the e2e runs. (4) The synthetic German SD sample of decision 14. | **met** |
| ORDERS05 | **none**. Candidate sources: the ORDERS05 XSDs X1–X3 of §9 (licences unstated), sapdatasheet, IDoctor DDIC files (MIT). | blueseer `ACME_IDOC_ORDERS05.txt` (MIT) is not SAP-generated and not well-formed: a hostile case only. | not met |
| ORDRSP | Message type on ORDERS05. | none (the committed `edifact.ORDRSP.edi` is EDIFACT). | not met |
| DESADV01 | **none**. S/4 sends DESADV on DELVRY03/05/07. A *reduced* DELVRY07 is in erpl-sap-demo `idoc/`. | none of DESADV01. | not met |

## Surface

```text
-- an SD billing IDoc file (or a glob, or a records table) → rows shaped exactly like read_invoice
SELECT number, issue_date, buyer.name, totals.payable, status, warnings
FROM invoic02_to_invoice('inbox/billing/*.idoc', 'invoic02.dict.csv', mapping := 'sd_map',
                         ignore_errors := true, allow_empty := true);

-- the seam: one row per non-blank field of every record, with the model path it fills, or the reason it does not
SELECT segnum, segnam, qualifier, field_name, value, target, severity, code
FROM invoic02_to_invoice_fields('inbox/billing/0012345678.idoc', 'invoic02.dict.csv', mapping := 'sd_map');

-- SAP billing → XRechnung (W1): complete what an INVOIC02 cannot carry from master data, check, write
CREATE TABLE inv AS
SELECT i.* REPLACE (c.leitweg_id AS buyer_reference,
                    struct_update(i.buyer, electronic_address := {'scheme': 'EM', 'id': c.einvoice_mail}) AS buyer)
FROM invoic02_to_invoice('out/billing.idoc', 'invoic02.dict.csv', mapping := 'sd_map') i
LEFT JOIN customers c ON c.kunnr = list_filter(i.buyer.ids, x -> x.scheme IS NULL)[1].id;
SELECT number, unnest(check_invoice(inv, 'xrechnung')) FROM inv;   -- an unmatched customer: BT-10 and BT-49 named
COPY (FROM inv) TO 'xrechnung/' (FORMAT xrechnung);

-- F24: a reviewed or edited fields relation back to records
CREATE TABLE recs AS FROM invoic02_fields_to_records('reviewed_fields', 'invoic02.dict.csv', 'invoic02.structure.csv',
                                                     control := {...});
```

| Macro | Returns | Needs erpl_idoc |
|---|---|---|
| `invoic02_to_invoice(idocs, dict, mapping := NULL, encoding := 'utf-8', ignore_errors := false, allow_empty := false)` | `read_invoice`'s columns, in its order (decision 9, 10). | yes |
| `invoic02_to_invoice_fields(idocs, dict, mapping := NULL, encoding := 'utf-8', ignore_errors := false, allow_empty := false)` | `filename, document_key, document_index, docnum, segnum, psgnum, segnam, qualifier, field_name, value, target, severity, code, kind, source, message` | yes |
| `invoic02_field_contract()` | the shipped field contract of both directions: `segnam, qualifier_kind, qualifier_source, field_name, target, bt, direction, rule, note` (decision 4) | no |
| `invoic02_fields_to_records(fields, dict, structure, control := NULL)` | records in `sap_idoc_read_raw` shape (decision 11) | yes (R2) |
| `invoice_to_invoic02_fields(invoices, mapping := NULL, structure := NULL)` (existing) | gains `segnum`, `psgnum`, `severity` (decision 11) | no |
| `invoice_to_invoic02_rejections(invoices, dict, mapping := NULL, structure := NULL)` (existing) | gains `segnum`, `psgnum` | yes |

`idocs` is a new role of `__erpl_edi_relation_sql` (`RelationSql` in `src/register_idoc.cpp`):
- A list, a text containing `/`, `\` or `*`, or a text ending in `.idoc`, `.txt`, `.dat` or `.edi` (any case) is
  read with `sap_idoc_read_raw(…, filename := true, encoding := …, lenient := ignore_errors)`. A bare name such as
  `0000000010276229` is a path when a file of that name exists, else a table name.
- With `allow_empty := true` the role expands a glob itself first (DuckDB's file system), and gives the empty
  records shape when nothing matches. erpl_idoc stops at bind otherwise (probe 7). In a list, the patterns that
  match nothing are left out, so one empty inbox of several reads as nothing (crew review F9).
- A query in parentheses, a table or a view is a records relation; the name may be schema-qualified (`staging.recs`,
  `"s"."t"`, `db.main.recs`; crew review F9). It may have a `filename` column and may mix the records sources listed
  under Context.
- The role dispatches by its name, not by the number of arguments (crew review F16): `idocs` takes the read options,
  the other roles take none.
- A name that is neither a file nor a table fails with both forms in the message, and suggests `'./name'`.
- IDoc-XML goes through `CREATE TABLE r AS FROM sap_idoc_xml_to_records('x.xml', dict)` first.

## Decisions

1. **Per-type table macros over erpl_idoc, named after the pair: `invoic02_to_invoice`.** The name mirrors
   `invoice_to_invoic02`.
   - Not `read_invoice('x.idoc')`: D15 keeps IDoc parsing in erpl_idoc, and a site's segment layout needs a
     dictionary per call.
   - Not a generic `idoc_to_document` (HLD §12), for the reason ADR 0003 gives. It can become a thin dispatcher once
     two pairs exist.
   - Registered from C++ (`DefaultTableMacro`) behind `__erpl_edi_require_extension`, as in ADR 0003.
   - Output shape: the body ends in `UNION ALL BY NAME SELECT * FROM read_invoice([]::VARCHAR[], allow_empty := true)`,
     so `check_invoice`, `COPY (FORMAT xrechnung)`, `invoice_to_invoic02` and stored tables (ADR 0004) work unchanged.
2. **Input: records, decoded with `sap_idoc_decode_fields`; one record is one group. erpl_idoc requests R1 and R2,
   and a version guard.**
   - The body reads the input as records, decodes them with `sap_idoc_decode_fields` (text values,
     `typed := false`), and pivots per record with `max(value) FILTER (field_name = …)` grouped by
     `(filename, document_key, segnum)`. The control record comes from `sap_idoc_control_fields`.
   - **R1 (owner, 2026-12-17: fixed in the erpl-idoc repo):** `sap_idoc_decode_fields` keeps every other column of
     `rel`, as `sap_idoc_number` does. Without it two files mix (probe 2). There is no interim bridge in erpl_edi.
   - **R2 (same erpl-idoc change, because probe 3 shows it is needed for decision 11):**
     `sap_idoc_encode_segment` and `sap_idoc_encode_segment_error` accept a segment name from a column and
     `values` as `MAP(VARCHAR, VARCHAR)`. The dictionary stays constant. Each segment type the call meets is read
     once.
   - **Version guard.** `__erpl_edi_require_extension(name, caller, min_version := NULL)` compares the loaded
     version (probe 4) with the release that ships R1 and R2. Message:
     `invoic02_to_invoice needs erpl_idoc >= v<R1 release> (loaded: v2026.12.15): FORCE INSTALL erpl_idoc FROM
     community; then restart DuckDB`. The guard has two reasons: without #95 the reader finds no E1 segments
     (probe 5), and without R1 files mix (probe 2). A version that is not `vYYYY.MM.DD` (a local build, `1ccccba`)
     passes. The tests run against such a build until the release exists. The guard is added to
     `invoice_to_invoic02`'s macros too, because `invoic02_fields_to_records` underlies them (decision 11).
   - **The guard stays, and I1 merges after the release (owner, 2026-12-17, crew review F1).** CI installs
     erpl_idoc from community, which is older than `ERPL_EDI_IDOC_MIN_VERSION` until v2026.12.18 is published, so
     the IDoc tests of this branch skip or stop there until then. That is accepted: I1 is merged only after erpl_idoc
     v2026.12.18 is published. CI is not rerouted to a local build.
   - **The public decoder only (owner, 2026-12-17, crew review F5).** The records are decoded with
     `sap_idoc_decode_fields('(SELECT filename, document_key, record_index, record_type, raw_record FROM r0 WHERE
     record_type = ''D'')', dict, encoding := …)` over a CTE of the read records, no internal function of erpl_idoc.
     erpl_idoc before PR #104 took a `(query)` argument with a `/` in it (a path in the CTE) for a file;
     v2026.12.18 reads it as a query. A session that sets `erpl_idoc_query_arguments = false` refuses query
     arguments, and with it `invoic02_to_invoice`; the error is erpl_idoc's.
3. **One mapping table for both directions, with a `direction` column (`both`, `out`, `in`).** The column is the
   last: `invoic02_default_mapping()` is `(kind, source, target, note, direction)` (owner, 2026-12-17), so its first
   four columns are the ones the mapping always had, in their order, and a fifth positional value is the direction.
   DuckDB refuses four positional `VALUES` for a five-column table (`table "t" has 5 columns but 4 values were
   supplied`), so a full copy of the default mapping that gets rows with four positional values needs the column
   list `(kind, source, target, note)`; a direction-less row then inherits as below.
   - **Two sides.** The forward side is the `both` and `out` rows. The reverse side is the `both` and `in` rows.
   - **Keys per side.** The forward key is `(kind, source)`, as today. The reverse key depends on the kind's
     orientation (table below). For concept → code kinds it is `(kind, target)`, the SAP code. For the code-keyed
     kinds (`condition`, `text_id`, `payment_means`) it is `(kind, source)`.
   - **Overlay per side.** A customer row replaces a shipped row only on the sides both rows have, by that side's key.
     An `in` row never removes an `out` or `both` row, and an `out` row never removes an `in` row.
   - **A row without a direction** (the column is missing, or NULL) inherits the direction of the shipped row with
     the same `(kind, source)`. Without such a row it is `out`. Every mapping written before this ADR therefore
     keeps meaning what it meant: guide 04's `('unit', 'XPP', 'PCE')` stays forward-only and does not compete with
     `H87 → PCE` in the reverse. A customer who wants a row in the reverse writes `in` or `both`.
   - **Checks per side.** In `FIELDS_SQL`, `m1` (`n > 1`, `:344`), `eff` (`:367`), `rows` (`:371`), `mp` and `big`
     filter to the forward side. `cls` (`:346`) lists the sources of every shipped row, including the new `in`
     concepts. Today `rows` checks unique targets only for six kinds; `item_reference_qualifier`,
     `line_amount_qualifier` and `document_type` are missing. The reverse checks every kind whose inverse is exact.
   - **Ambiguity.** For the closed kinds (`*_qualifier`, `partner_role`, `document_type`), two reverse-side rows with
     one reverse key stop the reverse query with `mapping.ambiguous`, naming the mapping and both rows. A
     forward-only call does not check it. For the open kinds (`unit`, `tax_code`, `po_number`), a code that inverts to
     two rows is `mapping.ambiguous` on that field only (a warning, value NULL). Party rows merge; see the table.
   - **Separate overlays per flow (default, overridable).** A LIV receiver mapping (vendors, input tax codes) and an
     SD sender mapping (own customers, output tax codes) are normally two tables, passed as `mapping :=` to the call
     of each flow. Guide 04 says so. The `direction` column exists for asymmetric code sets (C62/H87) and for the
     round trip, not to hold both flows in one table.

   | kind | orientation; reverse key | inverse | default rows added |
   |---|---|---|---|
   | `*_qualifier`, `partner_role`, `document_type` | concept → code; `(kind, target)` | exact: code → concept. **Exception:** E1EDK18 is classified by PRZNT, not by `payment_term_qualifier` (decision 6) | `date_qualifier`: `billing_date → 026`, `due_date → 028`, `delivery_date → 001`. `reference_qualifier`: `sales_order_reference → 002`, `despatch_advice_reference → 012`. `partner_role`: `delivery → WE`, `seller_alt → LF`, `buyer_alt → AG`. `item_reference_qualifier`: `despatch_advice_alt → 012`. `line_amount_qualifier`: `net_amount_alt → 005`. All `in`; domain grade (qualifiers.csv), not documented for LIV |
   | `currency`, `country` (`* → *`) | identity | identity | — |
   | `unit` | concept → code; `(kind, target)` | exact reverse-side row, else pass-through. A code outside Rec 20 is `write.code` in `check_invoice` | `C62 → PCE` becomes `out`, so PCE → H87 is unique |
   | `tax_code` (`<category>/<rate>` → MWSKZ) | concept → code; `(kind, target)` | exact row → category and rate. Empty MWSKZ, or one without a row: the rate from MSATZ; category `S` when the rate is above 0, with `map.assumed` info naming the MWSKZ and `S`. **At 0 % the category is unknown**: `mapping.missing` | — |
   | `vendor`, `buyer_partner` (party key → PARTN) | concept → code; `(kind, target)` | every reverse-side row of the PARTN gives its identifier: `VAT:` → `vat_id`, `LEGAL:`/`<scheme>:` → `legal_id`/`ids`, `TAX:` → `tax_number`. Two rows filling one field: `mapping.ambiguous`. A `*` row cannot be inverted. Without a row: the PARTN goes to `ids` with scheme NULL, with `map.assumed` info | — |
   | `po_number` (`vendor\|quoted` → PO) | concept → code; `(kind, target)` | exact row → the quoted reference. Target `*` is the identity | — |
   | `po_item_rule` | — | `as_is`: ZEILE as written. `po_dot_item`: `<quoted PO>.<ZEILE>`. `lookup`: the `po_item` row's source | — |
   | `not_carried` | — | none: forward only | — |
   | new `condition` (`in` only) | code → concept; `(kind, source)`; shared targets allowed | KSCHL → `charge:<UNCL 7161>`, `allowance:<UNCL 5189>` or `skip` (a subtotal) | none; an E1EDK05 without a row is a `map.not_carried` warning |
   | new `text_id` (`in` only) | code → concept; `(kind, source)`; shared targets allowed | TDID → UNCL 4451 subject, or `*` (a note without a code) | none: texts are off by default |
   | new `payment_means` (`in` only) | code → concept; `(kind, source)` | `*` → UNCL 4461 code for the E1EDK28 accounts | none |

   `ids` has a fixed order: the PARTN without a row first, then LIFNR, then the ILNNR GLN (`0088`). The W1 example
   selects the PARTN by `scheme IS NULL`, so it does not depend on the order.
4. **One field contract for both directions: `invoic02_field_contract()`.** It is a contract and a test oracle, not
   an interpreter. The name keeps it apart from `invoic02_default_mapping()`.
   - It holds one row per `(segnam, qualifier, field)`: the model path, the BT, the direction and the value rule
     (`text`, `decimal`, `date`, `code:<kind>`, `derived`).
   - At run time it only fills `target` in `invoic02_to_invoice_fields`. The reverse body is hand-written SQL, as the
     forward is. Precedence chains (RE else AG, P26 003 else 005 else NETWR, the KTEXT chain, 028 against
     baseline + net days, E1EDK18 by PRZNT) are `derived` rows.
   - The qualifiers come from the mapping. The body names concepts (`buyer`, `buyer_alt`), never codes. A test
     checks that every code the contract names has a default mapping row.
   - Tests that tie it to the code:
     - every row of `invoice_to_invoic02_fields` has a contract row with direction `both` or `out`;
     - every `both` row is written by the forward for some committed sample;
     - semantic assertions written by hand: a qualifier's meaning (E1EDK03 028 → `due_date`), a parent link
       (E1EDP26 under its own E1EDP01), a date (`20221028` → 2022-10-28) and an amount (`12-` → −12).
   - The mapping tables below are the source the contract is written from. `make check_docs` compares them with
     `invoic02_field_contract()`, so the ADR and the code cannot drift apart.
5. **Which partner is the buyer (owner, 2026-12-17).**
   - Buyer (BG-7): RE, else AG, through `partner_role buyer` and `buyer_alt`. A customer who wants AG first maps
     `buyer → AG` and `buyer_alt → RE` with direction `in`. Seller: RS, else LF. Deliver-to (BG-13): WE.
   - RG (payer) and an AG next to an RE are `map.not_carried` info. They do not go to `other_parties`: there they
     would make every XRechnung COPY fail with `write.not_carried`.
6. **Payment terms.**
   - Due date (BT-9): E1EDK03 `due_date` (028); else the baseline date (024, else the issue date) plus the net days.
     The net days come from the E1EDK18 term whose PRZNT is 0 or blank. That term is `003` in LIV's convention and
     `002` in the sample, so E1EDK18 is classified by PRZNT, not by its qualifier.
   - Each E1EDK18 with PRZNT above 0 (at most two) becomes `#SKONTO#TAGE=n#PROZENT=p.pp#` in `payment.terms`
     (ADR 0003, BR-DE-18). The days count from the baseline date. A baseline date other than the issue date shifts
     them, with `map.assumed` info.
   - ZTERM_TXT is `map.not_carried` info. 028 and baseline + net days that disagree: 028 is kept, with `map.due_date`.
7. **Values as written; no rounding; a bad value names its record.**
   - Decimals: SAP text (`68.000`, `12-` with a trailing minus, `1.00000`). The point is the only separator; blank
     means absent. Dates: `YYYYMMDD`; `00000000` and blank mean absent. Text is right-trimmed only (`ACME    #3205`).
     Identifiers stay text (POSEX `000010`, GTIN `00099999999999`).
   - **Location format:** `segnum 83 E1EDP26+003 BETRG`. That is the SEGNUM, the segment type, `+` and the
     qualifier (omitted for an unqualified segment), and the field, in the same shape as EDI's `segment 7 NAD+SU`.
     It is SEGNUM, not `record_index`. Guide 03's `location` row (`03-errors.md:25`) gets this form.
   - A value that does not parse, or parses but does not fit its column's type (`DECIMAL(19,6)` for a quantity,
     `DECIMAL(7,4)` for a rate, `DECIMAL(19,4)` for an amount; crew review F4), is NULL plus `map.value` at that
     location; the other IDocs of the batch are read as before. A first value wins over a repeated one
     (`map.repeated`, both locations), as ADR 0006 decision 8.
   - Message templates, written out in guide 03 with their remedy. A warning has no `kind`/`source` fields, so the
     message carries the statement that adds the row, ready to paste (crew review F15). It inserts into the
     caller's mapping table when `mapping :=` names one, else into `my_map` with "and pass mapping := 'my_map'":
     - `mapping.missing`: `mapping sd_map has no tax_code for MWSKZ 'O1' at 0 %; add it with its VAT category (E
       exempt, Z zero rated, AE reverse charge, K intra-community, G export, O not subject to VAT), e.g. INSERT INTO
       sd_map (kind, source, target, direction) VALUES ('tax_code', 'E/0', 'O1', 'in')`;
     - `mapping.missing` for BSART and `map.not_carried` for an E1EDK05 without a condition row likewise
       (`('document_type', '380', 'ZF2', 'in')`, `('condition', 'ZFHF', 'charge:FC', 'in')`);
     - a partner that is not read because another fills its role names that partner's code from the reverse
       mapping: `E1EDKA1+AG is not read: the buyer is the RE (partner_role buyer)` (crew review F13);
     - `mapping.ambiguous`: `mapping sd_map: unit 'PCE' inverts to C62 and H87; mark one of them 'out'`.
     - `invoic02_to_invoice_fields` keeps `kind` and `source` as columns.
8. **Nothing is lost silently.** `invoic02_to_invoice_fields` returns a row for every non-blank field of every
   record. Each row has a `target` (a model path, or `derived:<rule>`) or a `code` (`map.not_carried`, `map.value`,
   `map.repeated`, `mapping.*`), with `severity`: `map.not_carried` is info, or a warning where totals may change.
   `invoic02_to_invoice` folds `map.not_carried` per segment and qualifier with a count, as EDI does (guide 03).
   Two invariants are tested:
   - each non-blank decoded field of a known segment appears exactly once in `_fields`;
   - each data record of an unknown segment (probe 6: `field_name` NULL) appears exactly once, with its trimmed
     SDATA in `value` and a `map.not_carried` warning.

   A record of a known segment whose every field is blank (an empty E1EDKT2 text line) has no non-blank field. It
   gets one row of its own (crew review F12): `field_name` NULL, `value` `''`, `map.not_carried` info, not folded
   into `invoic02_to_invoice`'s warnings. `invoic02_fields_to_records` writes it back as a blank record, so the
   numbering of the records after it is kept.
9. **Identity and envelope.**
   - `filename` and `document_key` come from the records (R1 keeps `filename`).
   - `document_index` is `dense_rank() OVER (PARTITION BY filename ORDER BY document_key) − 1`. For a file this is
     `document_key − 1`, because erpl_idoc numbers per file (probe 1). For `sap_idoc_sap_records`, where
     `document_key` is the DOCNUM, it is an ordinal. `invoic02_to_invoice_fields` has the same column (crew review
     F8), so the two join on `(filename, document_index)`.
   - `format` is `'idoc'`, `syntax` the IDOCTYP, `version` the DOCREL, and **`profile` the CIMTYP** (NULL when
     blank). The writers ignore `profile` as a provenance column (`register_write.cpp:65`), so a user can filter
     extended IDocs without the model changing.
   - `envelope.sender` is `{scheme: SNDPRT, id: SNDPRN}`, `receiver` is `{RCVPRT, RCVPRN}`, `control_reference` is
     DOCNUM, `prepared_at` is CREDAT + CRETIM, and `test` is TEST = `X`. ADR 0004's consequence ("`envelope` is filled
     by EDIFACT and X12 only") gains "and IDocs".
   - **The writers ignore `envelope` as provenance, like `profile` (owner, 2026-12-17).** The XML writers
     (XRechnung, Peppol, UBL, CII, ZUGFeRD), KSeF, EDIFACT/X12 and `check_invoice` neither write nor report it: no
     `write.not_carried`, no note. An interchange written by `COPY … (FORMAT edifact | x12)` is addressed by the
     COPY's options, never by the row's envelope. The row keeps it, so a user can still filter or route by it.
   - There is no `raw` column (`include_raw`): the records are the raw form, and the user already has them.
10. **Status, rules and damaged input (CONTRACTS §4, guide 03 namespaces).**
    - `status`:
      - `not_an_invoice` (`read.not_an_invoice`) when MESTYP is not INVOIC or IDOCTYP is not INVOIC02;
      - `warning` for any non-info warning;
      - `ok` needs number, issue date, currency, seller, buyer, one line and a gross total; otherwise `map.missing`
        with the column as location.
    - Rules: `map.value`, `map.repeated`, `map.missing`, `map.not_carried`, `map.other_tax`, `map.totals`,
      `map.due_date`, `map.assumed`, `read.not_an_invoice`, `mapping.missing`, `mapping.invalid`, and the new
      `mapping.ambiguous`. `map.other_tax`: an E1EDK04/E1EDP04 with TXJCD, or several E1EDP04 under one line (not VAT,
      ADR 0004 decision 8). `map.totals` compares the lines, allowances, charges and tax with E1EDS01 010/005/011, and
      keeps the stated values.
    - `ignore_errors := true` reads with erpl_idoc's `lenient`. `allow_empty := true` gives zero rows for an empty
      inbox (the `idocs` role). With `ignore_errors := false` a damaged file stops the query, with erpl_idoc's
      message (file and byte). Two limits come from erpl_idoc and are documented:
      - a file it cannot frame stops the query even with `ignore_errors` (no per-file error row; noted as a possible
        later request R3, not needed for I1);
      - an LF file cut inside a record reads without an error (probe 7).

      The checks above catch the second case: a cut IDoc lacks E1EDS01 or lines, so it gets `map.missing` or
      `map.totals` and status `warning`, never `ok`.
11. **F24, both halves (default, overridable: Q1).** The recorded finding (no public step from a fields relation to
    records) and the plan's wording (a rejected field names its record) are both done.
    - **Reading:** every warning names its record (decision 7), and `_fields` carries `segnum` and `psgnum`.
    - **One segment-instance plan.** A plan of every segment instance of the forward is built before validation and
      encoding. That includes instances whose fields are rejected, and invoices that are rejected as a whole. It has
      `ord` from the structure's `nr`, and `segnum` = row number by `ord` per document, `psgnum` and `hlevel` from
      the structure. Numbering, validation, encoding and diagnostics all read this one plan. Encoder errors get their
      `segnum` from it. The plan is one internal macro (`__erpl_edi_invoic02_plan`) that both
      `invoice_to_invoic02_fields` and `invoic02_fields_to_records` call (crew review F7). Its `ord` is a list
      `[nr, seg_index, 0, qualifier rank]` (a child: `[parent nr, parent_index, nr, qualifier rank]`), so no index
      overflows into the next; a `seg_index` or `parent_index` outside 1..999999 (a SEGNUM has six digits) is a
      problem of `invoic02_fields_to_records` that names its record.
    - **The fields once (crew review F6).** `invoice_to_invoic02` computes `invoice_to_invoic02_fields` once
      (a materialized CTE), takes the rejections from it, and writes the records of the invoices without one through
      the same fields-to-records core, which does not run the encoder's check a second time.
    - **`structure := NULL`** on `invoice_to_invoic02_fields` and `_rejections`. Without it, `segnum` and `psgnum`
      are NULL, and `_fields` keeps needing no erpl_idoc. The numbering is erpl_edi's own. A test holds it equal to
      `sap_idoc_number`: for every encoded field, `_fields.segnum` = the SEGNUM in `invoice_to_invoic02`'s output.
      A rejected 40-character NAME1 gets a non-NULL `segnum`.
    - **`invoic02_fields_to_records(fields, dict, structure, control := NULL)`** has one input contract:
      - required: `document_key`, `segnam`, `field_name`, `value`; optional: `filename`;
      - plus either `segnum`/`psgnum` (used as given), or `qualifier`/`seg_index`/`parent_index` (ordered through
        the plan and `structure`);
      - other columns are ignored, so both `invoice_to_invoic02_fields` and `invoic02_to_invoice_fields` pipe in
        unchanged. A row with `field_name` NULL (an unknown segment, decision 8) is written back as its SDATA.
    - It encodes with R2 (one call, segment name from the column), so any segment in the site's dictionary works:
      E1EDK14, E1EDK18, a Z segment. Without R2 this would need one UNION branch per type (probe 3, `:778ff`), and
      Z segments could not be covered.
    - **Refactor, not a third copy:** `invoice_to_invoic02` becomes
      `invoic02_fields_to_records(invoice_to_invoic02_fields(…, structure), dict, structure, control)` plus its
      rejection check. Before the refactor, the records of the current macro over every committed sample are frozen
      as golden files (`test/data/golden/invoic02_records/`, one CSV per sample). The refactored macro must equal
      them byte for byte; equality with itself would prove nothing.
    - Column names: the shared meanings use shared names (`segnum`, `psgnum`, `severity`, `code`, `kind`, `source`).
      The forward keeps `rejection` (public since ADR 0003). The reverse has `message`, because most of its rows are
      notes, not rejections.
12. **Gate for further types.** A type starts only when there is (a) a definition committed with sources, checked by
    `sap_idoc_dict_validate` / `sap_idoc_structure_validate`, and (b) at least one sample that SAP produced, with a
    licence that allows committing it, or one from the owner. A hand-edited sample counts only next to a real one.
    When the gate opens (default, overridable): DESADV is read as DELVRY07 with MESTYP DESADV (what S/4 sends), and
    ORDRSP as ORDERS05 with MESTYP ORDRSP into `order_response`.
13. **Names on the wire (default, overridable: Q6).** A4H's types are ZINVOIC/ZINVOIC02/Z1…. The name map stays
    in the gateway's per-target registry (NOTES §6), not in mapping kinds. The A4H test adapter normalises them
    (below).
14. **The German SD sample is synthetic (owner, 2026-12-17).** A German SD billing INVOIC02 is hand-edited from the
    blueseer sample. It has EUR, two lines that add up, E1EDK04 with German VAT (19 %), DE parties with EIGENUINR and
    KUNDEUINR, and E1EDK28 with an IBAN. It is committed under `test/data/committed/idoc/samples/` and marked
    synthetic in its MANIFEST row and in FIXTURE-SOURCES, as in ADR 0008. A real file replaces it when one exists.
15. **Smaller defaults (default, overridable).**
    - **Q3:** the XRechnung terms INVOIC02 lacks (BT-10, BT-34/49, BT-41..43, BT-81) come from the user's SQL
      (Surface). There is no `defaults :=` argument and no new kinds for them; `check_invoice` names each missing one.
    - **Q5:** POSEX: the forward keeps numbering 1..n, as a named round-trip exception.
    - **Q9:** SD conditions go through the per-customer `condition` kind; an unmapped one is a warning.
    - **Q10:** no A4H SD output emulation in I1.
    - **Q13:** header and item texts reach `notes` only through `text_id` rows (off by default: internal texts).
    - **Q14:** EIGENUINR/KUNDEUINR are read in the reverse. The forward stays unchanged until LIV's behaviour is
      confirmed.

## INVOIC02 mapping (reverse; F = ADR 0003 writes it too)
Codes in this section are the default mapping rows' targets; the body names the concepts (decision 4).

**Control record and header**

| IDoc | Model | BT | F | Rule |
|---|---|---|---|---|
| EDI_DC40 MESTYP, IDOCTYP, DOCREL, CIMTYP | `status`, `syntax`, `version`, `profile` | — | — | INVOIC / INVOIC02, else `not_an_invoice` |
| EDI_DC40 DOCNUM, SNDPRT/SNDPRN, RCVPRT/RCVPRN, CREDAT+CRETIM, TEST | `envelope.*` | — | no | decision 9; the forward's control record comes from `control :=`, not from `envelope` |
| E1EDK02 009 BELNR, else E1EDK01 BELNR | `number` | BT-1 | yes | both present and different: `map.repeated` |
| E1EDK03 012 DATUM, else 026, else E1EDK02 009 DATUM | `issue_date` | BT-2 | yes (012, E1EDK02 009) | |
| E1EDK01 BSART | `type_code` | BT-3 | yes | `document_type` inverse: INVO → 380, CRME → 381; else `mapping.missing` |
| E1EDK01 CURCY | `currency` | BT-5 | yes | identity |
| E1EDK01 HWAER, WKURS; E1EDK23 | — | (BT-6) | no | info |
| E1EDK01 EIGENUINR / KUNDEUINR | `seller.vat_id` / `buyer.vat_id` | BT-31 / BT-48 | no | in (Q14) |
| E1EDK03 028, else 024 + net days | `due_date` | BT-9 | 024 + E1EDK18 | decision 6 |
| E1EDK03 001 | `delivery.date` | BT-72 | no | in |
| E1EDK03 011, 022, 048, others | — | — | no | info |
| E1EDK02 001 BELNR | `purchase_order_reference` | BT-13 | yes | `po_number` inverse |
| E1EDK02 002 BELNR | `sales_order_reference` | BT-14 | no | in |
| E1EDK02 012 BELNR | `despatch_advice_reference` | BT-16 | no (F: per line, E1EDP02 016) | in |
| E1EDK02 017, 087, others | — | — | no | info |
| E1EDK18 TAGE, PRZNT (by PRZNT, not QUALF) | `payment.terms` (`#SKONTO#` lines), net days → `due_date` | BT-20, BT-9 | yes | decision 6 |
| E1EDK04 MWSKZ, MSATZ, MWSBT | `vat_breakdown[]`: `category`, `rate`, `tax`; `taxable` derived | BT-118, -119, -117, -116 | yes | `tax_code` inverse; TXJCD → `map.other_tax` |
| E1EDK05 ALCKZ, KSCHL, KOTXT, BETRG, KPERC, KOBTR, MWSKZ/MSATZ | `allowances_charges[]` | BG-20/21 | no (F rejects) | `condition` kind; without a row: warning |
| E1EDK14, E1EDK17, E1EDK29 | — | — | no | info |
| E1EDK28 ACNUM, BRNUM, ACNAM | `payment.accounts[]`: `iban` or `account_number` (by shape), `bic` (BIC shape only), `name` | BT-84, -86, -85 | no | in |
| (none) | `payment.means_code` | BT-81 | — | `payment_means` row, else NULL |
| E1EDKT1 TDID + E1EDKT2 TDLINE | `notes[]` | BG-1 | no | `text_id` row, else info |

**Partners (E1EDKA1, by PARVW through the `partner_role` inverse)**

| PARVW | Model | BT | F |
|---|---|---|---|
| RS (`seller`), else LF (`seller_alt`) | `seller` | BG-4 | RS |
| RE (`buyer`), else AG (`buyer_alt`) | `buyer` | BG-7 | RE |
| WE (`delivery`) | `delivery.party` | BG-13 | no |
| RG, AG next to RE, others | — | — | info |

| E1EDKA1 field | Party field | BT seller / buyer / deliver-to | F |
|---|---|---|---|
| PARTN | `vendor` / `buyer_partner` inverse, else `ids[{NULL, PARTN}]`; the WE's: `ids[{NULL, PARTN}]` | BT-29/30/31 / BT-46/47/48 / BT-71 | yes |
| LIFNR | `ids[{NULL, LIFNR}]`, after the PARTN | BT-29 / BT-46 / BT-71 | no |
| ILNNR | `ids[{'0088', ILNNR}]`, last | BT-29 / BT-46 / BT-71 | no |
| NAME1 | `name` | BT-27 / BT-44 / BT-70 | yes |
| STRAS, STRS2 | `address.lines[1]`, `[2]` | BT-35, -36 / BT-50, -51 / BT-75, -76 | STRAS |
| ORT01, PSTLZ | `address.city`, `postcode` | BT-37, -38 / BT-52, -53 / BT-77, -78 | yes |
| REGIO | `address.subdivision` | BT-39 / BT-54 / BT-79 | no |
| LAND1 | `address.country` | BT-40 / BT-55 / BT-80 | yes |
| TELF1 | `contact.phone` | BT-42 / BT-57 | no |
| NAME2–4, PFACH, BNAME, IHREZ, SPRAS… | — | — | info |

**Items (E1EDP01 and children)**

| IDoc | Model | BT | F | Rule |
|---|---|---|---|---|
| E1EDP01 POSEX | `lines[].id` | BT-126 | position 1..n | round-trip exception (Q5) |
| E1EDP01 UEPOS | `parent_line_id` | (sub-line) | no | |
| E1EDP01 MENGE, MENEE | `quantity`, `unit` | BT-129, -130 | yes | `unit` inverse |
| E1EDP26 003 BETRG, else 005, else E1EDP01 NETWR | `net_amount` | BT-131 | yes (003 and NETWR) | |
| E1EDP01 VPREI, PEINH, PMENE | `price.net`, `base_quantity`, `base_unit` | BT-146, -149, -150 | yes | no VPREI: `price.net` = net amount, `base_quantity` = quantity; no division |
| E1EDP02 001 BELNR, ZEILE | `purchase_order_reference`, `purchase_order_line_reference` | BT-132 | yes | `po_number`, `po_item_rule` inverse |
| E1EDP02 016, else 012, BELNR | `despatch_advice_reference` (line) | — | yes (016) | |
| E1EDP02 002, E1EDP03, E1EDPA1 | — | — | no | info |
| E1EDP04 MWSKZ, MSATZ | `vat.category`, `vat.rate` | BT-151, -152 | yes | as E1EDK04 |
| E1EDP05 | — | (BG-27/28) | no | info; `condition` rows can map it |
| E1EDP19 002 IDTNR, KTEXT | `item.seller_item_id`, `item.name` | BT-155, BT-153 | yes | name: 002's KTEXT, else any E1EDP19 KTEXT, else the first E1EDPT2 line, else `map.missing` |
| E1EDP19 001 IDTNR | `item.buyer_item_id` | BT-156 | yes | |
| E1EDP19 001 KTEXT, E1EDP19 003 KTEXT, E1EDPT2 TDLINE | `item.name` | BT-153 | no | the fallbacks of the E1EDP19 002 row |
| E1EDP19 003 IDTNR | `item.standard_id {'0160', IDTNR}` | BT-157 | yes (GTIN only) | |
| E1EDP26 001, 002, 004, 010–014, other E1EDP19, MATNR, weights, WERKS, PSTYV | — | — | no | info |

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
- **IDoc → class: content INVOIC02 does not have,** which XRechnung requires: BT-10 (Leitweg-ID, BR-DE-15), BT-41..43
  (BR-DE-2), BT-34/BT-49, BT-81 (BR-DE-1). The user adds them from master data in SQL (decision 15).
- **Class → IDoc** keeps ADR 0003's list (`invoice_to_invoic02_omitted`).

## Round trip, defined
**Canonical form.** For a set of IDocs X, `C(X)` is the set of `(document, path, contract row, value)` over the
contract rows with direction `both`, where:
- `document` is `(filename, document_key)`;
- `path` is the segment's type, qualifier and occurrence among its siblings of that type and qualifier, prefixed by
  its parent's path (an E1EDP26 003 is "under E1EDP01 #2");
- `value` is the value the reverse takes after its precedence and de-duplication (decision 4, 7), compared by rule:
  decimals by value (`68.000` = `68`), dates as dates, text after right-trimming.

A fallback (an item with only E1EDP26 003, which the forward writes as P26 003 *and* NETWR) and a repeated record
(collapsed by decision 7) therefore compare equal. Lines whose values were swapped do not.

**IDoc → class → IDoc**: `C(invoice_to_invoic02(invoic02_to_invoice(X)))` = `C(X)` with the same mapping.
- **Domain:** forward-encodable inputs only. Those are the derived samples (our output over every committed
  e-invoice that encodes) and the synthetic German SD sample (decision 14).
- **Named exceptions:**
  1. POSEX, numbered 1..n (Q5).
  2. The E1EDK18 net term: `002` with PRZNT 0 comes back as `003`; the days and percentages are equal.
  3. E1EDK03 028: the forward writes 024 + net days; the due date is equal.
  4. MWSKZ: a tax code without a two-way `tax_code` row comes back empty.
  5. VPREI: an item without VPREI reads its price as the net amount (the VPREI rule), so the forward then writes
     VPREI = NETWR. Found in step 7 on two KSeF files (NETWR 18 and 25.6).
  6. The seller's PARTN: an SD seller (RS) carries only LIFNR, which the reverse reads; the forward needs the vendor
     number and writes it to PARTN (synthetic sample: LIFNR 0000470815, PARTN blank → `0000470815`).
- **The mapping of the derived samples** for this round trip is the freeze mapping with the vendor rows made `both`
  (forward-only rows send PARTN back through the `*` vendor) and `not_carried reader_warning` set to `accept` (the
  reverse warns about losses the forward was told to accept). The test asserts both failures without these changes.
- **blueseer is outside the domain.** The forward rejects it. With guide 04's `sd_map` the codes are
  `not_carried:reader_warning` (its non-info reader warnings) and `not_carried:allowance_charge` (its E1EDK05). There
  is no `tax_code` rejection: the shipped `('tax_code', '*', '', 'out')` row writes an empty MWSKZ for the line
  without a VAT category (corrected in step 7). The test asserts the read (Tests 1), and asserts that
  `invoice_to_invoic02_rejections` names exactly these codes.

**Class → IDoc → class**: for every committed e-invoice I that encodes,
`invoice_to_invoic02_fields(invoic02_to_invoice(invoice_to_invoic02(I)))` equals `invoice_to_invoic02_fields(I)` on
`(document, segnam, qualifier, seg_index, parent_index, field_name, value)`. This is the plan's "keeps every mapped
field".

**In-only paths** (`in` rows, E1EDK28, E1EDK03 001, E1EDK02 002/012, WE, LF, AG, EIGENUINR) are never written by the
forward, so no round trip covers them. They are asserted against independent expected values: the hand-read table
of Tests 1, and a hand-read table for the synthetic sample.

## Order of work (one PR, `phase/i1-idoc`; red `test:` commit before each `feat:`)
0. **erpl-idoc first:** R1 and R2, released. erpl_edi's tests run against a local erpl_idoc build until the release
   exists. `make idoc_extension` installs from community, which serves v2026.12.15 today (probe 5), so it gets an
   override for the build directory.
1. **Fixtures and oracle.**
   - Commit blueseer's INVOIC02 sample and the synthetic German sample, each with its LICENSE or provenance, under
     `test/data/committed/idoc/samples/`, with MANIFEST rows (SHA-256) and §9 rows.
   - `codegen/golden_idoc.py`: a fixed-width slicer of about 60 lines over the dictionary CSV. It shares no code with
     erpl_idoc or erpl_edi. It shares the dictionary, so a test also checks one field at a literal offset taken from
     SAP's documentation, not from the CSV (E1EDK01 BELNR in SDATA). The hand-read table stays mandatory.
   - Freeze the golden records of the current `invoice_to_invoic02` (decision 11).
2. **Two-way mapping** (decision 3). Red tests:
   - an `in` overlay `('unit', 'H87', 'ST', 'in')` leaves the forward's `H87 → PCE` intact;
   - a direction-less customer `('unit', 'C62', 'PCE')` and guide 04's `('unit', 'XPP', 'PCE')` are not ambiguous in
     the reverse;
   - two `both` rows sharing a target give `mapping.ambiguous`;
   - two `condition` rows sharing `charge:FC`, and two `text_id` rows mapped to `*`, are valid;
   - an unknown direction is `mapping.invalid`.
3. **Version guard** (decision 2), with a red test against the real community v2026.12.15 build (no faked version).
4. **`invoic02_field_contract()`**, its tests (decision 4), and the "no literal code without a mapping row" test.
5. **`invoic02_to_invoice_fields`**, with the two invariants of decision 8.
6. **`invoic02_to_invoice`**, with the hand-read story and the derived samples against `golden_xpath.py`.
7. **Round trips** as defined above.
8. **SAP billing → XRechnung** story and `make oracle`.
9. **F24:** the segment-instance plan, `segnum` on the forward, `invoic02_fields_to_records`, and the refactor
   against the frozen goldens.
10. **Docs in the same commits as the surface:** guide 04 §"From SAP" (separate overlays, `direction`), guide 03
    (`mapping.ambiguous`, the `segnum … SEG+QUAL FIELD` location, message templates), example
    `14_sap_billing_to_xrechnung.sql`, the README (ORDERS05/ORDRSP/DESADV not supported), and the plugin skill.
    `make check_docs` gains the comparison of decision 4.
11. **A4H checks** (local, under the shared A4H lock; below).

## Tests and oracles
Expected values come from the IDoc file (read by hand or by `golden_idoc.py`), from SAP's documentation, or from
`golden_xpath.py` over the original e-invoice. They never come from erpl_edi's output. The files need the erpl_idoc
release with R1 and R2 (`require-env ERPL_EDI_IDOC_EXT_DIR`).

1. **A real SAP billing IDoc, read by hand** (`test/sql/invoic02_read.test`), blueseer:

   | Term | Expected | From |
   |---|---|---|
   | number, issue date, type | 0012345678, 2022-10-28, 380 | E1EDK02 009 (= E1EDK01 BELNR), E1EDK03 012, BSART INVO |
   | currency, PO, sales order | USD, XXXXTESTPO, 0001130235 | CURCY; E1EDK02 001, 002 |
   | profile | `ZINVOIC02_EXT` | CIMTYP |
   | seller | BLUESEER, 9999 MAINHWY RD, DILLON 292536, US, SC, phone 704-365-7300, id 0001234567 | E1EDKA1 RS (LIFNR, no PARTN) |
   | buyer / deliver-to | `ACME    #3205`, 2001 CANDID ST, DILLON 999992781, US | RE / WE |
   | due date, terms | 2022-12-31; `#SKONTO#TAGE=48#PROZENT=5.00#` | 028; 024 2022-10-28 + 64 days (002, PRZNT 0) = 028 |
   | line 1 | id 000010, 68 EA, net 474.37, price 474.37 per 68 EA, TRICYCLE, seller id 000000000099999991, buyer id 1311196, GTIN 00099999999999, PO line XXXX68505946 / 000001, delivery 0081210686 | E1EDP01, P26 003, P19 002/001/003, P02 001/016 |
   | line 2 | 000020, 44 EA, 306.94, BICYCLE, GTIN 00088888888888 | same |
   | totals | net 7349.68, tax 0, gross 7349.68, payable 7349.68 | E1EDS01 010, 005, 011 |
   | warnings | `map.totals` (781.31 ≠ 7349.68: the excerpt); `map.other_tax` (O1 with TXJCD); `map.not_carried` for ZE1EDK81/ZE1EDP81, E1EDK14 ×8, E1EDK17 ×2, E1EDP03, E1EDP05, RG, AG; E1EDK05 ZFHF 1281.11 and the subtotal without KSCHL as warnings | hand count |
   | status | `warning` | |

   Plus the two invariants of decision 8, and the envelope: LS/PENCLNT110 → KU/0009999999, DOCNUM 0000000010276229.
2. **SAP billing → XRechnung that passes KoSIT** (`make oracle`; `scripts/oracle.sh` gets an IDoc step):
   - (a) **Derived.** Every committed XRechnung sample that encodes goes through `invoice_to_invoic02` → file →
     `invoic02_to_invoice`. The test supplies the missing terms from the original file: the buyer reference, both
     electronic addresses, the seller contact, `payment.means_code` (from the original: the forward writes no E1EDK28,
     so a `payment_means` row has nothing to read), `payment.accounts` (BR-DE-23) and text `payment.terms` (BR-CO-25),
     and drops what `check_invoice` names as not carried: per-line PO references without an order line, CII's
     price base unit. The synthetic SD sample also drops the per-line delivery note (corrected in steps
     8 and 9; 27 of 80 samples encode, 24 pass, 3 fail on the seller VAT id that goes out through the `*` vendor and,
     for 02.05a, on allowances accepted as not carried). Then `check_invoice` gives `[]`, the COPY writes, KoSIT 1.6.3 accepts, and `golden_terms.py` equals the original on everything
     INVOIC02 carries.
   - (b) **SD billing**, on the synthetic German sample (decision 14), with the same steps and a hand-read table.
3. **Round trips** (`test/sql/invoic02_roundtrip.test`), as defined above, with each exception asserted by name and
   blueseer's rejection codes asserted.
4. **Mistakes, by hand:**
   - an ORDERS05 file (blueseer) gives `not_an_invoice`;
   - an MWSBT of `1.234,56` gives `map.value` at `segnum n E1EDK04 MWSBT`;
   - a 0 % MWSKZ without a row gives `mapping.missing`, with the message of decision 7;
   - two E1EDK02 009 give `map.repeated` naming both records;
   - a file under 524 bytes gives erpl_idoc's error; with `ignore_errors` the same (decision 10, documented limit);
   - a sample cut inside a record gives status `warning`, never `ok`;
   - `allow_empty := true` over an empty glob gives zero rows, and without it erpl_idoc's error;
   - two files with `document_key` 1 each stay apart (R1; probe 2 as the red test);
   - a bare file name without an extension is read as a file.
5. **F24:** for every encoded field, `_fields.segnum` = SEGNUM of `invoice_to_invoic02`; a 40-character NAME1 names
   segnum, segnam, qualifier and field. `invoic02_fields_to_records` over the reverse `_fields` of the synthetic sample
   and over the forward `_fields` of the derived samples; the refactored `invoice_to_invoic02` equals the frozen
   goldens.
6. **Volume:** 10,000 IDocs from the derived set. Time and memory are reported next to ADR 0003's 10 s / 5 GB.
   Measured 2026-12-17 after the crew review fixes (F6: the fields once), on the shared 32-core workstation under a
   load average of 40 to 55 from other sessions, so the times are upper bounds. The 46 invoices of the frozen goldens
   that encode, copied to 10,000 with a file name and number each; `overlay` = the goldens' mapping; one DuckDB
   process per step, peak RSS of the process:

   | step | before F6 (HEAD 782ec07) | after |
   |---|---|---|
   | `invoice_to_invoic02` (10,000 invoices → 298,866 records) | 74.1 s, 7.8 GB | 26.5 s, 5.5 GB |
   | `invoic02_to_invoice` (those 10,000 IDocs → 10,000 invoices, all `ok`/`warning`) | 28.8 s, 5.0 GB | 32.2 s, 5.1 GB |

   The earlier 12.5 s for 10,000 was taken under a lower load and is not comparable with these.

   Measured again 2026-12-18 on a quiet machine (load average about 5), HEAD 2140618, same data and steps:

   | step | default memory limit | `SET memory_limit = '4GB'` |
   |---|---|---|
   | `invoice_to_invoic02` | 6.7 s, 5.5 GB | 16.6 s, 3.9 GB |
   | `invoic02_to_invoice` | 6.8 s, 5.5 GB | 8.9 s, 4.1 GB |

   Both steps are within ADR 0003's 10 s. With DuckDB's default limit (80 % of RAM) both peak about 10 % above
   5 GB; with a 4 GB limit they stay below, the forward at 16.6 s.
7. **Docs:** `make check_docs` (including the contract comparison) and `make examples` run the new SQL.

## What A4H can verify, and how
- **The forward still posts.** The erpl-sap-demo e2e (`tests/live/idoc/`, `INVOIC E2E 9 ok`) runs against this
  branch's build: status 53 and a ZFFD_RBKP document, as after ADR 0003.
- **Reading what SAP stored.** After the e2e send:
  1. `sap_idoc_sap_records(sap_idoc_sap_filter(mestyp := 'ZINVOIC', since := …))`;
  2. a test view that normalises the control record and the segments. The control record:
     `sap_idoc_encode_control(struct_update(sap_idoc_control_fields(raw_record), mestyp := 'INVOIC',
     idoctyp := 'INVOIC02'))`. The data records: `sap_idoc_encode_data_record` with the E1 name for each Z1 name.
     Without the control-record step, decision 10 returns `not_an_invoice`;
  3. `invoic02_to_invoice`;
  4. compare with the invoice that was sent, on `invoice_to_invoic02_fields`.

  This proves the EDID4 path (type names in SEGNAM, SAP's padding) and that SAP stored what was sent.
- **The dictionary.** `deploy.py idoc check` stays at 0 differences.
- **Result, 2026-12-18** (erpl-sap-demo PR #35, `tests/live/idoc/invoic_readback.sql`, this branch at 2140618):
  IDoc 0000000000010141 status 53, document 5105702633, `INVOIC E2E 10 ok` (check 7b, payment terms, is new on
  erpl-sap-demo main); `INVOIC READBACK 4 ok`: 1 control and 19 data records, one difference in 57 fields, E1EDP02+001
  ZEILE 10, which the e2e sets itself after the forward; `deploy.py idoc check` 0 differences. SAP stores E1EDK01 at
  hlevel 1, as `invoic02.structure.csv` says. The customer's mapping rows must be `both`, and the shipped H87 unit row
  `out`, for the read-back (decision 3).
- **Not on A4H:** SD billing output (no SD, no `IDOC_OUTPUT_INVOIC`; no emulation in I1, decision 15), real LIV
  behaviour, ORDERS05/ORDRSP, DESADV.

## Consequences
- The `direction` column and the new kinds are additive. A row without a direction keeps its forward-only meaning
  (decision 3). `invoice_to_invoic02_fields` and `_rejections` gain columns and an optional argument.
- erpl_edi still has no code dependency on erpl_idoc. It needs the erpl_idoc release with R1 and R2, and its guard
  says so.
- The field contract is a second description of INVOIC02. Its tests and the `check_docs` comparison keep it, the
  forward body and this ADR equal.
- A reverse that guesses nothing silently: the one guess (category `S`) is `map.assumed`, and XRechnung's four
  missing terms are left to the user's SQL, visible in `check_invoice`.

## Open question (owner)
- **Q11** A live S/4 system. This is not a blocker for I1. It would need:
  - SD billing with output type RD00 or BRF+ output, medium EDI;
  - a WE20 outbound profile (KU) for INVOIC / INVOIC02, and a file port or tRFC to a registered erpl server;
  - `/SAPDS/RFC_READ_TABLE2`;
  - a German company code with its VAT number and a customer with a Leitweg-ID;
  - for the inbound check: process code INVL, a vendor profile (LI), and POs with goods receipts.

  On that system, `sap_idoc_dictionary`/`sap_idoc_structure` confirm §9's definition, and real billing IDocs replace
  the synthetic sample.

## Out of scope
Writing ORDERS05/DESADV, DELFOR02, sending, the gateway's PO matching, a generic `idoc_to_document` dispatcher (until
two pairs exist), and IDoc-XML as a direct input.
