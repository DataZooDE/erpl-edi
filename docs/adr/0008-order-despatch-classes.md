# ADR 0008: orders, order responses, order changes, despatch advices and delivery schedules (E2, reading)

Status: proposed, 2026-12-16. Product owner decisions of 2026-12-16 are taken over:
- decisions 1 and 6, and the parked messages in Scope;
- decision 18, the preview;
- `not_a_<class>` statuses;
- `document_parse` and `document_json` cover every mapped class.

Decisions 8 and 12–14 and the shared Order/OrderChange struct are the coordinator's accepted defaults.

**Crew review (run 20261216_170328, four members, REQUEST_CHANGES, F1–F18 taken over):**
- **Surface:** exact column lists, no `class` column, unique names checked (F4).
- **Registry:**
  - `ClassSpec` has `noun`, `not_rule` and per-class parity for status, `map.not_yet` and size (F7).
  - There is one core class list (F17).
  - The core writes `document_json` for every class from a field descriptor table, replacing the VARIANT cast (F6, F15).
- **Packages:**
  - Lines carry `package_path[]`, `ssccs[]` and `package_ids[]`.
  - An unknown split gives `package_id` NULL, candidates and a `map.value` warning; no per-package quantity is invented (F1, F3).
  - One pointer-tree builder serves HL and CPS, built once in the structure pass (F8, F9).
  - The PAC count scope is stated (F12).
- **Codes and units:**
  - `unit_source` is added and the stories give Rec 20 output (F5).
  - The 855 reduction is completed and status words are added (F10, F16).
- **Schedules:** SDQ lines carry `source` and `period_total`; the week recipe is fixed (F2, F11).
- **Tests:** OrderChange, SDQ mismatch, pallet-only SSCC, mixed units, quantity conservation and broad HL hostile
  tests (F13, F14).
- **Docs:** role table, aliases, `level` and `depth` (F18).

## Context
Buyers and suppliers who read invoices with `read_invoice` also exchange orders, order confirmations, despatch advices
(ASNs) and delivery forecasts, in the same three syntaxes: Peppol/UBL, EDIFACT (EANCOM, ODETTE) and ANSI X12.
- A warehouse team wants to match a delivery against an ASN: which pallets (SSCC) hold which articles in which
  quantity, whatever the supplier sends.
- A planner wants the demand per article and week from a forecast.

Detection already knows every class (`EdiClass()` in `edi_document.cpp`, the UBL table in `edi_detect.cpp`). Today
those classes give `map.not_yet`.

The class structures follow Peppol BIS (OpenPEPPOL poacc-upgrade-3 3.0.17: Ordering, Order Response, Order Change,
Despatch Advice). EDIFACT and X12 are mapped onto them by segment and qualifier, as INVOIC and 810 are (ADR 0006,
decision 8). Each mapping row below comes from a sample listed under "Tests and fixtures".

## Scope
- **E2 read (this ADR):**

  | Class | Function (aliases in its description) | UBL | EDIFACT | X12 |
  |---|---|---|---|---|
  | order | `read_order` (purchase order, ORDERS, 850) | Order | ORDERS | 850 |
  | order_response | `read_order_response` (order confirmation, acknowledgement, 855) | OrderResponse | — | 855 |
  | order_change | `read_order_change` (OrderChange) | OrderChange | — | — |
  | despatch_advice | `read_despatch_advice` (ASN, ship notice, DESADV, 856) | DespatchAdvice | DESADV | 856 |
  | delivery_schedule | `read_delivery_schedule` (forecast, planning schedule, 830) | — | — | 830 |

  CII Order-X (`format 'order-x'`) is read by `read_order` only if it costs about a day on top of the CII helpers;
  otherwise it stays `map.not_yet`.
- **E2 write (next ADR):** ORDERS, DESADV, 850, 855, 856 and the UBL documents.
- **Parked until real files exist (like VDA, ENGDAT, X12 860/861/862):** EDIFACT ORDRSP, RECADV, DELFOR, DELJIT.
  The permissive samples are an energy-market ORDRSP (BDEW, not goods), one RECADV, one synthetic DELFOR and no
  DELJIT. These messages keep `map.not_yet` and their raw tree. UBL ReceiptAdvice also stays `map.not_yet`.
  `read_receiving_advice` is not registered.

## Surface

```text
-- the done-when query: one ASN inbox, three syntaxes, one row per line with its SSCCs (the nearest package that has
-- any, so a carton without its own SSCC shows its pallet's), and lines without any package stay visible
SELECT format, number, line.package_id, line.ssccs, line.order_reference, line.order_line_id,
       coalesce(line.item.standard_id.id, line.item.seller_item_id) AS article,
       line.quantity, line.unit, line.unit_source
FROM (SELECT format, number, unnest(lines) AS line
      FROM read_despatch_advice(['asn/desadv.edi', 'asn/856.x12', 'asn/peppol.xml']))
ORDER BY ALL;

-- the done-when query: demand per article, ISO week and unit from X12 830 forecasts
WITH l AS (SELECT coalesce(it.item.standard_id.id, it.item.buyer_item_id) AS article, unnest(it.schedule) AS sl
           FROM (SELECT unnest(items) AS it FROM read_delivery_schedule('forecast/*.x12')))
SELECT article, strftime(sl.period.start_date + ((sl.period.end_date - sl.period.start_date) // 2)::INTEGER, '%G-W%V') AS week,
       sl.unit, sum(sl.quantity) AS demand
FROM l
WHERE sl.quantity_basis = 'discrete' AND sl.period_type NOT IN ('month', 'flexible')
  AND sl.period.end_date >= sl.period.start_date AND sl.period.end_date - sl.period.start_date <= 7
GROUP BY ALL ORDER BY ALL;
-- and what that recipe left out (guide 08): its condition once as `eligible`, then WHERE eligible IS NOT TRUE (NOT (...)
-- would lose the lines whose condition is NULL), with a reason per line; included + left out = every line

-- order confirmations: which lines did the supplier not simply accept?
SELECT number, order_reference, response, l.order_line_id, l.line_status, l.status_detail, l.quantity
FROM read_order_response('inbox/**'), unnest(lines) AS u(l) WHERE l.line_status IS DISTINCT FROM 'accepted';
-- unnest drops a confirmation without lines (a rejection often has none): ask at the header first
SELECT filename, order_reference, response FROM read_order_response('inbox/**') WHERE response IS DISTINCT FROM 'accepted';

-- every class through one door, as for invoices
SELECT filename, class, format, status FROM read_document('inbox/**');
```

**Columns** follow `read_invoice` exactly (`register_read.cpp`):
1. The fixed columns `filename, document_index, status, format, syntax, container, version, profile`.
2. The class struct's fields, in struct order, as top-level columns. They include `specification_id`, once, from the
   shared header.
3. `raw` (with `include_raw`), `warnings`, `error`.

There is no `class` column: the function names the class, as `read_invoice` does. `read_document` keeps its columns
(`class`, `specification_id`, `document`). A `surface_contract` test checks that column names are unique in every
registered reader, and that each reader's field list equals its descriptor table (decision 3).

**Status and minimum:**
- A document of another class gives `status` `not_an_order`, `not_an_order_response`, `not_an_order_change`,
  `not_a_despatch_advice` or `not_a_delivery_schedule`, with the warning `read.not_an_order` (and so on) and NULL
  class columns, as `not_an_invoice` does. The reader passes its class to the core (`ParseOptions::wanted_class`):
  a document of another class is not mapped, so it carries no finding of that class's mapper, exactly as released
  (crew F6, user decision 2026-12-16). `read_document` still maps every class.
- `status 'ok'` needs a minimum per class; otherwise `map.missing`:

  | Class | Minimum |
  |---|---|
  | order, order change | number, issue date, one line |
  | order response | order reference and response code |
  | despatch advice | number, one line |
  | delivery schedule | number, one item |

`erpl_edi_model()` gets a `class` column. Every field of every class has a description there, generated from the
descriptor table.

## Decisions

1. **One class registry behind every reader.**
   - The core class list `src/edi/edi_classes.{hpp,cpp}` holds `{name, noun, article, ubl_root, edifact_types,
     x12_types, parked_types, fields}` (F17). `EdiClass()` and the UBL table in `edi_detect.cpp` read from it. A
     test checks that every class in the list has a mapper or is parked as a whole (no mapper, no descriptor table:
     receiving advice); the invoice is mapped through `ParsedDocument::invoice` and has no mapper row (crew F15).
   - The DuckDB side `src/edi_classes_sql.{hpp,cpp}` holds one `ClassSpec` per reader:

   ```cpp
   struct ClassSpec {
     const edi::ClassInfo *info;   // name "despatch_advice", noun "despatch advice", article "a"
     const char *function;         // "read_despatch_advice"
     const char *not_status;       // "not_a_despatch_advice"
     const char *not_rule;         // "read.not_a_despatch_advice"
     LogicalType (*type)();        // parsed once
     Value (*to_value)(const ClassSpec &, const ParsedDocument &, const LogicalType &, std::vector<Diagnostic> &);
     void (*check_minimum)(const ClassSpec &, const ParsedDocument &, std::vector<Diagnostic> &);
     idx_t (*row_bytes)(const ParsedDocument &); // the chunk byte budget, as for invoices
   };
   ```

   As built (crew F15): `to_value` and `check_minimum` take their spec, so they never look the class up again (the
   row moves the document's detection), and a class reader has no
   raw column by default (`include_raw_default` was false for every spec and is gone).

   In `register_read.cpp`:
   - `ReadBindData::invoice` becomes `const ClassSpec *cls`, and `Col::InvoiceField` becomes `Col::ClassField`.
   - `NotAnInvoice` becomes `NotAClass(spec, d)`, with its text built from `noun` ("a despatch advice (ubl), not an
     order; order columns are NULL (see read_document)").
   - The `map.not_yet` upgrade applies when the document's class equals the reader's class, instead of `== "invoice"`.
   - The row-size estimate and the `include_raw` default come from the spec.
   - `read_document` calls `to_value` and `check_minimum` of the document's class whenever `status` or `warnings`
     is projected, as it runs `InvoiceToValue` today. `SELECT status` and `SELECT *` therefore agree for every class.

   `read_invoice` is the first entry, with its `type`, `to_value` and checks moved in unchanged. Its tests
   (`read_invoice_golden`, `model`, `en16931_terms`, `surface_contract`, `read_edi`) are the guard: no expected value
   in them changes. Why: five new readers without five copies of the bind/scan code, and one place that knows the
   classes.

2. **One mapped model per document.**
   - `ParsedDocument` keeps `std::shared_ptr<const Invoice> invoice` and gains `std::shared_ptr<const ClassModel>
     model`, a `std::variant<Order, OrderResponse, DespatchAdvice, DeliverySchedule>`.
   - The split is temporary: when E2 writing lands, `invoice` moves into the variant and the writers are adapted.
     Until then the writers and the IDoc code are untouched.
   - Mapping is dispatched by `(class, syntax)` in one table next to the class list. A pair without a mapper keeps
     `map.not_yet`.

3. **The core writes `document_json` for every mapped class, from field descriptors.** For the new classes, each
   field is described once in a table:

   ```cpp
   { path, sql_type, description, accessor }
   ```

   The accessor is a lambda over the struct; lists of structs have a child table. From that one table the code
   generates:
   - the SQL type text;
   - the DuckDB `Value` (`to_value`);
   - the JSON (`document_json`, sparse like `InvoiceToJson`, through the `edi_model_json.cpp` helpers);
   - the `erpl_edi_model()` rows.

   `document_parse` and `read_document.document` therefore carry every mapped class, with one convention, and the
   Catch2 core tests can see them. The invoice keeps its hand-written code. Why: while the shapes are a preview
   (decision 18), a rename is one line instead of four or five copies, and the VARIANT cast and its two conventions
   are gone.

4. **The shared header.** Every class has the fields that are the same in every document:
   - `envelope` (from UNB/ISA, as ADR 0006 decision 10);
   - `specification_id`, `business_process`, `type_code`, `number`, `issue_date`, `issue_time`, `currency`;
   - `notes`;
   - `document_references` (type code, id, date);
   - `other_parties`.

   This list names the fields, not their column order. The columns begin with the header fields except
   `envelope`, which is the last class column in every class, as in `read_invoice` (coordinator decision of
   2026-12-16). The list of references is `document_references`, not `references`: REFERENCES is a reserved word
   in SQL and would have to be quoted.

5. **Reuse before new types, and units with their source.**
   - Reused from the invoice model, with the same SQL text: `Party`, `Address`, `Contact`, `SchemeId`, `Note`,
     `OtherParty`, `AllowanceCharge`, `Item`, `Price`, `Totals`, `Envelope`. The text in `edi_types.cpp` is split
     into one function per type.
   - `unit` is UN/ECE Rec 20 in every class. X12 units go through the closed Rec 20 ↔ 355 map of ADR 0006, decision
     16: EA → C62, PC → H87, CA → XCS. A code outside the map is kept as written, with `map.value`. UBL and EDIFACT
     units are kept as written.
   - Every quantity with a unit has `unit_source`, the code as written (F5).
   - Rec 20 has synonyms (C62 and EA both mean one piece). The reader does not merge them; guide 08 shows the cases
     and a `CASE` recipe.

6. **Packages are a flat list.**
   - Each package holds `id`, `parent_id`, `depth` (1 = outermost), `level`, `level_code`, `type_code`, `count`,
     `ssccs[]`, `other_marks[]`, `gross_weight` and `gross_weight_unit`.
   - `level` describes a position in the tree, not a package type: `outer` (no package above), `inner` (no package
     below), `intermediate` (both). A package alone is `outer`, so `level = 'outer'` does not mean pallet; use
     `type_code` for the kind.
   - `level_code` is kept as written (CPS 7075, HL03, `THU`/`Package`).

   Each line holds:
   - `package_id`: its innermost package, or NULL when there is none or the split is unknown (decision 8);
   - `package_path[]`: ids from the innermost to the outermost package;
   - `ssccs[]`: the SSCCs of the nearest package on the path that has any, so a carton without an SSCC shows its
     pallet's;
   - `package_ids[]`: the candidates when the split is unknown.

   Why: any depth, and the inverted UBL tree (decision 9), in one shape. The common question (articles per SSCC)
   needs no recursive CTE, and lines without a package stay visible.

7. **SSCCs are 18 digits.**
   - A GIN+BJ, MAN*GM or UBL THU/ID value of 18 digits goes into `ssccs`.
   - A 20-digit value that starts with `00` (the GS1 application identifier, as in apiome's `00312345678900001234`)
     loses the `00`, with an info.
   - A wrong GS1 check digit is a `map.value` warning and the value is kept: matching it against a label is the
     user's job.
   - Other GIN/MAN qualifiers, and UBL ids that are not SSCCs, go into `other_marks` (`SchemeId`).

8. **A quantity is never split by the reader.**

   Split known:
   - EDIFACT repeats LIN in every CPS that holds the article, and each repeat is a line.
   - In X12, an item HL with pack HLs below it, each with its own SN1, gives one line per pack with that pack's
     quantity.

   Split unknown: an item above packs without SN1, a UBL DespatchLine with several THUs, or a line in a CPS with
   several PACs. Then the line keeps its full quantity once:
   - `package_id` is NULL;
   - `package_ids[]` lists the candidates;
   - `package_path` and `ssccs` come from the candidates' lowest common ancestor;
   - a `map.value` warning names them, so `status` is `warning`.

   Tests check that the sum of the quantities equals the source in every case (F3).

   **PAC count > 1:** `count` is PAC 7224 as written, and `quantity` is the LIN QTY 12 as written, never multiplied.
   The committed samples cannot settle whether the quantity is per package or for the group:
   - apiome: PAC+3 pallets with WIDGET-001 100 and GADGET-007 50, and one GIN for three pallets;
   - ediflow: PAC+2 cartons with 100 and 50.

   Both read naturally as group totals. The EANCOM DESADV guide is not openly available to check its convention. The
   `erpl_edi_model()` description of `lines[].quantity` says "as written for the line in its packaging group; not
   multiplied by `packages[].count`". `quantity_scope` is added only if a file shows the other reading.

9. **UBL THUs are deduplicated.**
   - Peppol puts the TransportHandlingUnit under `DespatchLine/Shipment`, the opposite of EDIFACT and X12. The mapper
     creates one package per distinct THU/ID; in UC3, two lines share `340123450000000014`.
   - A THU without an ID becomes `THU<n>` in document order.
   - Nested `cac:Package` elements are child packages. THUs under the header Shipment are read the same way.

10. **One pointer-tree builder for HL and CPS, built in the structure pass.**
    `BuildPointerTree(groups, id_of, parent_of, limits)` in `edi_groups` links `BuildGroups` results by id and
    parent id, for X12 HL (HL01/HL02) and EDIFACT CPS (7164/7166). `BuildGroups` alone places them as siblings.

    Rules:
    - The parent must already have appeared.
    - An unknown or later parent, a duplicate id, or a cycle gives `edi.structure.hl_parent` or
      `edi.structure.cps_parent`, and the node hangs from the root.
    - Depth is capped at 99 and the node budget is ADR 0006 decision 2.
    - The HL03 order is never assumed: S/O/P/I, S/O/T/P/I and S/T/I/P all occur.

    The tree is built **once per message**, in the structure pass that `edi_document` runs before mapping, and stored
    with the groups. `validate_document` reports its rules from there; the mapper only reads it and reports nothing
    about it (F9).

    **As built (2026-12-16, coordinator decision after the hands-on crew review, F2):** the DESADV and 856 mappers
    build the tree themselves and report its diagnostics (`edi.structure.hl_parent`, `edi.structure.cps_parent`,
    `limit.nodes`) in the reader's `warnings`, so a broken parent link is never silent. Building it in the structure
    pass and reporting it from `validate_document` follows later.

    From tree to packages:
    - X12: T and P are packages. S and O are not; O gives `order_reference` to the lines below it.
    - EDIFACT: a CPS with one PAC is a package with the CPS id. A CPS without PAC is structure only: its children's
      `parent_id` is the nearest package above it, or NULL. A CPS with several PACs gives packages `<cps>.<k>`, which
      share the CPS's parent. Its child CPS and its lines take `parent_id`/`package_id` NULL with candidates and
      `map.value`, as decision 8. Every `parent_id` therefore resolves (F8).

11. **Shared helpers leave `edi_map_edi.cpp` first.** A refactor commit without behaviour change moves the following
    into `src/edi/edi_map_common.{hpp,cpp}`:
    - `EdiCtx`, `Take`, `Join`, `EdiDate`, `X12Date`, `PlausibleDate`;
    - `PartyScheme`, `ReadParty`, `ReadX12Party`, `FillEnvelope`;
    - the unit maps (from `edi_write_edi.cpp` and `edi_map_edi.cpp`);
    - an item reader for LIN/PIA/IMD and for X12 id pairs (`BP`, `VP`, `IN`, `UP`, `EN`, `UK`, `SK`, `LT`).

    One mapper file per class follows: `edi_map_order.cpp` (ORDERS, 850, 855, UBL Order/OrderResponse/OrderChange),
    `edi_map_despatch.cpp` (DESADV, 856, UBL) and `edi_map_schedule.cpp` (830). The INVOIC and 810 tests guard the
    move.

12. **Response codes are normalised, with words and sources.**

    Header:
    - `response_code` is UNCL1225, and `response` its word.
    - UBL OrderResponseCode is read as written: AP accepted, RE rejected, CA conditionally_accepted, AB acknowledged.
    - X12 BAK02: AD, AK, AT → AP; AC → CA; RD, RJ → RE. Any other value (AE, …) → NULL with `map.value`.
    - `response_code_source` keeps the code as written.

    Lines:
    - `status_code` is UNCL1229, and `line_status` its word: 1 added, 2 deleted, 3 changed, 4 unchanged, 5 accepted,
      7 rejected.
    - UBL LineStatusCode is read as written.
    - X12 855 has several ACK per line (stupidedi X358: IP, DR, IQ, IS on one line). All of them go into
      `status_detail[]`, and each is mapped:

      | ACK01 | Code |
      |---|---|
      | IA | 5 |
      | IR, R1–R8 | 7 |
      | ID | 2 |
      | IC, IQ, IP, DR, IB, IS, IF | 3 |
      | anything else | unknown |

    - The line's code is 7 if any ACK maps to 7, else 2, else 3, else 5.
    - If any ACK is unknown, the line code is NULL with `map.value`.
    - A line with no ACK is NULL with an info. Silence is not acceptance (F10).

13. **Schedules are kept as written.** A schedule line holds the following, all as the 830 states them:
    - `period` (`start_date`, `end_date`; equal for one day);
    - `period_type` (`day`, `week`, `month`, `flexible`, `other`, from FST03), with the code in `period_code`;
    - `quantity_basis` (`discrete` or `cumulative`, from BFR05);
    - `date_kind` (`delivery` or `ship`, from BFR04 DL/SH; `other` for the other X12 codes BB, KB, PD, without a
      warning, user decision 2026-12-16), with the code in `date_kind_code`.

    Weeks are an SQL recipe (Surface, guide 08): the ISO week of the period's middle, for discrete periods of at most
    7 days that are neither `month` nor `flexible` and not reversed, grouped by unit. Guide 08 shows a "what was left
    out" query and warns that an unknown FST03 (pyedi830 writes `X`) gives `other`, which `period_type = 'week'`
    would miss. Monthly or flexible quantities are never spread over weeks, and cumulative quantities are never
    differenced (ADR 0006: values are not corrected). Why the middle: VICS forecasts use Sunday-to-Saturday windows
    (pyedi830: 2023-01-29..2023-02-04), and their start date falls in the ISO week before.

14. **Commitment as a word plus the code.** `commitment` is `firm`, `planning`, `immediate` or `other`, from FST02
    (C, D, A, Z), and `commitment_code` keeps the code. The DELFOR SCC words (`manufacturing`, `material`) are
    reserved for when DELFOR comes.

15. **One FST gives FST lines or SDQ lines, never both.**
    - Without SDQ: one line, `source 'fst'`, `quantity` = FST01.
    - With SDQ: one line per SDQ location, `source 'sdq'`, the location filled, and the unit from SDQ01 (else UIT or
      PO4). Every line carries `period_total` = FST01.

    The sum of `quantity` is therefore always the demand, without double counting. If the SDQ quantities do not add
    up to FST01, `map.totals` says so; the SDQ lines count and `period_total` keeps the stated total (F2).

16. **Party roles keep Peppol's names per class**, and guide 08 and the field descriptions carry one role table:

    | Role | Order | OrderResponse | DespatchAdvice | DeliverySchedule |
    |---|---|---|---|---|
    | buys | buyer | buyer | buyer | buyer |
    | sells / supplies | seller | seller | supplier | supplier |
    | receives goods | delivery_party | — | customer | items[].ship_to |
    | is invoiced | invoicee | — | — | — |
    | ships from | — | — | ship_from | items[].ship_from |

17. **Function descriptions name the message types** (`duckdb_functions()`, README), so a search for ASN, 856,
    DESADV or 830 finds the reader.

18. **The shapes are a preview.** The new classes do not fall under ADR 0004 until E2 writing lands. Then they freeze
    with `test/data/model/{order,order_response,despatch_advice,delivery_schedule}_v1.csv`, generated from the
    descriptors and checked like `invoice_v1.csv`. Until then, README, guide 08 and `erpl_edi_model()` mark them
    "preview: fields may still be renamed".

## Class structures

Strings as in the invoice model (exact decimal text, ISO dates; empty is NULL). The helper types:
- `Period {start_date, end_date}`;
- `Location {SchemeId id; name; Address address}`;
- `ItemInstance {lot, serial, expiry_date, best_before_date}`;
- `Header`, as in decision 4.

```cpp
struct OrderLine {                    // order and order change
  std::string id, status_code, line_status /*change only*/, quantity, unit, unit_source, net_amount,
      accounting_reference, partial_delivery /*"true"/"false"/"" -> BOOLEAN*/;
  Price price; Item item; std::vector<ItemInstance> instances;
  Period requested_delivery; Location delivery_location;
  std::vector<AllowanceCharge> allowances_charges; std::vector<Note> notes;
};
struct Order : Header {               // read_order, read_order_change
  std::string sequence_number, order_reference;                // OrderChange only
  std::string buyer_reference, sales_order_reference, contract_reference;
  Party buyer, seller, invoicee, delivery_party;
  Location delivery_location; Period requested_delivery; std::string delivery_terms;
  std::vector<AllowanceCharge> allowances_charges; Totals totals; std::vector<OrderLine> lines;
};
struct ResponseLine {
  std::string id, order_line_id, status_code, line_status; std::vector<std::string> status_detail;
  std::string quantity, unit, unit_source, backorder_quantity;
  Price price; Item item, substituted_item; Period promised_delivery; std::vector<Note> notes;
};
struct OrderResponse : Header {
  std::string response_code, response, response_code_source, order_reference, order_issue_date,
      sales_order_reference;
  Party buyer, seller; Period promised_delivery; Totals totals; std::vector<ResponseLine> lines;
};
struct Package { std::string id, parent_id, depth, level, level_code, type_code, count;
                 std::vector<std::string> ssccs; std::vector<SchemeId> other_marks;
                 std::string gross_weight, gross_weight_unit; };
struct DespatchLine {
  std::string id, package_id; std::vector<std::string> package_path, ssccs, package_ids;
  std::string order_reference, order_line_id, quantity, unit, unit_source, ordered_quantity,
      outstanding_quantity, outstanding_reason;
  Item item; std::vector<ItemInstance> instances; std::vector<Note> notes;
};
struct Shipment { std::string id, carrier_name, carrier_id, transport_mode, transport_id, tracking_id,
                  bill_of_lading, despatch_date, handling_unit_count, gross_weight, gross_weight_unit;
                  Period estimated_delivery; };
struct DespatchAdvice : Header {
  std::string order_reference;
  Party supplier, customer, buyer, ship_from;     // DespatchSupplierParty, DeliveryCustomerParty
  Shipment shipment; std::vector<Package> packages; std::vector<DespatchLine> lines;
};
struct ScheduleLine { std::string source /*fst|sdq*/, period_total, commitment, commitment_code, quantity, unit,
                      unit_source, quantity_basis, date_kind, period_type, period_code;
                      Period period; Location location; };
struct Receipt { std::string quantity, unit, unit_source, date, reference; };
struct ScheduleItem { std::string id; Item item; std::string unit, order_reference;
                      Party ship_to, ship_from; std::string cumulative_quantity, cumulative_since;
                      std::vector<Receipt> last_receipts; std::vector<ScheduleLine> schedule; };
struct DeliverySchedule : Header {
  std::string schedule_kind /*forecast|jit*/, purpose_code, horizon_start, horizon_end;
  Party buyer, supplier; std::vector<ScheduleItem> items;
};
```

Kept because Peppol BIS marks them mandatory (to be checked against the poacc 3.0.17 Schematron before the freeze):
- Order: customization, profile, number, issue date, buyer, seller, line id, quantity with unit, item name.
- OrderResponse: response code, order reference.
- OrderChange: sequence number, line status.
- DespatchAdvice: number, issue date, supplier, customer, shipment id, line id, quantity with unit, order line
  reference, item name.

## Mapping

Precedence and `map.repeated` as in ADR 0006 decision 8. Anything present but not read is `map.not_carried`.

**Order (`read_order`, `read_order_change`)**

| Model | UBL Order / OrderChange | EDIFACT ORDERS | X12 850 |
|---|---|---|---|
| type_code, number | OrderTypeCode, ID | BGM 1001, 1004 | BEG02, BEG03 |
| issue_date | IssueDate | DTM 137 | BEG05 |
| requested_delivery | Delivery/RequestedDeliveryPeriod | DTM 2, else 64/63; 718 range | DTM 002 (010 = ship → `references`) |
| document_references | Contract, QuotationDocumentReference, … | RFF CT, VN, AAK, … | REF, BEG04 (release) |
| buyer / seller / invoicee / delivery_party | BuyerCustomerParty, SellerSupplierParty, AccountingCustomerParty, Delivery/DeliveryParty | NAD BY / SU (SE) / IV / DP (ST) | N1 BY / SE (VN) / BT / ST |
| currency, delivery_terms | DocumentCurrencyCode, DeliveryTerms | CUX, TOD | CUR, FOB |
| lines: id, quantity, unit | LineItem/ID, Quantity@unitCode | LIN 1082, QTY 21 (else 1) | PO101, PO102, PO103 (Rec 20 map) |
| line price | Price/PriceAmount, BaseQuantity | PRI AAA (else AAB) | PO104 + PO105 basis |
| line item | Item ids, Name | LIN 7140, PIA, IMD | PO106+ pairs, PID F |
| line requested_delivery | LineItem/Delivery/RequestedDeliveryPeriod | line DTM 2, else first to last of its SCC | line DTM 002 |
| totals | AnticipatedMonetaryTotal | UNS S + MOA 79/86/128 | AMT TT |
| order change only | SequenceNumberID, OrderReference, LineStatusCode | — | — |

**OrderResponse (`read_order_response`)**

| Model | UBL OrderResponse | X12 855 |
|---|---|---|
| number, issue_date | ID, IssueDate | BAK08 (seller order), BAK09 (else GS04 with info) |
| response_code | OrderResponseCode | BAK02 (decision 12) |
| order_reference, order_issue_date | OrderReference/ID, IssueDate | BAK03, BAK04 |
| line status | LineItem/LineStatusCode | ACK01 (decision 12) |
| line quantity, promised_delivery | LineItem/Quantity, Delivery/PromisedDeliveryPeriod | ACK02/03; ACK04 067/068/106 + ACK05 |
| substituted_item | SellerSubstitutedLineItem | ACK07+ id pairs |
| order_line_id | LineItem/ID with OrderLineReference | PO101 |

**DespatchAdvice (`read_despatch_advice`)**

| Model | UBL DespatchAdvice | EDIFACT DESADV | X12 856 |
|---|---|---|---|
| number, issue_date | ID, IssueDate | BGM 1004, DTM 137 | BSN02, BSN03 |
| shipment.despatch_date / estimated_delivery | Despatch/ActualDespatchDate, Delivery/EstimatedDeliveryPeriod | DTM 11; DTM 17, 132 | DTM 011; DTM 017 |
| shipment carrier, transport, tracking, bill_of_lading | Consignment/CarrierParty, TrackingID | TDT, RFF BM/CN | TD5, TD3, REF BM / CN |
| handling_unit_count, gross weight | TotalTransportHandlingUnitQuantity, GrossWeightMeasure | header CNT/MEA | TD1 |
| supplier / customer / buyer / ship_from | DespatchSupplierParty, DeliveryCustomerParty, BuyerCustomerParty | NAD SU (CZ) / DP (CN, ST) / BY / SF | N1 SU (SF) / ST / BY |
| package id, parent | THU/ID (decision 9), nested Package | CPS 7164, 7166 (decision 10) | HL01, HL02 (T, P) |
| package type_code, count | TransportHandlingUnitTypeCode, PackagingTypeCode | PAC C202 7065, PAC 7224 | PO4 / TD1 01–02 |
| ssccs, other_marks | THU/ID (decision 7) | PCI 33E + GIN BJ (up to 5 per GIN); other GIN | MAN GM; other MAN |
| line package_id, package_path, ssccs | the line's THU | the innermost CPS package | the nearest T or P ancestor |
| line quantity, unit | DeliveredQuantity | QTY 12, else summed over SGP, else PCI (ADR 0012) | SN102, SN103 (Rec 20 map) |
| ordered / outstanding | OutstandingQuantity, OutstandingReason | QTY 21; QVR | SN105 |
| order_reference, order_line_id | OrderLineReference/OrderReference/ID, LineID | RFF ON (1154, 1156) | PRF01 of the O ancestor; LIN01 |
| item | Item ids, Name | LIN, PIA, IMD | LIN pairs, PID F |
| instances | ItemInstance/LotIdentification, SerialID, ExpiryDate, BestBeforeDate | GIN BX (lot), BN (serial), also under PCI; DTM 36, 361; one per lot and serial (ADR 0012) | LIN LT, REF LT, also in CLD; DTM 036 |

**DeliverySchedule (`read_delivery_schedule`, X12 830)**

| Model | X12 830 |
|---|---|
| purpose_code, number, issue_date | BFR01, BFR02 (else BFR03), BFR08 |
| date_kind, quantity_basis | BFR04 DL / SH, BFR05 A / C (decision 13) |
| horizon_start, horizon_end | BFR06, BFR07 |
| buyer, supplier | N1 BY (BT), SU (SE) before the first LIN |
| item id, item | LIN pairs (BP, VP, UK → standard_id, …), PID F |
| item unit | UIT01, else PO4 |
| ship_to, ship_from | N1 ST, SF inside the LIN loop |
| schedule: quantity, commitment, period | FST01, FST02 (decision 14), FST03 → period_type, FST04–05 |
| schedule location, source, period_total | SDQ location/quantity pairs (decision 15) |
| last_receipts, cumulative | SHP 01 (discrete) / 02 (cumulative) with SHP03 011/050 and SHP04, SHP05 |
| not carried | ATH, SDP, TD5, REF inside LIN (raw only, `map.not_carried`) |

## Tests and fixtures

Every row in `test/data/MANIFEST.toml` is pinned with its SHA-256. Committed files have their LICENSE next to them;
`docs/dev/FIXTURE-SOURCES.md` gets the new rows.

| Class / syntax | Committed (licence) | Fetched only (no licence) |
|---|---|---|
| UBL Order, OrderResponse, OrderChange, DespatchAdvice | — | peppol-poacc (already in the manifest): Order_Example + UC1–6, OrderResponse(+Advanced) + UC1–5 + sc1–5, OrderChange_Example + sc1–3, DespatchAdvice_Example + UC1–5 |
| CII Order-X | akretion order-x-basic, order-x-comfort (BSD, committed) | — |
| ORDERS | staedi orders-with-group (committed); smooks ORDERS_D.03B_Interchange (Apache); gofact eancom_ord (MIT) | Pagero ORDERS D96A |
| 850 | staedi invoice810_po850_dual (committed); stupidedi PO850 pass, X357 basic-po (BSD-3); EDI.Net x12.850a (MIT) | — |
| 855 | stupidedi PR855 pass, X358 po-ack-minor-changes, po-ack-ship-details (BSD-3); node-x12 855 (MIT) | — |
| DESADV | apiome 03-typical-desadv-d01b (Apache, **synthetic**, one level, SSCC); ediflow eancom desadv (MIT, **synthetic**, PAC+2 no SSCC); `desadv_pallet_carton.edi` (**hand-edited synthetic** from apiome, Apache: CPS 1 pallet PAC+1++201 with GIN BJ, CPS 2/1 and 3/1 cartons PAC++CT without GIN, LINs on the cartons) | Pagero DESADV D96A |
| 856 | stupidedi SH856 fail/2 (S/O/I) and 002001 fail/1 (S/T/I/P, item above pack) (BSD-3; "fail" in stupidedi's grammar, readable); lailarallc walmart 856_clean (MIT, **synthetic**, MAN GM on the P HLs, no T); `856_pallet_only_sscc.x12` (**hand-edited synthetic** from lailarallc, MIT: an HL T with MAN GM inserted above the two P HLs, whose MANs are removed) | — |
| 830 | stupidedi PS830 pass (BSD-3, FST C/D/F); pyedi830 test_edi_830_forecast (MIT, VICS 005010, SDQ, an excerpt: SE/CTT counts do not match); `830_sdq_mismatch.x12` (**hand-edited synthetic** from pyedi830: one FST 100 with SDQ 40 + 50) | — |

No committed fixture has an SSCC only on the pallet: lailarallc puts MAN GM on P with no T, AlexJReid also on P,
stupidedi's T HLs carry no MAN, and apiome has one level. That is why the two hand-edited pallet fixtures exist. Files
that are never committed:
- no licence: peppol-poacc, Pagero;
- proprietary: civiccoders/simple-edi;
- AGPL: imapanda/libredi.

Synthetic and hand-edited files are marked so in the manifest comment and in the test names.

**Stories (SQL, the DoD).** Expected values are read by hand from the files, with the segment quoted in the test.
Units are given as the reader outputs them, with `unit_source` in brackets.
1. *ASN inbox* (the done-when query):
   - lailarallc 856: SSCC 000787420312340014 holds two lines, 48 and 72, unit `CS` [CS] with `map.value` (CS is not
     in the closed map and is no Rec 20 code; X12 "case" is CA); 000787420312340021 holds 36 CS.
   - apiome DESADV: `00312345678900001234` becomes 312345678900001234, with the AI info and a check-digit warning;
     package count 3; WIDGET-001 100 and GADGET-007 50, unit NULL (QTY without a unit).
   - Peppol DespatchAdvice UC3 (fetched): 340123450000000014 (check-digit warning) holds lines 1 and 2, 10 and
     23 `EA` [EA]; 354123450000000106 holds lines 3 and 4, 500 and 12 EA.
2. *Pallet-only SSCC:* in both hand-edited fixtures, every carton line has `ssccs` = the pallet's SSCC, `package_id`
   = its carton, and `package_path` = [carton, pallet]. Each package has a unique id, every `parent_id` and
   `package_id` resolves, and `depth`/`level` are right.
3. *Item above pack:* stupidedi 002001 856. Item 6500012G00 gives two lines, 76 and 100 `H87` [PC], in packs HL 6 and
   7. A hand-edited copy without the packs' SN1 gives one line of 176 with `package_id` NULL, `package_ids` [6, 7]
   and `map.value`. The sum of quantities equals the source in both cases, and likewise for a UBL line with two THUs
   and a CPS with two PACs.
4. *Forecast* (the done-when query) on pyedi830:

   | Article | 2023-W05 | 2023-W06 |
   |---|---|---|
   | 10060383117488 | 144 | 216 |
   | 10060383103115 | 175 | 325 |

   Unit `XCS` [CA]. All lines have `source 'sdq'` and no `map.totals`. Further cases:
   - `830_sdq_mismatch`: two lines, demand 90, `period_total` 100, `map.totals`.
   - Mixed units: a copy with one SDQ in EA, so the recipe gives two rows per week.
   - stupidedi PS830: its flexible periods appear only in the "left out" query; `commitment` is `firm` and
     `planning`.
5. *Order confirmations:*
   - stupidedi X358 minor-changes: line 1 `status_code` 3 (`changed`) with `status_detail` [IP, DR, IQ, IS]; line 2
     is 5; line 3 is 7. BAK02 AC → CA.
   - po-ack-ship-details: BAK02 AD → AP.
   - Peppol UC1–5: AP, RE, CA.
   - Catch2: no ACK → NULL; R2 → 7; ID → 2; an unknown ACK01 or BAK02 → NULL with `map.value`.
6. *Order change* (fetched):

   | File | Number | Sequence | Order | Line 1 | Line 2 |
   |---|---|---|---|---|---|
   | OrderChange_Example | Change-1 | 1 | Order-1 | status 3, 5 NAR | status 3, 50 NAR |
   | sc2 | Change-2 | 2 | — | status 4 (`unchanged`) | status 2 (`deleted`) |

   Checked through `read_order_change` and `read_document`. `read_order` on the same files gives `not_an_order`.
7. *Orders from three syntaxes:* staedi ORDERS C1441747, the 850 in staedi's dual file (S115921858, three PO1 lines
   of 150, 50 and 25 `C62` [EA]), and Peppol Order_Example. The same SQL gives buyer, seller, lines and quantities.
8. *Wrong class and parked:* `read_despatch_advice` on an invoice gives `not_a_despatch_advice` and
   `read.not_a_despatch_advice`. The parked RECADV and DELFOR samples (smooks, apiome; fixtures only) give
   `map.not_yet` with their raw tree. A test checks that every class in the core list has a reader or is parked.
9. *Parity:* an ORDERS and an 856, each with a bad date and a decimal that does not fit. Under `SELECT status`,
   `SELECT warnings`, `SELECT document` and `SELECT *`, in `read_document` and in `read_<class>`, the status and
   warnings are the same. `document_parse` gives the same JSON as `read_document.document`.

**Unit tests (Catch2):**
- `BuildPointerTree` for HL and for CPS: unknown parent, forward parent, duplicate id, cycle, depth 100, a split CPS
  with a child CPS, a CPS without PAC between packages;
- the SSCC normaliser: 17, 18, 19 and 20 digits, the `00` prefix, check digits, letters;
- the 855 reduction;
- the descriptor table: every path has a type, a description and an accessor.

**Hostile input.** Every new sample becomes a fuzz seed (`test/fuzz/corpus/edi`). Runs under `ulimit -v` and
`timeout 60`, with every package and line forced out by `SELECT sum(len(packages)), sum(len(lines))`:
- a broad, shallow 856 (one S, one O, then 1 000 / 10 000 / 100 000 P HLs each with one I): the time per HL must not
  grow by more than a factor of 2 across the three sizes;
- a deep HL chain to depth 99, and to 100 (rejected at the cap);
- a GIN with 999 repetitions;
- a UBL DespatchAdvice with 100 000 lines sharing one THU (THU dedupe is a hash map).

Every run ends in rows or `edi.syntax.limit`, never a crash. The commands and limits go into `scripts/hostile.sh`
next to the PDF and XML cases.

## Docs
- **Guide 08 `08-orders-and-despatch.md`:**
  - the five readers and their message-type aliases;
  - the role table (decision 16);
  - packages, `level` and `depth`, the done-when query, one row per SSCC (`unnest(line.ssccs)`, with the warning
    not to sum quantities after it), and a recursive CTE over `packages`;
  - the PAC count note (decision 8);
  - units and `unit_source`, with the EA versus C62 cases;
  - confirmations with the status words;
  - the week recipe, its "left out" query and the `other` trap;
  - the preview note.

  Snippets run in `check_docs`.
- **README:** the class table with aliases, the parked messages and the "preview" mark.
- **Skill:** `plugins/erpl-edi/skills/erpl-edi-read-inbox/SKILL.md` gets ASN matching and forecasts.
- **Example:** `examples/09_asn_and_forecast.sql`, run in CI like the others.
- **Guide 03:** `edi.structure.hl_parent`, `edi.structure.cps_parent`, `read.not_a_*` and the new statuses.
- **`erpl_edi_model()`:** descriptions from the descriptor table, including `level` as a position in the tree and
  the PAC-count scope of `lines[].quantity`.

## Risks
- **SSCCs rest on synthetic EDI and fetched Peppol files.** No permissive real DESADV or 856 with SSCCs exists. The
  cross-syntax story needs fetched fixtures (it skips without them, like the other fetched tests). A committed-only
  variant runs on the synthetic files.
- **The PAC count quantity scope is unproven** (decision 8). If a real file shows quantities per package,
  `quantity_scope` is added.
- **Check digits fail in real-looking samples** (Peppol UC3, apiome). The warning must stay a warning.
- **Dialects:**
  - HL order differs by retailer.
  - 830 FST03 codes differ in practice (`X` → `other`).
  - Flexible 830 periods (stupidedi: 2003-04-01 to each date) fit no week.
  - Rec 20 synonyms (EA/C62) stay unmerged.
- **The registry refactor touches released invoice code** (`register_read`, `edi_document`, `edi_types`). It lands as
  its own commit, with every invoice test unchanged and green.
- **The descriptor table is new code.** Its generated type is checked against the struct by `surface_contract` and
  `model.test`.
- **Preview shapes** may still change, and users who store them now may have to rebuild.

## Out of scope
- Writing (next ADR).
- EDIFACT ORDRSP, RECADV, DELFOR, DELJIT; X12 860/861/862; VDA; ENGDAT; UBL ReceiptAdvice, OrderCancellation,
  OrderAgreement.
- 997/CONTRL acknowledgements.
- Reconciling documents with each other (order ↔ response ↔ ASN ↔ invoice) beyond the SQL recipes in guide 08.
- Spreading forecast quantities over weeks, differencing cumulative quantities, merging Rec 20 synonyms.
