# Hand-written EDI edge cases

Written by hand for the error stories of ADR 0006; there is no public sample with these faults.
Each file's purpose, with the segment counts checked by hand:

| File | What it holds |
|---|---|
| `broken_middle.edi` | Three EDIFACT INVOIC D96A messages. The second (`INV-2`) has no UNT: a new UNH starts after its DTM. Messages 1 and 3 are complete (UNT 7, seven segments each, currency EUR); UNZ says 3. |
| `mixed_syntax.edi` | One file, two interchanges: an EDIFACT INVOIC D96A (`MIX-1`: 2 × 10.00 EUR, UNT 14) and then an X12 810 (`MIX-2`: 3 × 5 = 15.00 USD, no CUR, SE 8, CTT 1). Both invoices must be read. |
| `unz_count.edi` | One EDIFACT interchange with two complete INVOIC messages (`MIX-1`, `MIX-3`, UNT 14 each) whose UNZ says 5: one envelope error, reported once. |
| `ctt_wrong.edi` | One X12 810 (`CTT-1`) with one `IT1` line whose `CTT*2` says two: `edi.structure.line_count`, an error row in `validate_document`. |
