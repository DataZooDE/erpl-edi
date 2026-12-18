# Frozen records of invoice_to_invoic02 (ADR 0011 decision 11)

The output of `invoice_to_invoic02` as it was BEFORE the ADR 0011 refactor, one `<path>.records.csv` per
committed e-invoice that encodes (46 of the 189 files `read_invoice` reads with status ok or warning). The
refactored macro must reproduce each file byte for byte. Never regenerate them from a build after the
refactor: equality with itself would prove nothing.

- Written by `scripts/freeze_invoic02_golden.sh` on 2026-12-17 with DuckDB v2.0.1, erpl_edi built from main
  76c4eef (the extension reports `7ac3ecccf4`; `src/` is equal to 70ee665, where this was frozen) and the
  community erpl_idoc v2026.12.09.
- Mapping: `mapping.csv` over `invoic02_default_mapping()` (rows replaced by kind and source). Control record:
  fixed in the script.
- `INDEX.csv`: every candidate file, with `frozen` or the rejection codes that kept it out.
