# staedi fixtures

Apache-2.0 (`LICENSE`), from the StAEDI project's test resources; the upstream files are pinned in
`test/data/MANIFEST.toml`.

Hand-edited derivative for ERPL (not upstream, not in the manifest):
- `orders_718_range.edi`: **hand-edited synthetic** from `orders-with-group.edi` (ADR 0008, E2): a header
  `DTM+2:20010510-20010515:718` after `DTM+137`, a line `DTM+2:20010511-20010512:718` after `QTY+59:12`, and
  `UNT+23` (was 21).
