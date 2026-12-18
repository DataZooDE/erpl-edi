# blueseer ACME_IDOC_INVOIC02out.txt, read by hand

Read from the raw bytes (a column ruler over each line), not from any program's output. Positions: the control
record is SAP's EDI_DC40 (524 characters); a data record is SEGNAM 30, MANDT 3, DOCNUM 16, SEGNUM 6, PSGNUM 6,
HLEVEL 2, then SDATA from character 63, sliced by the field offsets of `invoic02.dict.csv`. Values are
right-trimmed; inner blanks are kept (`ACME    #3205`). SEGNAM holds the segment definition (`E2EDK01005`);
the table names the segment type. `C` is the control record.

`scripts/test_golden_idoc.py` checks that `codegen/golden_idoc.py` gives every value below. Columns: SEGNUM
as written, segment type, field, value.

What the file is (ADR 0011, "Samples and definitions"): a real SD billing output (direction 1, DOCREL 750,
CIMTYP `ZINVOIC02_EXT`), an excerpt. SEGNUM has gaps (to 379), E1EDS01 001 says 11 items and the file has 2,
and the two lines (474.37 + 306.94 = 781.31) do not add up to the stated net total 7349.68. USD, US tax with a
jurisdiction code (E1EDP04 TXJCD).

## Control record

| segnum | segnam | field | value |
|---|---|---|---|
| C | EDI_DC40 | TABNAM | `EDI_DC40_U` |
| C | EDI_DC40 | MANDT | `110` |
| C | EDI_DC40 | DOCNUM | `0000000010276229` |
| C | EDI_DC40 | DOCREL | `750` |
| C | EDI_DC40 | STATUS | `30` |
| C | EDI_DC40 | DIRECT | `1` |
| C | EDI_DC40 | OUTMOD | `2` |
| C | EDI_DC40 | IDOCTYP | `INVOIC02` |
| C | EDI_DC40 | CIMTYP | `ZINVOIC02_EXT` |
| C | EDI_DC40 | MESTYP | `INVOIC` |
| C | EDI_DC40 | MESCOD | `810` |
| C | EDI_DC40 | STD | `X` |
| C | EDI_DC40 | STDMES | `810` |
| C | EDI_DC40 | SNDPOR | `IDOCEN` |
| C | EDI_DC40 | SNDPRT | `LS` |
| C | EDI_DC40 | SNDPRN | `PENCLNT110` |
| C | EDI_DC40 | RCVPOR | `XXX810` |
| C | EDI_DC40 | RCVPRT | `KU` |
| C | EDI_DC40 | RCVPFC | `RG` |
| C | EDI_DC40 | RCVPRN | `0009999999` |
| C | EDI_DC40 | CREDAT | `20221028` |
| C | EDI_DC40 | CRETIM | `220249` |
| C | EDI_DC40 | SERIAL | `20221028220248` |

## Header

| segnum | segnam | field | value |
|---|---|---|---|
| 000001 | E1EDK01 | ACTION | `` |
| 000001 | E1EDK01 | CURCY | `USD` |
| 000001 | E1EDK01 | HWAER | `USD` |
| 000001 | E1EDK01 | WKURS | `1.00000` |
| 000001 | E1EDK01 | ZTERM | `ZMA` |
| 000001 | E1EDK01 | KUNDEUINR | `` |
| 000001 | E1EDK01 | EIGENUINR | `` |
| 000001 | E1EDK01 | BSART | `INVO` |
| 000001 | E1EDK01 | BELNR | `0012345678` |
| 000001 | E1EDK01 | NTGEW | `46941.732` |
| 000001 | E1EDK01 | BRGEW | `47868.252` |
| 000001 | E1EDK01 | GEWEI | `LBR` |
| 000001 | E1EDK01 | FKART_RL | `LR` |
| 000001 | E1EDK01 | RECIPNT_NO | `0001234567` |
| 000001 | E1EDK01 | FKTYP | `L` |
| 000008 | E1EDK02 | QUALF | `009` |
| 000008 | E1EDK02 | BELNR | `0012345678` |
| 000008 | E1EDK02 | DATUM | `20221028` |
| 000009 | E1EDK02 | QUALF | `001` |
| 000009 | E1EDK02 | BELNR | `XXXXTESTPO` |
| 000009 | E1EDK02 | DATUM | `20221021` |
| 000010 | E1EDK02 | QUALF | `002` |
| 000010 | E1EDK02 | BELNR | `0001130235` |
| 000012 | E1EDK02 | QUALF | `012` |
| 000012 | E1EDK02 | BELNR | `0091210686` |
| 000012 | E1EDK02 | DATUM | `20221031` |
| 000013 | E1EDK02 | QUALF | `017` |
| 000013 | E1EDK02 | BELNR | `XXXX68505946` |
| 000014 | E1EDK02 | QUALF | `087` |
| 000014 | E1EDK02 | BELNR | `0012345678` |
| 000015 | E1EDK03 | IDDAT | `026` |
| 000015 | E1EDK03 | DATUM | `20221028` |
| 000016 | E1EDK03 | IDDAT | `001` |
| 000016 | E1EDK03 | DATUM | `20221031` |
| 000018 | E1EDK03 | IDDAT | `012` |
| 000018 | E1EDK03 | DATUM | `20221028` |
| 000020 | E1EDK03 | IDDAT | `024` |
| 000020 | E1EDK03 | DATUM | `20221028` |
| 000021 | E1EDK03 | IDDAT | `028` |
| 000021 | E1EDK03 | DATUM | `20221231` |
| 000022 | E1EDK03 | IDDAT | `048` |
| 000022 | E1EDK03 | DATUM | `20221028` |
| 000027 | E1EDK18 | QUALF | `001` |
| 000027 | E1EDK18 | TAGE | `48` |
| 000027 | E1EDK18 | PRZNT | `5.000` |
| 000028 | E1EDK18 | QUALF | `002` |
| 000028 | E1EDK18 | TAGE | `64` |
| 000028 | E1EDK18 | PRZNT | `0` |
| 000029 | E1EDK18 | QUALF | `005` |
| 000029 | E1EDK18 | TAGE | `` |

## Partners

| segnum | segnam | field | value |
|---|---|---|---|
| 000002 | E1EDKA1 | PARVW | `RS` |
| 000002 | E1EDKA1 | PARTN | `` |
| 000002 | E1EDKA1 | LIFNR | `0001234567` |
| 000002 | E1EDKA1 | NAME1 | `BLUESEER` |
| 000002 | E1EDKA1 | STRAS | `9999 MAINHWY RD` |
| 000002 | E1EDKA1 | ORT01 | `DILLON` |
| 000002 | E1EDKA1 | PSTLZ | `292536` |
| 000002 | E1EDKA1 | LAND1 | `US` |
| 000002 | E1EDKA1 | TELF1 | `704-365-7300` |
| 000002 | E1EDKA1 | SPRAS | `E` |
| 000002 | E1EDKA1 | ORT02 | `DILLON` |
| 000002 | E1EDKA1 | REGIO | `SC` |
| 000003 | E1EDKA1 | PARVW | `AG` |
| 000003 | E1EDKA1 | PARTN | `0001234567` |
| 000003 | E1EDKA1 | NAME1 | `ACME    #3205` |
| 000004 | E1EDKA1 | PARVW | `RE` |
| 000004 | E1EDKA1 | PARTN | `0001234567` |
| 000004 | E1EDKA1 | LIFNR | `` |
| 000004 | E1EDKA1 | NAME1 | `ACME    #3205` |
| 000004 | E1EDKA1 | STRAS | `2001 CANDID ST` |
| 000004 | E1EDKA1 | ORT01 | `DILLON` |
| 000004 | E1EDKA1 | PSTLZ | `999992781` |
| 000004 | E1EDKA1 | LAND1 | `US` |
| 000004 | E1EDKA1 | TELF1 | `999-999-9999` |
| 000004 | E1EDKA1 | ORT02 | `DILLONDE` |
| 000004 | E1EDKA1 | REGIO | `SC` |
| 000005 | E1EDKA1 | PARVW | `RG` |
| 000005 | E1EDKA1 | PARTN | `0009999999` |
| 000006 | E1EDKA1 | PARVW | `WE` |
| 000006 | E1EDKA1 | PARTN | `0001234567` |
| 000006 | E1EDKA1 | NAME1 | `ACME    #3205` |

## Items

| segnum | segnam | field | value |
|---|---|---|---|
| 000067 | E1EDP01 | POSEX | `000010` |
| 000067 | E1EDP01 | MENGE | `68.000` |
| 000067 | E1EDP01 | MENEE | `EA` |
| 000067 | E1EDP01 | VPREI | `` |
| 000067 | E1EDP01 | NETWR | `` |
| 000067 | E1EDP01 | NTGEW | `2448.000` |
| 000067 | E1EDP01 | GEWEI | `LBR` |
| 000067 | E1EDP01 | BRGEW | `2513.280` |
| 000067 | E1EDP01 | PSTYV | `TAN` |
| 000067 | E1EDP01 | WERKS | `7103` |
| 000068 | E1EDP02 | QUALF | `001` |
| 000068 | E1EDP02 | BELNR | `XXXX68505946` |
| 000068 | E1EDP02 | ZEILE | `000001` |
| 000068 | E1EDP02 | DATUM | `20221021` |
| 000068 | E1EDP02 | BSARK | `DFUE` |
| 000071 | E1EDP02 | QUALF | `016` |
| 000071 | E1EDP02 | BELNR | `0081210686` |
| 000071 | E1EDP02 | ZEILE | `000010` |
| 000071 | E1EDP02 | DATUM | `20221031` |
| 000079 | E1EDP19 | QUALF | `001` |
| 000079 | E1EDP19 | IDTNR | `1311196` |
| 000080 | E1EDP19 | QUALF | `002` |
| 000080 | E1EDP19 | IDTNR | `000000000099999991` |
| 000080 | E1EDP19 | KTEXT | `TRICYCLE` |
| 000081 | E1EDP19 | QUALF | `003` |
| 000081 | E1EDP19 | IDTNR | `00099999999999` |
| 000083 | E1EDP26 | QUALF | `003` |
| 000083 | E1EDP26 | BETRG | `474.37` |
| 000089 | E1EDP04 | MWSKZ | `O1` |
| 000089 | E1EDP04 | MSATZ | `0` |
| 000089 | E1EDP04 | MWSBT | `0` |
| 000089 | E1EDP04 | TXJCD | `5000000000` |
| 000095 | E1EDP01 | POSEX | `000020` |
| 000095 | E1EDP01 | MENGE | `44.000` |
| 000095 | E1EDP01 | MENEE | `EA` |
| 000107 | E1EDP19 | QUALF | `001` |
| 000107 | E1EDP19 | IDTNR | `1311206` |
| 000108 | E1EDP19 | QUALF | `002` |
| 000108 | E1EDP19 | IDTNR | `000000000099999992` |
| 000108 | E1EDP19 | KTEXT | `BICYCLE` |
| 000109 | E1EDP19 | QUALF | `003` |
| 000109 | E1EDP19 | IDTNR | `00088888888888` |
| 000111 | E1EDP26 | QUALF | `003` |
| 000111 | E1EDP26 | BETRG | `306.94` |

## Totals

| segnum | segnam | field | value |
|---|---|---|---|
| 000375 | E1EDS01 | SUMID | `001` |
| 000375 | E1EDS01 | SUMME | `11` |
| 000376 | E1EDS01 | SUMID | `012` |
| 000376 | E1EDS01 | SUMME | `7349.68` |
| 000376 | E1EDS01 | WAERQ | `USD` |
| 000377 | E1EDS01 | SUMID | `005` |
| 000377 | E1EDS01 | SUMME | `0` |
| 000378 | E1EDS01 | SUMID | `011` |
| 000378 | E1EDS01 | SUMME | `7349.68` |
| 000379 | E1EDS01 | SUMID | `010` |
| 000379 | E1EDS01 | SUMME | `7349.68` |
| 000379 | E1EDS01 | WAERQ | `USD` |

## Records (for the record-level check)

| segnum | segnam | field | value |
|---|---|---|---|
| * | * | records | `112` |
| * | ZE1EDK810000 | records | `1` |
| * | ZE1EDP810000 | records | `2` |
