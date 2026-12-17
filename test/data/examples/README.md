# Example data

Small EDI files written by hand for the runnable examples in `examples/`. They are not from a trading partner
and carry no real company, order or pallet.

| File | What it is |
|---|---|
| `po-4711-850.edi` | X12 850 purchase order PO-4711, three lines: 100 DICHT-01, 40 PUMPE-40, 10 FILTER-7 |
| `po-4711-855.edi` | X12 855 confirmation of PO-4711: line 1 accepted, line 2 changed to 30, line 3 rejected |
| `po-4711-856.edi` | X12 856 advance ship notice for PO-4711: one pallet (SSCC 340123450000000017) with 100 of line 1 and 20 of line 2 |

All three are version 004010 with correct envelope counts (SE01, GE01, IEA01, matching control numbers).
Used by `examples/11_order_to_asn.sql`.
