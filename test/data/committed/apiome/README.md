# apiome fixtures

- `03-typical-desadv-d01b.edi`: unchanged from https://github.com/apiome/apiome (commit
  5d81b464375bb41755787a107b189498e65b702e, `apiome-ui/examples/edifact/`), Apache-2.0 (`LICENSE`). A **synthetic**
  sample written for apiome's UI, not a real trading file: one CPS, `PAC+3++201`, one `GIN+BJ` with a 20-digit
  `00` + SSCC value.
- `desadv_pallet_carton.edi`: **hand-edited synthetic**, derived from the file above for ERPL (ADR 0008, E2), also
  Apache-2.0. CPS 1 is a pallet (`PAC+1++201`, `GIN+BJ` with a valid SSCC `340123456789012340`); CPS 2 and 3 (parent
  1) are cartons (`PAC+++CT`: no count, no GIN) that hold the LINs. The same article is split over the two cartons (60 + 40).
  No SSCC exists on the cartons, which is the case no real sample covers.
