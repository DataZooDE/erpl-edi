# Hand-written EDI edge cases

Written by hand for the error stories of ADR 0006; there is no public sample with these faults.
Each file's purpose, with the segment counts checked by hand:

| File | What it holds |
|---|---|
| `broken_middle.edi` | Three EDIFACT INVOIC D96A messages. The second (`INV-2`) has no UNT: a new UNH starts after its DTM. Messages 1 and 3 are complete (UNT 7, seven segments each, currency EUR); UNZ says 3. |
