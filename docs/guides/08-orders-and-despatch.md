# 08 Orders and despatch advices

> **Preview.** The order, order change, order response, despatch advice and delivery schedule classes may still
> rename fields before writing them ships. Pin the extension version in integrations. `erpl_edi_model()` marks
> their top-level fields as preview.

Buyers and suppliers who read invoices with `read_invoice` also exchange orders, order confirmations,
despatch advices (ASNs) and forecasts, in the same syntaxes. Each class has its own reader, with the same
arguments and fixed columns as `read_invoice`; `read_document` reads every class through one door.

| Class | Reader | Reads |
|---|---|---|
| order | `read_order` | purchase order: Peppol BIS / UBL Order, EDIFACT ORDERS, X12 850 |
| order change | `read_order_change` | change order: Peppol BIS / UBL OrderChange |
| order response | `read_order_response` | order confirmation, purchase order acknowledgement: Peppol BIS / UBL OrderResponse, X12 855 |
| despatch advice | `read_despatch_advice` | ASN, advance ship notice: Peppol BIS / UBL DespatchAdvice, EDIFACT DESADV, X12 856 |
| delivery schedule | `read_delivery_schedule` | forecast, planning schedule, release: X12 830 |

Parked until real files exist: EDIFACT ORDRSP, ORDCHG, DELFOR, DELJIT and RECADV, X12 860, 861 and 862, UBL
ReceiptAdvice and CII Order-X. They keep `map.not_yet` and their raw tree in `read_document` (`unmapped`).

Columns, in order: the fixed columns (`filename`, `document_index`, `status`, `format`, `syntax`,
`container`, `version`, `profile`), the class fields with the shared header first (`specification_id`,
`business_process`, `type_code`, `number`, `issue_date`, `issue_time`, `currency`, `notes`,
`document_references`, `other_parties`) and `envelope` last, then `raw` (with `include_raw := true`),
`warnings` and `error`. No column needs quoting.

A document of another class gives `status` `not_an_order`, `not_an_order_change`, `not_an_order_response`,
`not_a_despatch_advice` or `not_a_delivery_schedule`, with the warning `read.not_an_order` (and so on) and
NULL class columns, as `read_invoice` does for `not_an_invoice`. `status 'ok'` needs a minimum per class,
otherwise `map.missing` names the column:

| Class | Minimum |
|---|---|
| order, order change | number, issue date, one line |
| order response | order reference and response code |
| despatch advice | number, one line |
| delivery schedule | number, one item |

## Roles

Each class keeps Peppol's names for its parties:

| Role | Order | OrderResponse | DespatchAdvice | DeliverySchedule |
|---|---|---|---|---|
| buys | `buyer` | `buyer` | `buyer` | `buyer` |
| sells / supplies | `seller` | `seller` | `supplier` | `supplier` |
| receives goods | `delivery_party` | — | `customer` | `items[].ship_to` |
| is invoiced | `invoicee` | — | — | — |
| ships from | — | — | `ship_from` | `items[].ship_from` |

A party in a role the class has no column for is in `other_parties`, with its qualifier as `role`.

## Orders

The same SQL over ORDERS and 850, one row per line:

```sql
SELECT format, number, buyer.name, line.id, line.quantity, line.unit, line.unit_source,
       coalesce(line.item.standard_id.id, line.item.seller_item_id, line.item.buyer_item_id) AS article
FROM (SELECT format, number, buyer, unnest(lines) AS line
      FROM read_order(['test/data/committed/staedi/orders-with-group.edi',
                       'test/data/committed/stupidedi/004010__X357__basic-po.edi']))
ORDER BY ALL;
```

An X12 date with six digits (`BEG05` `040317`) is no date: `issue_date` is NULL with a `map.value` warning
at `issue_date`, and the text is in `raw`.

## Order changes

`read_order_change` has the order columns plus `sequence_number`, `order_reference` and, per line,
`status_code` (UNCL1229) with its word in `line_status`: `added`, `deleted`, `changed`, `unchanged`. A
change carries only the lines it is about. The latest status per order and line comes from the highest
`sequence_number`:

```text
SELECT order_reference, l.id, arg_max(l.line_status, sequence_number::INTEGER) AS latest_status
FROM read_order_change('orders/**'), unnest(lines) AS u(l)
GROUP BY ALL ORDER BY ALL;
```

`read_order` on an order change gives `not_an_order`, and `read_order_change` on an order
`not_an_order_change`.

In EDI the header's own segment wins: a date, contract or currency that stands in a loop (transport, schedule, reference,
amount) counts only where the header has none, and a line's values are never the order's (only its currency, where the
header names none). An ORDERS line without its own `DTM+2` is requested from the first to the last date of its schedules
(`SCC`).

## Order confirmations

`response_code` is UNCL1225 and `response` its word: `accepted` (AP), `rejected` (RE),
`conditionally_accepted` (CA), `acknowledged` (AB). UBL OrderResponseCode is read as written. X12 BAK02 is
normalised: AD, AK and AT give AP, AC gives CA, RD and RJ give RE; any other code gives NULL with
`map.value`. `response_code_source` keeps the code as written.

An ORDERS line's `quantity` is its own `QTY+21`, else its own `QTY+1`, else the sum over its schedules (`SCC`) when they
are in one unit; a stage's (`STG`) quantity is not the line's. An 850 without `CTT` whose only `AMT*TT` stands in the last
line has it as the order's total.

Lines: `status_code` (UNCL1229) and `line_status` its word. An X12 855 line may have several ACK segments;
all their codes are in `status_detail`, and the line's code is 7 (`rejected`) if any ACK rejects, else 2
(`deleted`), else 3 (`changed`), else 5 (`accepted`). An unknown ACK01 gives NULL with `map.value`. A line
without ACK has `line_status` NULL with the info `map.missing`: silence is not acceptance. Only the ACK of the line
itself counts, not the one of a sub-line (`SLN`). Where neither ACK nor SCH promises a date, the line's `DTM` 067 or 068
does. An 855 without
`BAK09` takes the date of `GS04` (info `map.assumed`).

Which lines did the supplier not simply accept?

```sql
SELECT number, order_reference, response, l.order_line_id, l.line_status, l.status_detail, l.quantity
FROM read_order_response(['test/data/committed/stupidedi/004010__X358__po-ack-minor-changes.edi',
                          'test/data/committed/stupidedi/004010__PR855__pass__1.edi']), unnest(lines) AS u(l)
WHERE l.line_status IS DISTINCT FROM 'accepted'
ORDER BY ALL;
```

`IS DISTINCT FROM` keeps the lines without a status; `<> 'accepted'` would drop them.

`unnest(lines)` drops a confirmation without lines, and a rejection often has none (stupidedi's rejected X358:
`BAK*11*RJ*XX-1234`, no PO1). Ask at the header first:

```sql
SELECT filename, order_reference, response, response_code_source
FROM read_order_response(['test/data/committed/stupidedi/004010__X358__basic-po-ack-rejected.edi',
                          'test/data/committed/stupidedi/004010__X358__basic-po-ack-accepted.edi'])
WHERE response IS DISTINCT FROM 'accepted'
ORDER BY ALL;
```

## Despatch advices: packages and lines

`packages` is a flat list. Each package has `id`, `parent_id` and `depth` (1 is outermost). `level` is a
position in the tree, not a package type: `outer` (nothing above), `inner` (nothing below), `intermediate`
(both). A package alone is `outer`, so `level = 'outer'` does not mean pallet: use `type_code` for the kind.

Each line points at its innermost package (`package_id`), lists the path to the outermost one
(`package_path`) and carries the SSCCs of the nearest package on that path that has any (`ssccs`): a carton
without an SSCC shows its pallet's. When a quantity is spread over several packages in an unknown split, the
reader never splits it: `package_id` is NULL, `package_ids` lists the candidates and a `map.value` warning
names them. In an X12 856 whose item has its own SN1 above packs with theirs, the packs' quantities
must add up to the item's: otherwise the item's quantity is kept once, the split is unknown and `map.totals`
names both numbers. An item without SN1 takes the sum of its packs' SN1.

A DESADV line's quantity is its own `QTY+12`; without one it is added up from its packages (`SGP`, else `PCI`), when
they are in one unit. The quantity of its dangerous goods (`DGS`) is not the line's. The weight of a container (`EQD`)
is not the shipment's `gross_weight`.

`instances` has the lots, serials and their expiry and best before dates of a line, from the line itself (`GIN`; in an
856 `LIN` and `REF*LT`) and from its labels (`PCI`, `CLD`). From a DESADV every lot and serial is listed; from an 856
only lots are read, no serial numbers. They are paired only where the message makes it clear: one lot goes with every
serial, and lots and serials named in turn belong together; two lots named together next to a serial give one entry per
number. A date goes to a lot the same way, and where it is not clear whose it is, it is not listed and is in
`map.not_carried`. A serial next to several lots, without a date of its own, has one only when all of those lots have the same; else it has none, and a warning says so if one of them has a date. Of a number range (`from:to`) only the start is read, with a warning when the two differ. An 856 repeats a limited number
of entries over the lines of packs in one message (100,000, fewer when they are long); past that those lines have no
`instances`, with a warning. [ADR 0012](../adr/0012-partner-rules.md) has the rule in full.

The ASN inbox, one row per line with its SSCCs:

```sql
SELECT format, number, line.package_id, line.ssccs, line.order_reference, line.order_line_id,
       coalesce(line.item.standard_id.id, line.item.seller_item_id, line.item.buyer_item_id) AS article,
       line.quantity, line.unit, line.unit_source
FROM (SELECT format, number, unnest(lines) AS line
      FROM read_despatch_advice(['test/data/committed/apiome/03-typical-desadv-d01b.edi',
                                 'test/data/committed/lailarallc/856_clean.edi']))
ORDER BY ALL;
```

Articles per SSCC: `unnest(line.ssccs)` gives one row per SSCC. Do not sum quantities after it: a line with
two SSCCs would count twice.

**PAC count.** `packages[].count` is EDIFACT PAC 7224 as written, and `lines[].quantity` is the QTY 12 of
the line as written for its packaging group: it is never multiplied by `count`.

## Forecasts: demand per article and week

An X12 830 gives one `items` entry per article (`LIN`), each with its `schedule` lines. The reader keeps
the schedule as written:
- an FST without SDQ gives one line, `source 'fst'`, `quantity` = FST01;
- an FST with SDQ gives one line per SDQ location, `source 'sdq'`, the location filled, and every line
  carries the FST01 total in `period_total`. The sum of `quantity` is the demand; never sum
  `period_total`. If the SDQ quantities do not add up to FST01, the lines count and `map.totals` says so;
- `period_type` is `day`, `week`, `month`, `flexible` or `other` (FST03, with the code in `period_code`),
  `quantity_basis` `discrete` or `cumulative` (BFR05), `date_kind` `delivery`, `ship` or `other` (BFR04 DL, SH,
  or BB, KB, PD, with the code in `date_kind_code`), `commitment` `firm`, `planning`, `immediate` or
  `other` (FST02 C, D, A, Z, with the code in `commitment_code`).

An item keeps its own name and forecasts: the `PID` of a sub-item (`SLN`) is not its name, and an `NTE` in the item
does not end it.

Monthly or flexible quantities are never spread over weeks, and cumulative quantities are never
differenced. Weeks are a recipe: the ISO week of the period's middle, for discrete periods of at most seven
days that are neither `month` nor `flexible`, grouped by unit. The middle, because VICS forecasts use
Sunday-to-Saturday windows (2023-01-29 to 2023-02-04), whose start date falls in the ISO week before.

```sql
WITH l AS (SELECT coalesce(it.item.standard_id.id, it.item.buyer_item_id) AS article, unnest(it.schedule) AS sl
           FROM (SELECT unnest(items) AS it
                 FROM read_delivery_schedule(['test/data/committed/pyedi830/test_edi_830_forecast.edi',
                                              'test/data/committed/stupidedi/004010__PS830__pass__1.edi'])))
SELECT article, strftime(sl.period.start_date + ((sl.period.end_date - sl.period.start_date) // 2)::INTEGER, '%G-W%V') AS week,
       sl.unit, sum(sl.quantity) AS demand
FROM l
WHERE sl.quantity_basis = 'discrete' AND sl.period_type NOT IN ('month', 'flexible')
  AND sl.period.end_date >= sl.period.start_date AND sl.period.end_date - sl.period.start_date <= 7
GROUP BY ALL ORDER BY ALL;
```

What the recipe left out: compute its condition once as `eligible`; the demand is `eligible IS TRUE`, the
rest `eligible IS NOT TRUE`. `NOT (...)` would lose the lines whose condition is NULL (an unknown BFR05
gives `quantity_basis` NULL, an FST without end date a NULL `end_date`), so included + left out would no
longer be every line. Here: the seven flexible periods of the stupidedi 830, and the two lines of a
hand-written 830 with BFR05 `Z`, one of them without end date.

```sql
WITH l AS (SELECT unnest(it.schedule) AS sl
           FROM (SELECT unnest(items) AS it
                 FROM read_delivery_schedule(['test/data/committed/pyedi830/test_edi_830_forecast.edi',
                                              'test/data/committed/stupidedi/004010__PS830__pass__1.edi',
                                              'test/data/edi_edge/830_unknown_basis.x12']))),
     e AS (SELECT sl, sl.quantity_basis = 'discrete' AND sl.period_type NOT IN ('month', 'flexible')
                      AND sl.period.end_date >= sl.period.start_date
                      AND sl.period.end_date - sl.period.start_date <= 7 AS eligible
           FROM l)
SELECT CASE WHEN sl.period.start_date IS NULL OR sl.period.end_date IS NULL THEN 'no period dates'
            WHEN sl.quantity_basis IS NULL THEN 'no quantity_basis'
            WHEN sl.quantity_basis <> 'discrete' THEN sl.quantity_basis
            WHEN sl.period_type IN ('month', 'flexible') THEN sl.period_type
            ELSE 'not a period of at most seven days' END AS reason,
       sl.unit, count(*) AS lines, sum(sl.quantity) AS quantity
FROM e
WHERE eligible IS NOT TRUE
GROUP BY ALL ORDER BY ALL;
```

**The `other` trap.** An FST03 the reader does not know gives `period_type 'other'` (pyedi830 writes `X`
for its weekly windows). `WHERE period_type = 'week'` would miss those lines; the recipe filters on the
length of the period instead.

## Units

`unit` is UN/ECE Rec 20. X12 units go through a closed map (EA to C62, PC to H87, CA to XCS); any other code
is kept as written with a `map.value` warning. UBL and EDIFACT units are kept as written. `unit_source` is
always the code as written. Rec 20 synonyms are not merged: C62 and EA both mean one piece.

The reader never converts units, so a week with two units gives two rows in the recipe above. With a pack
size you know (here: a case holds 12 pieces, as the 830's `PO4*12` says), one CASE gives one unit:

```sql
WITH l AS (SELECT coalesce(it.item.standard_id.id, it.item.buyer_item_id) AS article, unnest(it.schedule) AS sl
           FROM (SELECT unnest(items) AS it
                 FROM read_delivery_schedule('test/data/committed/pyedi830/830_mixed_units.x12')))
SELECT article, strftime(sl.period.start_date + ((sl.period.end_date - sl.period.start_date) // 2)::INTEGER, '%G-W%V') AS week,
       sum(CASE WHEN sl.unit = 'XCS' THEN sl.quantity * 12
                WHEN sl.unit IN ('C62', 'EA') THEN sl.quantity END) AS pieces
FROM l
WHERE sl.quantity_basis = 'discrete' AND sl.period_type NOT IN ('month', 'flexible')
  AND sl.period.end_date >= sl.period.start_date AND sl.period.end_date - sl.period.start_date <= 7
GROUP BY ALL ORDER BY ALL;
```

A unit the CASE does not know gives NULL, which `sum` skips: list the units first
(`SELECT DISTINCT sl.unit`) so nothing is dropped unseen.

The ASN, confirmation and forecast checks above run as
[`examples/09_asn_and_forecast.sql`](../../examples/09_asn_and_forecast.sql).
[`examples/11_order_to_asn.sql`](../../examples/11_order_to_asn.sql) follows one purchase order through its
confirmation and despatch advice: ordered, confirmed, shipped and open per line.
