---
name: erpl-edi-orders-despatch
description: >
  Read purchase orders, order changes, order confirmations, despatch advices (ASN, advance ship notice) and forecasts
  into DuckDB with the erpl_edi extension (preview): read_order (EDIFACT ORDERS, X12 850, Peppol/UBL Order),
  read_order_change (UBL OrderChange), read_order_response (X12 855, UBL OrderResponse), read_despatch_advice
  (EDIFACT DESADV, X12 856, UBL DespatchAdvice: packages, SSCCs per line) and read_delivery_schedule (X12 830
  forecasts: demand per article and week). Use when the user wants to load or reconcile orders and confirmations,
  find lines a supplier did not accept, list what an ASN ships per pallet or SSCC, match ASNs to orders, or turn an
  830 forecast into weekly demand.
---

# Orders, despatch advices and forecasts with erpl_edi

## Setup

```text
-- get.erpl.io builds are not DuckDB-signed: start `duckdb -unsigned` (Python: config={'allow_unsigned_extensions': 'true'})
INSTALL erpl_edi FROM 'https://get.erpl.io';
LOAD erpl_edi;
```

These readers are a **preview**: column names may still change in a later release. Tell the user to pin the extension
version in an integration.

## Pick the reader

| The user has | Reader | Formats |
|---|---|---|
| purchase orders | `read_order(files)` | EDIFACT ORDERS, X12 850, Peppol/UBL Order |
| change orders | `read_order_change(files)` | Peppol/UBL OrderChange |
| order confirmations, PO acknowledgements | `read_order_response(files)` | X12 855, Peppol/UBL OrderResponse |
| ASNs, despatch advices, ship notices | `read_despatch_advice(files)` | EDIFACT DESADV, X12 856, Peppol/UBL DespatchAdvice |
| forecasts, planning schedules | `read_delivery_schedule(files)` | X12 830 |
| a folder of everything | `read_document(files, include_raw := false)` and `GROUP BY class` | all |

Every reader takes the arguments of `read_invoice` (`ignore_errors`, `allow_empty`, `maximum_object_size`, …) and has
its fixed columns (`filename`, `document_index`, `status`, `format`, …). A document of another class is a row with
status `not_an_order`, `not_an_order_change`, `not_an_order_response`, `not_a_despatch_advice` or
`not_a_delivery_schedule`. EDIFACT ORDRSP, ORDCHG, DELFOR, DELJIT, RECADV and X12 860 to 862 have no reader yet: they
are `unmapped` rows of `read_document`, with their segments in `edi_segments(files)`.

Party roles keep Peppol's names: an order has `buyer`, `seller`, `delivery_party`, `invoicee`; a despatch advice
`buyer`, `supplier`, `customer`, `ship_from`; a forecast has `buyer`, `supplier` and per item `ship_to`, `ship_from`.
Any other party is in `other_parties` with its qualifier as `role`.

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

Order changes carry only the lines they change; the latest status per line comes from the highest `sequence_number`
(`arg_max(l.line_status, sequence_number::INTEGER)`).

## Order confirmations

`response` is `accepted`, `rejected`, `conditionally_accepted` or `acknowledged`; `response_code_source` keeps the code
as written. A line's `line_status` is NULL when the supplier said nothing about it: silence is not acceptance, so always
filter with `IS DISTINCT FROM`, never `<>`:

```sql
SELECT number, order_reference, response, l.order_line_id, l.line_status, l.status_detail, l.quantity
FROM read_order_response(['test/data/committed/stupidedi/004010__X358__po-ack-minor-changes.edi',
                          'test/data/committed/stupidedi/004010__PR855__pass__1.edi']), unnest(lines) AS u(l)
WHERE l.line_status IS DISTINCT FROM 'accepted'
ORDER BY ALL;
```

A rejection often has no lines, and `unnest(lines)` drops it. Ask at the header first:
`WHERE response IS DISTINCT FROM 'accepted'` on `read_order_response(...)` without the unnest.

## Despatch advices (ASN)

One row per shipped line, with its package and SSCCs:

```sql
SELECT format, number, line.package_id, line.ssccs, line.order_reference, line.order_line_id,
       coalesce(line.item.standard_id.id, line.item.seller_item_id, line.item.buyer_item_id) AS article,
       line.quantity, line.unit, line.unit_source
FROM (SELECT format, number, unnest(lines) AS line
      FROM read_despatch_advice(['test/data/committed/apiome/03-typical-desadv-d01b.edi',
                                 'test/data/committed/lailarallc/856_clean.edi']))
ORDER BY ALL;
```

- `packages` is a flat list with `id`, `parent_id`, `depth` and `level` (`outer`, `intermediate`, `inner`: a position
  in the tree, not a pallet or carton; use `type_code` for the kind).
- A line's `ssccs` are those of the nearest package that has any, so a carton without an SSCC shows its pallet's.
- After `unnest(line.ssccs)`, do not sum quantities: a line with two SSCCs counts twice.
- When a quantity is spread over packages in an unknown split, `package_id` is NULL, `package_ids` lists the candidates
  and a `map.value` warning names them. Quantities are never split or multiplied by a package count.
- To match an ASN to its orders, join `line.order_reference` and `line.order_line_id` to `read_order`'s `number` and
  `line.id`.

## Forecasts: demand per article and week

`read_delivery_schedule` keeps the 830 as written: one `items` entry per article, each with `schedule` lines
(`period`, `period_type`, `quantity_basis`, `commitment`, `quantity`, `unit`). Weekly demand is a recipe: the ISO
week of the period's middle, for discrete periods of at most seven days that are not `month` or `flexible`:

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

- Never sum `period_total`: it repeats the FST01 total on every SDQ line. Sum `quantity`.
- Monthly, flexible and cumulative quantities are left out on purpose. To show what was left out, compute the
  condition once as `eligible` and select `eligible IS NOT TRUE`; `NOT (...)` loses lines whose condition is NULL.
- Do not filter on `period_type = 'week'`: unknown FST03 codes give `other`, and the recipe filters on the period's
  length instead.
- Units are UN/ECE Rec 20 (X12 EA becomes C62, CA becomes XCS) and are never converted: a week with two units gives
  two rows. List `SELECT DISTINCT sl.unit` before converting with a known pack size.

## When something does not read

`status`, `warnings` and `error` work as in `read_invoice`: `map.missing` names a column the class needs for `ok`
(order: number, issue date, a line; despatch advice: number, a line; confirmation: order reference and response code;
forecast: number, an item), `map.value` a value that did not fit, `map.totals` quantities that do not add up. The
erpl-edi-read-inbox skill explains the rules and `edi_segments`.

Guide: docs/guides/08-orders-and-despatch.md. Runnable examples: examples/09_asn_and_forecast.sql (ASNs, confirmations, weekly demand) and
examples/11_order_to_asn.sql (one purchase order through confirmation and ASN: ordered, confirmed, shipped, open).
