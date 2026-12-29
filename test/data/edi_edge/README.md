# Hand-written EDI edge cases

`groups/` holds one file per message type (INVOIC, ORDERS, DESADV, 810, 850, 855, 856, 830) in which every segment group
of the tables of the `segments` column occurs, in the header and on lines, with segments that no table has (`ZZZ`, `XQ`)
and labels that occur twice. `codegen/golden_segments.py` writes these files (do not edit them by hand) and their
positions, `test/data/golden/segments_groups.csv`.

Written by hand for the error stories of ADR 0006; there is no public sample with these faults.
Each file's purpose, with the segment counts checked by hand:

| File | What it holds |
|---|---|
| `broken_middle.edi` | Three EDIFACT INVOIC D96A messages. The second (`INV-2`) has no UNT: a new UNH starts after its DTM. Messages 1 and 3 are complete (UNT 7, seven segments each, currency EUR); UNZ says 3. |
| `mixed_syntax.edi` | One file, two interchanges: an EDIFACT INVOIC D96A (`MIX-1`: 2 × 10.00 EUR, UNT 14) and then an X12 810 (`MIX-2`: 3 × 5 = 15.00 USD, no CUR, SE 8, CTT 1). Both invoices must be read. |
| `unz_count.edi` | One EDIFACT interchange with two complete INVOIC messages (`MIX-1`, `MIX-3`, UNT 14 each) whose UNZ says 5: one envelope error, reported once. |
| `invoic_line_groups.edi` | One EDIFACT INVOIC D.01B (`RE-2026-0105`, UNT 48): two pallets with their orders (`PAC`, `PCI`, `RFF+ON`) and no order in the header; line 1 with `DGS`, an `RFF+ON` after `MOA` without `PRI`, its own `NAD+DP` and `ALC`; line 2 with an `RFF+ON` for the line and one for its carton. The lines (460.00 + 120.00) add up to `MOA+79` 580.00. |
| `invoic_out_of_order.edi` | One EDIFACT INVOIC D.96A (`RE-2026-0212`, UNT 38) whose segments are not all where the directory has them: `DTM+137` after the `FTX` of a reference, `AJT` on the line, an `RFF` in the line's `ALC`, and `EQD`, `DTM`, `CUX` and `LOC` between the totals. 10 × 20.00 − 10.00 = 190.00, + 36.10 VAT = 226.10, − 26.10 prepaid = 200.00. |
| `invoic_amounts_unreadable.edi` | One interchange with nine EDIFACT INVOIC D.96A messages, each 10 × 10.00 = 100.00 and 19.00 VAT. In the first eight one amount of the summary, named by the invoice number (`RE-tax`, `RE-charges`, ... `RE-rounding`), has a letter O for a zero: its column is NULL (`map.value`), and the totals that need it cannot be checked. The ninth (`RE-too-large`) states 1234567890123456.00 as amount due, which does not fit into the column. |
| `ctt_wrong.edi` | One X12 810 (`CTT-1`) with one `IT1` line whose `CTT*2` says two: `edi.structure.line_count`, an error row in `validate_document`. |
| `810_line_tax_unreadable.x12` | One X12 810 (`INV-5522`, SE 10): 10 × 10.00 with `TXI*VA*1O.00` on the line, a letter O for a zero, and `TDS` 110.00. The tax is unknown, so the totals cannot be checked; 100.00 against 110.00 is no finding. |
| `810_sales_tax.x12` | One X12 810 (`INV-5521`, SE 11) with a US sales tax: 10 × 10.00 + 4 × 2.50 = 110.00, `TXI*ST` 9.08 (8.25 %), `TDS` 119.08. The tax has no column (`map.other_tax`), but the reader knows it, so its totals check is silent. |
| `hl_late_parent.x12` | One X12 856 (`LATE-1`, SE 10): the item `HL*2*3*I` names HL 3 as its parent, which only comes later (`HL*3*1*O`): `edi.structure.hl_parent`; the item's `SN1**5*EA` is still read. |
| `hl_duplicate.x12` | One X12 856 (`DUP-1`, SE 10): two packs `HL*2*1*P` with the same id; the second gives `edi.structure.hl_parent`. |
| `cps_duplicate.edi` | One EDIFACT DESADV D.01B (`DUP-2`, UNT 14): two `CPS+2+1`; the second gives `edi.structure.cps_parent`, its line `B-2` (QTY 7) is still read. |
| `830_unknown_basis.x12` | One X12 830 (`NB-1`, SE 8) whose `BFR05` is `Z` (neither A nor C: `quantity_basis` NULL with `map.value`); article `ART-9` with `FST*10*C*W*20260105*20260111` and `FST*20*C*W*20260112` (no end date). Neither line is in the week recipe; both must be in what it left out. |
