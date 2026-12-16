# stupidedi 856 fixtures

BSD-3-Clause (`LICENSE`), https://github.com/kputnam/stupidedi at commit 6ba837e6afabcb560885c14fc8307529985e337f.

- `002001__SH856__fail__1.edi`: unchanged, `spec/fixtures/002001/SH856/fail/1.edi`. "fail" is stupidedi's grammar
  verdict; the file reads fine. Two 856s in one interchange; the first has S/T/I and S/T/I/P (an item above its packs).
- `004010__SH856__fail__2.edi`: unchanged, `spec/fixtures/004010/SH856/fail/2.edi`. S/O/I.
- `002001__SH856__fail__1_packs_without_sn1.edi`: **hand-edited synthetic**, derived from the first file for ERPL
  (ADR 0008, E2): the two `SN1` segments under packs HL 6 and HL 7 are removed and the first `SE` count is 45, so
  the item's 176 cannot be split over the packs.
- `002001__SH856__fail__1_item_pack_mismatch.edi`: **hand-edited synthetic** from the first file: the `SN1` of packs
  HL 6 and HL 7 say 30 and 30 (were 76 and 100), so they disagree with the item's `SN1**176*PC`. Counts unchanged.
- `002001__SH856__fail__1_item_without_sn1.edi`: **hand-edited synthetic** from the first file: the item HL 5 has no
  `SN1` (was `SN1**176*PC`) and pack HL 7 has no `SN1` (was `SN1**100*PC`); only pack HL 6 keeps `SN1**76*PC`. The
  first `SE` count is 45.

## 830, 850 and 855 files (ADR 0008, E2)

Unchanged from the same commit: `004010__PS830__pass__1.edi` (`spec/fixtures/004010/PS830/pass/1.edi`),
`004010__PR855__pass__1.edi` (`PR855/pass/1.edi`), `004010__X358__*.edi` (the four `X358 SC855 ...` pass files) and
`004010__X357__basic-po.edi` (`X357 SC850 .../pass/basic-po.edi`).
