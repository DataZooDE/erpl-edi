# pyedi830 fixtures

- `test_edi_830_forecast.edi`: unchanged from https://github.com/dev0088/pyedi830 (commit
  b9fa5fde2c17f6cb0b1a2402f3f7ff8219814b78, `test/test_edi_830_forecast.edi`), MIT (`LICENSE`). A VICS 005010 830
  forecast with FST and SDQ; an excerpt (its `SE` and `CTT` counts do not match).
- `830_sdq_mismatch.x12`: **hand-edited synthetic**, derived from the file above for ERPL (ADR 0008, E2), also MIT.
  One item, one `FST*100` with `SDQ` 40 + 50: the locations do not add up to the stated total.
- `830_mixed_units.x12`: **hand-edited synthetic**, same origin: the first week's second SDQ of the first item uses
  unit `EA` instead of `CA`, so the weekly recipe gives two rows per week.
