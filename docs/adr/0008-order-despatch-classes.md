# ADR 0008: orders, order responses, order changes, despatch advices and delivery schedules (E2, reading)

Status: proposed, 2026-12-16. Product owner decisions of 2026-12-16 are taken over: decisions 1, 6 and 16, and
the parked messages in Scope. Decisions 8 and 12–14 and the shared Order/OrderChange struct are the defaults the
coordinator accepted. Decision 15 (SDQ as lines) and the rest are new here and need the crew review.

## Context
Buyers and suppliers who read invoices with `read_invoice` also exchange orders, order confirmations, despatch advices
(ASNs) and delivery forecasts, in the same three syntaxes: Peppol/UBL, EDIFACT (EANCOM, ODETTE) and ANSI X12. A
warehouse team wants to match a delivery against an ASN: which pallets (SSCC) hold which articles in which quantity,
whatever the supplier sends. A planner wants the demand per article and week from a forecast. Detection already
knows every class (`EdiClass()` in `edi_document.cpp`, the UBL table in `edi_detect.cpp`); today they give
`map.not_yet`.

The class structures follow Peppol BIS (OpenPEPPOL poacc-upgrade-3 3.0.17: Ordering, Order Response, Order Change,
Despatch Advice). EDIFACT and X12 are mapped onto them by segment and qualifier, as INVOIC and 810 are (ADR 0006,
decision 8). Every mapping row below comes from a sample listed in "Tests and fixtures".

## Scope
- **E2 read (this ADR):**

  | Class | Function | UBL | EDIFACT | X12 |
  |---|---|---|---|---|
  | order | `read_order` | Order | ORDERS | 850 |
  | order_response | `read_order_response` | OrderResponse | — | 855 |
  | order_change | `read_order_change` | OrderChange | — | — |
  | despatch_advice | `read_despatch_advice` | DespatchAdvice | DESADV | 856 |
  | delivery_schedule | `read_delivery_schedule` | — | — | 830 |

  CII Order-X (`format 'order-x'`) is read by `read_order` only if it costs about a day on top of the CII helpers;
  otherwise it stays `map.not_yet`.
- **E2 write (next ADR):** ORDERS, DESADV, 850, 855, 856 and the UBL documents.
- **Parked until real files exist (like VDA, ENGDAT, X12 860/861/862):** EDIFACT ORDRSP, RECADV, DELFOR, DELJIT. The
  permissive samples are an energy-market ORDRSP (BDEW, not goods), one RECADV, one synthetic DELFOR and no DELJIT.
  `read_receiving_advice` is not registered; these messages keep `map.not_yet` and their raw tree. UBL ReceiptAdvice
  stays `map.not_yet`.

## Surface

```text
-- the done-when query: one ASN inbox, three syntaxes, comparable packages, SSCCs and quantities
WITH d AS (SELECT format, number, packages, unnest(lines) AS line
           FROM read_despatch_advice(['asn/desadv.edi', 'asn/856.x12', 'asn/peppol.xml']))
SELECT format, number, sscc, pkg.level, line.order_reference, line.order_line_id,
       coalesce(line.item.standard_id.id, line.item.seller_item_id) AS article, line.quantity, line.unit
FROM d, unnest(list_filter(packages, p -> p.id = line.package_id)) AS t(pkg), unnest(pkg.ssccs) AS s(sscc)
ORDER BY ALL;

-- the done-when query: demand per article and ISO week from X12 830 forecasts
WITH s AS (SELECT number, unnest(items) AS it FROM read_delivery_schedule('forecast/*.x12'))
SELECT coalesce(it.item.standard_id.id, it.item.buyer_item_id) AS article,
       strftime(sl.period.start_date + (sl.period.end_date - sl.period.start_date) // 2, '%G-W%V') AS week,
       sum(sl.quantity) AS demand, any_value(sl.unit) AS unit
FROM s, unnest(it.schedule) AS u(sl)
WHERE sl.quantity_basis = 'discrete' AND sl.period.end_date - sl.period.start_date < 7
GROUP BY ALL ORDER BY ALL;

-- order confirmations: which lines did the supplier change or reject?
SELECT number, order_reference, response_code, l.order_line_id, l.status_code, l.status_detail, l.quantity
FROM read_order_response('inbox/**'), unnest(lines) AS u(l) WHERE l.status_code <> '5';

-- every class through one door, as for invoices
SELECT filename, class, format, status FROM read_document('inbox/**');
```

- Same parameters and fixed columns as `read_invoice` (`filename`, `document_index`, `status`, `format`, `syntax`,
  `container`, `version`, `profile`, `class`, `specification_id`, `warnings`, `error`, `raw` with `include_raw`),
  then the class fields as top-level columns.
- A document of another class gives a row with `status` `not_an_order` / `not_an_order_response` /
  `not_an_order_change` / `not_a_despatch_advice` / `not_a_delivery_schedule` and NULL class columns, as
  `not_an_invoice` does.
- `status 'ok'` needs a minimum per class (else `map.missing`): order and order change: number, issue date, one line;
  order response: order reference and response code; despatch advice: number, one line; delivery schedule: number,
  one item.
- `erpl_edi_model()` gets a `class` column; every field of every class has a description, as today.

## Decisions

1. **One class registry behind every reader.** `src/edi_classes.{hpp,cpp}` holds a static table:

   ```cpp
   struct ClassSpec {
     const char *name;                // "despatch_advice", as Detection::document_class
     const char *function;            // "read_despatch_advice"
     const char *not_status;          // "not_a_despatch_advice"
     std::string (*type_sql)();       // STRUCT text, parsed by the existing TypeParser
     Value (*to_value)(const ParsedDocument &, const LogicalType &, std::vector<Diagnostic> &);
     void (*check_minimum)(const ParsedDocument &, std::vector<Diagnostic> &);
   };
   ```

   `register_read.cpp` registers one table function per entry. `ReadBindData::invoice` (bool) becomes
   `const ClassSpec *cls`, and `Col::InvoiceField` becomes `Col::ClassField`. `read_invoice` is the first entry, with
   its own `type_sql`, `to_value` and checks moved in unchanged. Its tests (`read_invoice_golden`, `model`,
   `en16931_terms`, `surface_contract`, `read_edi`) are the guard: no expected value in them changes. Why: six readers
   without six copies of the bind/scan code, and one place that knows the classes.

2. **One mapped model per document.** In `ParsedDocument`, `std::shared_ptr<const Invoice> invoice` is joined by
   `std::shared_ptr<const ClassModel> model`, where `ClassModel` is a `std::variant<Order, OrderResponse,
   DespatchAdvice, DeliverySchedule>`. `invoice` stays as it is, so the writers and the IDoc code are untouched.
   Mapping is dispatched by `(class, syntax)` in one table in `edi_document.cpp`, next to `EdiClass()`. A pair
   without a mapper keeps `map.not_yet`.

3. **`read_document` builds `document` from the class value.** New classes have no JSON writer. `document` is the
   STRUCT value cast to VARIANT. The invoice keeps `InvoiceToJson`. The first test proves that the cast keeps DECIMAL
   and DATE values exactly in DuckDB 2.0.1. If it does not, a small JSON writer per class is added instead.

4. **The shared header.** Every class begins with the fields that are the same in every document: `envelope` (from
   UNB/ISA, as ADR 0006 decision 10), `specification_id`, `business_process`, `type_code`, `number`, `issue_date`,
   `issue_time`, `currency`, `notes`, `references` (type code, id, date), `other_parties`.

5. **Reuse before new types.** `Party`, `Address`, `Contact`, `SchemeId`, `Note`, `OtherParty`, `AllowanceCharge`,
   `Item`, `Price`, `Totals` and `Envelope` are the invoice model's, with the same SQL text from `edi_types.cpp`.
   That text is split into one function per type. Units are UN/ECE Rec 20 in every class: X12 units go through the
   closed Rec 20 ↔ 355 map of ADR 0006, decision 16. A code outside that map is kept as written, with `map.value`.

6. **Packages are a flat list.** `packages[]` holds `id`, `parent_id`, `level`, `level_code`, `type_code`, `count`,
   `ssccs[]`, `other_marks[]`, `gross_weight` and `gross_weight_unit`. A line's `package_id` points to its
   innermost package. `level` is derived from the position in the tree, so it is the same in every syntax:
   - `outer`: no package above;
   - `inner`: no package below;
   - `intermediate`: both;
   - a package alone is `outer`.

   `level_code` is kept as written (CPS 7075, HL03, `THU`/`Package`). `count` is PAC 7224, TD1 or PO4 as written,
   never exploded into rows. Why: any depth, and the inverted UBL tree (decision 9), in one shape SQL can join and walk
   with a recursive CTE. DuckDB STRUCTs cannot recurse.

7. **SSCCs are 18 digits.** A GIN+BJ, MAN*GM or UBL THU/ID value of 18 digits goes into `ssccs`. A value of 20 digits
   that starts with `00` (the GS1 application identifier, written by some senders: apiome's `00312345678900001234`)
   loses the `00`, with an info. A wrong GS1 check digit is a `map.value` warning, and the value is kept, because
   matching it against a label is the user's job. Other GIN/MAN qualifiers, and UBL ids that are not SSCCs, go into
   `other_marks` (`SchemeId`).

8. **A line per item and package.** EDIFACT already repeats LIN in every CPS that holds the article, and the mapper
   keeps that. In X12, an item HL with pack HLs below it (item above pack) gives one line per pack, with the pack's
   SN1 quantity. If the packs have no SN1, the item's quantity goes on the first pack, with an info. In UBL, a
   DespatchLine with several THUs and no quantity per THU keeps its quantity on the first THU, with a `map.value`
   info that names the others. Why: one "contents" relation, (package, item, quantity), is what makes the done-when
   query the same in all three syntaxes.

9. **UBL THUs are deduplicated.** Peppol puts the TransportHandlingUnit under `DespatchLine/Shipment`, the opposite of
   EDIFACT and X12. The mapper creates one package per distinct THU/ID; in UC3, two lines share
   `340123450000000014`. A THU without an ID becomes `THU<n>` in document order. Its nested `cac:Package` elements
   are child packages. THUs under the header Shipment are read the same way.

10. **An HL tree builder for X12.** `BuildGroups` places every HL as a sibling of the root, because nesting goes by
    the HL02 pointer and not by trigger. `BuildHlTree(message, spec)` in `edi_groups` first runs `BuildGroups` with
    an 856 table (HL as a root child whose members are the union for S/O/T/P/I), then links the groups by HL01/HL02.
    Bounds and errors:
    - The parent must already have appeared. A parent that is unknown or later, a duplicate HL01, or a cycle gives
      `edi.structure.hl_parent`, and the HL hangs from the root.
    - Depth is capped at 99 and the node budget is ADR 0006 decision 2.
    - The HL03 order is never assumed: S/O/P/I, S/O/T/P/I and S/T/I/P all occur. O gives `order_reference` to the
      lines below it. T and P are packages; S and O are not.

11. **Shared helpers leave `edi_map_edi.cpp` first.** A refactor commit without behaviour change moves the following
    into `src/edi/edi_map_common.{hpp,cpp}`:
    - `EdiCtx` (warnings, `Use`, `Number`, `ReportNotCarried`, `ReportBadDates`), `Take`, `Join`, `EdiDate`,
      `X12Date`, `PlausibleDate`;
    - `PartyScheme`, `ReadParty` (NAD+RFF/CTA/COM), `ReadX12Party` (N1–N4/REF/PER), `FillEnvelope`;
    - the unit maps;
    - an item reader for LIN/PIA/IMD and for X12 id pairs (`BP`, `VP`, `IN`, `UP`, `EN`, `UK`, `SK`, `LT`).

    One mapper file per class follows: `edi_map_order.cpp` (ORDERS, 850, 855, UBL Order/OrderResponse/OrderChange),
    `edi_map_despatch.cpp` (DESADV, 856, UBL) and `edi_map_schedule.cpp` (830). The INVOIC and 810 tests guard the
    move.

12. **Response codes are normalised.** `response_code` holds UNCL1225 (`AP`, `RE`, `CA`, `AB`) and each line's
    `status_code` holds UNCL1229 (`1` added, `2` deleted, `3` changed, `5` accepted, `7` not accepted), as in Peppol.
    The codes as written stay in `response_code_source` and `status_detail[]`. X12 855 has several ACK per line
    (stupidedi X358: IP, DR, IQ, IS on one line): all of them go into `status_detail`. `status_code` is `7` if any is
    IR, else `3` if any is a change, else `5`.

13. **Schedules are kept as written.** A schedule line holds the following, all as the 830 states them:
    - `period` (`start_date`, `end_date`; equal for one day) and `period_type` (`day`, `week`, `month`, `flexible`,
      `other`, from FST03; the code stays in `period_code`);
    - `quantity_basis` (`discrete` or `cumulative`, from BFR05);
    - `date_kind` (`delivery` or `ship`, from BFR04 DL/SH).

    Weeks are an SQL recipe (Surface, guide 08): the ISO week of the period's middle, only for periods under 7 days.
    Monthly or flexible quantities are never spread over weeks, and cumulative quantities are never differenced
    (ADR 0006: values are not corrected). Why the middle: VICS forecasts use Sunday-to-Saturday windows (pyedi830:
    2023-01-29..2023-02-04), and their start date falls in the ISO week before.

14. **Commitment as a word plus the code.** `commitment` is `firm`, `planning`, `immediate` or `other`, from FST02
    (C, D, A, Z). The code stays in `commitment_code`. The DELFOR SCC words (`manufacturing`, `material`) are reserved
    for when DELFOR comes.

15. **SDQ splits are lines.** An FST followed by SDQ gives one schedule line per SDQ location with that quantity, the
    location filled, and the unit from SDQ01 (or else from UIT/PO4). If the SDQ quantities do not add up to FST01,
    `map.totals` says so and both are kept. Why: the demand per location is what VICS forecasts carry. Without SDQ,
    there is one line with FST01.

16. **The shapes are a preview.** The new classes do not fall under ADR 0004 until E2 writing lands. Then they freeze
    with `test/data/model/{order,order_response,despatch_advice,delivery_schedule}_v1.csv`, checked like
    `invoice_v1.csv`. Until then, README, the guide and `erpl_edi_model()` mark them "preview: fields may still be
    renamed".

## Class structures

Strings as in the invoice model (exact decimal text, ISO dates; empty is NULL). `Period {start_date, end_date}`,
`Location {SchemeId id; name; Address address}`, `ItemInstance {lot, serial, expiry_date, best_before_date}`.

```cpp
struct OrderLine {                    // order and order change
  std::string id, status_code /*UNCL1229, change only*/, quantity, unit, net_amount, accounting_reference;
  std::string partial_delivery;       // "true"/"false"/"" -> BOOLEAN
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
  std::string id, order_line_id, status_code; std::vector<std::string> status_detail;
  std::string quantity, unit, backorder_quantity;
  Price price; Item item, substituted_item; Period promised_delivery; std::vector<Note> notes;
};
struct OrderResponse : Header {
  std::string response_code, response_code_source, order_reference, order_issue_date, sales_order_reference;
  Party buyer, seller; Period promised_delivery; Totals totals; std::vector<ResponseLine> lines;
};
struct Package { std::string id, parent_id, level, level_code, type_code, count;
                 std::vector<std::string> ssccs; std::vector<SchemeId> other_marks;
                 std::string gross_weight, gross_weight_unit; };
struct DespatchLine {
  std::string id, package_id, order_reference, order_line_id;
  std::string quantity, unit, ordered_quantity, outstanding_quantity, outstanding_reason;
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
struct ScheduleLine { std::string commitment, commitment_code, quantity, unit, quantity_basis, date_kind,
                      period_type, period_code; Period period; Location location; };
struct Receipt { std::string quantity, unit, date, reference; };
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
| references | Contract, QuotationDocumentReference, … | RFF CT, VN, AAK, … | REF, BEG04 (release) |
| buyer / seller / invoicee / delivery_party | BuyerCustomerParty, SellerSupplierParty, AccountingCustomerParty, Delivery/DeliveryParty | NAD BY / SU (SE) / IV / DP (ST) | N1 BY / SE (VN) / BT / ST |
| currency, delivery_terms | DocumentCurrencyCode, DeliveryTerms | CUX, TOD | CUR, FOB |
| lines: id, quantity, unit | LineItem/ID, Quantity@unitCode | LIN 1082, QTY 21 (else 1) | PO101, PO102, PO103 |
| line price | Price/PriceAmount, BaseQuantity | PRI AAA (else AAB) | PO104 + PO105 basis |
| line item | Item ids, Name | LIN 7140, PIA, IMD | PO106+ pairs, PID F |
| line requested_delivery | LineItem/Delivery/RequestedDeliveryPeriod | line DTM 2 | line DTM 002, SCH |
| totals | AnticipatedMonetaryTotal | UNS S + MOA 79/86/128 | AMT TT |
| order change only | SequenceNumberID, OrderReference, LineStatusCode | — | — |

**OrderResponse (`read_order_response`)**

| Model | UBL OrderResponse | X12 855 |
|---|---|---|
| number, issue_date | ID, IssueDate | BAK08 (seller order), BAK09 (else ST02/GS04 with info) |
| response_code | OrderResponseCode | BAK02: AD, AK, AT → AP; AC → CA; RD, RJ → RE |
| order_reference, order_issue_date | OrderReference/ID, IssueDate | BAK03, BAK04 |
| line status | LineItem/LineStatusCode | ACK01 per decision 12 (IA → 5, IR → 7, IC IQ IP DR IB IS → 3) |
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
| package id, parent | THU/ID (decision 9), nested Package | CPS 7164, 7166 | HL01, HL02 (T, P) |
| package type_code, count | TransportHandlingUnitTypeCode, PackagingTypeCode | PAC C202 7065, PAC 7224 | PO4 / TD1 01–02 |
| ssccs, other_marks | THU/ID (decision 7) | PCI 33E + GIN BJ (up to 5 per GIN); other GIN | MAN GM; other MAN |
| line package_id | the line's THU | the innermost CPS that has a PAC | the nearest T or P ancestor (decision 8) |
| line quantity, unit | DeliveredQuantity | QTY 12 | SN102, SN103 |
| ordered / outstanding | OutstandingQuantity, OutstandingReason | QTY 21; QVR | SN105 |
| order_reference, order_line_id | OrderLineReference/OrderReference/ID, LineID | RFF ON (1154, 1156) | PRF01 of the O ancestor; LIN01 |
| item | Item ids, Name | LIN, PIA, IMD | LIN pairs, PID F |
| instances | ItemInstance/LotIdentification, SerialID, ExpiryDate, BestBeforeDate | GIN BX (lot), BN (serial); DTM 36, 361 | LIN LT, REF LT; DTM 036 |

A CPS without PAC is structure only. A CPS with several PACs gives packages `<cps>.<k>`, and its lines point to
`<cps>.1` with `map.repeated`.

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
| schedule location | SDQ location/quantity pairs (decision 15) |
| last_receipts, cumulative | SHP 01 (discrete) / 02 (cumulative) with SHP03 011/050 and SHP04, SHP05 |
| not carried | ATH, SDP, TD5, REF inside LIN (raw only, `map.not_carried`) |

## Tests and fixtures

Every row in `test/data/MANIFEST.toml` is pinned with its SHA-256. Committed files have their LICENSE next to them
(`docs/dev/FIXTURE-SOURCES.md` gets the new rows).

| Class / syntax | Committed (licence) | Fetched only (no licence) |
|---|---|---|
| UBL Order, OrderResponse, OrderChange, DespatchAdvice | — | peppol-poacc (already in the manifest): Order_Example + UC1–6, OrderResponse(+Advanced) + UC1–5 + sc1–5, OrderChange_Example + sc1–3, DespatchAdvice_Example + UC1–5 |
| CII Order-X | akretion order-x-basic, order-x-comfort (BSD, committed) | — |
| ORDERS | staedi orders-with-group (committed); smooks ORDERS_D.03B_Interchange (Apache); gofact eancom_ord (MIT) | Pagero ORDERS D96A |
| 850 | staedi invoice810_po850_dual (committed); stupidedi PO850 pass, X357 basic-po (BSD-3); EDI.Net x12.850a (MIT) | — |
| 855 | stupidedi PR855 pass, X358 po-ack-minor-changes, po-ack-ship-details (BSD-3); node-x12 855 (MIT) | — |
| DESADV | apiome 03-typical-desadv-d01b (Apache, **synthetic**, SSCC); ediflow eancom desadv (MIT, **synthetic**) | Pagero DESADV D96A |
| 856 | stupidedi SH856 fail/2 (S/O/I) and 002001 fail/1 (S/T/I/P, item above pack) (BSD-3; "fail" in stupidedi's grammar, readable); lailarallc walmart 856_clean (MIT, **synthetic**, MAN GM) | — |
| 830 | stupidedi PS830 pass (BSD-3, FST C/D/F); pyedi830 test_edi_830_forecast (MIT, VICS 005010, SDQ, an excerpt: SE/CTT counts do not match) | — |

Files with no licence (peppol-poacc, Pagero), proprietary ones (civiccoders/simple-edi) and AGPL ones
(imapanda/libredi) are never committed. Synthetic files are marked so in the manifest comment and in the test names.

**Stories (SQL, the DoD; expected values read by hand from the files, the segment quoted in the test):**
1. *ASN inbox* (the done-when query) over three files:
   - lailarallc 856: SSCC 000787420312340014 holds two articles (48 and 72 CS); 000787420312340021 holds 36 CS.
   - apiome DESADV: `00312345678900001234` becomes 312345678900001234, with the AI info and a check-digit warning;
     count 3; WIDGET-001 100 and GADGET-007 50.
   - Peppol DespatchAdvice UC3 (fetched): 340123450000000014 holds lines 1 and 2 (10 and 23 EA), with a check-digit
     warning; 354123450000000106 holds lines 3 and 4 (500 and 12 EA).
2. *Item above pack:* stupidedi 002001 856. Item 6500012G00 gives two lines, 76 and 100 PC, in packs HL 6 and 7.
   `edi.structure.hl_parent` is absent.
3. *Forecast* (the done-when query) on pyedi830: article 10060383117488, 2023-W05 144 and 2023-W06 216; article
   10060383103115, 175 and 325. The SDQ sums match, so there is no `map.totals`. stupidedi PS830: flexible periods
   are left out of the week query, `commitment` is `firm` and `planning`.
4. *Order confirmations:* stupidedi X358 minor-changes: line 1 has `status_code` 3 with `status_detail` [IP, DR, IQ,
   IS], line 2 has 5, line 3 has 7; `response_code` CA. Peppol UC1–5 cover AP, RE and CA.
5. *Orders from three syntaxes:* staedi ORDERS C1441747, the 850 in staedi's dual file (S115921858, three PO1 lines
   of 150, 50 and 25 EA), and Peppol Order_Example. The same SQL gives buyer, seller, lines and quantities.
6. *Wrong class:* `read_despatch_advice` on an invoice gives `not_a_despatch_advice`; the parked RECADV and DELFOR
   samples (smooks, apiome, used as fixtures only) give `map.not_yet` with their raw tree.

**Unit tests (Catch2):** `BuildHlTree` with an unknown parent, a forward parent, a duplicate HL01, a cycle, 100 levels
and 10 000 HLs; the SSCC normaliser (17, 18, 19, 20 digits, `00` prefix, a check digit, letters); the 1229/855 status
reduction.

**Hostile input:** every new sample becomes a fuzz seed (`test/fuzz/corpus/edi`). Bounded runs under `ulimit -v` on a
856 with 100 000 HLs in one chain, a GIN with 999 repetitions, and a UBL DespatchAdvice with 100 000 lines sharing
one THU: rows or `edi.syntax.limit`, never a crash or quadratic time (THU dedupe is a hash map).

## Docs
- **Guide 08 `08-orders-and-despatch.md`:** the five readers, packages and SSCCs (the done-when query, plus a
  recursive CTE from an inner carton up to its pallet SSCC), confirmations, the week recipe and its limits
  (decision 13), and the preview note. Snippets run in `check_docs`.
- **README:** the class table with the parked messages and the "preview" mark.
- **Skill:** `plugins/erpl-edi/skills/erpl-edi-read-inbox/SKILL.md` gets ASN matching and forecasts.
- **Example:** `examples/09_asn_and_forecast.sql`, run in CI like the others.
- **Guide 03:** `edi.structure.hl_parent` and the new `not_a_*` statuses.

## Risks
- **SSCCs rest on synthetic EDI and fetched Peppol files.** No permissive real DESADV or 856 with SSCCs exists. The
  cross-syntax story needs fetched fixtures (it skips without them, like the other fetched tests). A committed-only
  variant runs on the synthetic files.
- **Check digits fail in real-looking samples** (Peppol UC3, apiome). The warning must stay a warning.
- **Dialects:**
  - HL order differs by retailer.
  - A CPS with several PACs is resolved by a convention (`<cps>.<k>`).
  - 830 FST03 codes differ in practice (`X` in pyedi830 → `other`).
  - Flexible 830 periods (stupidedi: 2003-04-01 to each date) fit no week and are left out.
- **The registry refactor touches released invoice code** (`register_read`, `edi_document`, `edi_types`). It lands as
  its own commit, with every invoice test unchanged and green.
- **The STRUCT → VARIANT cast in 2.0.1** (decision 3) is unproven until its first test.
- **Preview shapes** may still change, and users who store them now may have to rebuild.

## Out of scope
- Writing (next ADR).
- EDIFACT ORDRSP, RECADV, DELFOR, DELJIT; X12 860/861/862; VDA; ENGDAT; UBL ReceiptAdvice, OrderCancellation,
  OrderAgreement.
- 997/CONTRL acknowledgements.
- Reconciling documents with each other (order ↔ response ↔ ASN ↔ invoice) beyond the SQL recipes in guide 08.
- Spreading forecast quantities over weeks and differencing cumulative quantities.
