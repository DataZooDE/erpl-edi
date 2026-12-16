# lailarallc fixtures

- `856_clean.edi`: unchanged from https://github.com/lailarallc/edi-preflight (commit
  8f2dabccda29451d2ee566e685e344120f16dbc7, `samples/walmart/856_clean.edi`), MIT (`LICENSE`). A **synthetic**
  Walmart-style 856 (005010) written for the project's validator: S, O, two P HLs with `MAN*GM`, items below the
  packs, no T HL.
- `856_pallet_only_sscc.x12`: **hand-edited synthetic**, derived from the file above for ERPL (ADR 0008, E2), also
  MIT. An `HL T` with `MAN*GM*340123456789012340` sits above the two P HLs, whose own MANs are removed; HLs are
  renumbered, `CTT` and `SE` counts adjusted. It covers an SSCC on the pallet only.
