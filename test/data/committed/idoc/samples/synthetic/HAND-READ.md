# invoic02_de_sd_billing.idoc (SYNTHETIC), read by hand

Read back from the raw bytes of the committed file (a column ruler over each line), the same way as
`../blueseer/HAND-READ.md`: control record EDI_DC40 (524 characters); data record SEGNAM 30, MANDT 3, DOCNUM 16,
SEGNUM 6, PSGNUM 6, HLEVEL 2, SDATA from character 63 by the offsets of `invoic02.dict.csv`. Values are
right-trimmed. The arithmetic behind the amounts is in `README.md`.

`scripts/test_golden_idoc.py` checks that `codegen/golden_idoc.py` gives every value below. Columns: SEGNUM
as written, segment type, field, value.

## Control record

| segnum | segnam | field | value |
|---|---|---|---|
| C | EDI_DC40 | TABNAM | `EDI_DC40` |
| C | EDI_DC40 | MANDT | `100` |
| C | EDI_DC40 | DOCNUM | `0000000000421337` |
| C | EDI_DC40 | DOCREL | `750` |
| C | EDI_DC40 | STATUS | `30` |
| C | EDI_DC40 | DIRECT | `1` |
| C | EDI_DC40 | IDOCTYP | `INVOIC02` |
| C | EDI_DC40 | CIMTYP | `` |
| C | EDI_DC40 | MESTYP | `INVOIC` |
| C | EDI_DC40 | SNDPOR | `SAPS4D` |
| C | EDI_DC40 | SNDPRT | `LS` |
| C | EDI_DC40 | SNDPRN | `S4DCLNT100` |
| C | EDI_DC40 | RCVPOR | `EINVOICE` |
| C | EDI_DC40 | RCVPRT | `KU` |
| C | EDI_DC40 | RCVPFC | `RE` |
| C | EDI_DC40 | RCVPRN | `0000200100` |
| C | EDI_DC40 | CREDAT | `20261215` |
| C | EDI_DC40 | CRETIM | `101500` |
| C | EDI_DC40 | SERIAL | `20261215101500` |

## Header

| segnum | segnam | field | value |
|---|---|---|---|
| 000001 | E1EDK01 | CURCY | `EUR` |
| 000001 | E1EDK01 | HWAER | `EUR` |
| 000001 | E1EDK01 | WKURS | `1.00000` |
| 000001 | E1EDK01 | ZTERM | `ZB14` |
| 000001 | E1EDK01 | KUNDEUINR | `DE987654321` |
| 000001 | E1EDK01 | EIGENUINR | `DE123456789` |
| 000001 | E1EDK01 | BSART | `INVO` |
| 000001 | E1EDK01 | BELNR | `0090012345` |
| 000006 | E1EDK02 | QUALF | `009` |
| 000006 | E1EDK02 | BELNR | `0090012345` |
| 000006 | E1EDK02 | DATUM | `20261215` |
| 000007 | E1EDK02 | QUALF | `001` |
| 000007 | E1EDK02 | BELNR | `PO-4711-2026` |
| 000007 | E1EDK02 | DATUM | `20261201` |
| 000008 | E1EDK02 | QUALF | `002` |
| 000008 | E1EDK02 | BELNR | `0000123456` |
| 000009 | E1EDK02 | QUALF | `012` |
| 000009 | E1EDK02 | BELNR | `0080012345` |
| 000009 | E1EDK02 | DATUM | `20261210` |
| 000010 | E1EDK03 | IDDAT | `026` |
| 000010 | E1EDK03 | DATUM | `20261215` |
| 000011 | E1EDK03 | IDDAT | `012` |
| 000011 | E1EDK03 | DATUM | `20261215` |
| 000012 | E1EDK03 | IDDAT | `001` |
| 000012 | E1EDK03 | DATUM | `20261210` |
| 000013 | E1EDK03 | IDDAT | `024` |
| 000013 | E1EDK03 | DATUM | `20261215` |
| 000014 | E1EDK03 | IDDAT | `028` |
| 000014 | E1EDK03 | DATUM | `20270114` |
| 000015 | E1EDK04 | MWSKZ | `A1` |
| 000015 | E1EDK04 | MSATZ | `19.000` |
| 000015 | E1EDK04 | MWSBT | `950.00` |
| 000015 | E1EDK04 | TXJCD | `` |
| 000015 | E1EDK04 | KTEXT | `Ausgangssteuer 19 %` |
| 000016 | E1EDK04 | MWSKZ | `A2` |
| 000016 | E1EDK04 | MSATZ | `7.000` |
| 000016 | E1EDK04 | MWSBT | `10.48` |
| 000017 | E1EDK18 | QUALF | `001` |
| 000017 | E1EDK18 | TAGE | `14` |
| 000017 | E1EDK18 | PRZNT | `2.000` |
| 000017 | E1EDK18 | ZTERM_TXT | `bis 29.12.2026 2 % Skonto` |
| 000018 | E1EDK18 | QUALF | `002` |
| 000018 | E1EDK18 | TAGE | `30` |
| 000018 | E1EDK18 | PRZNT | `0` |
| 000019 | E1EDK28 | BCOUN | `DE` |
| 000019 | E1EDK28 | BRNUM | `COBADEFFXXX` |
| 000019 | E1EDK28 | BNAME | `Commerzbank` |
| 000019 | E1EDK28 | BALOC | `Stuttgart` |
| 000019 | E1EDK28 | ACNUM | `DE02120300000000202051` |
| 000019 | E1EDK28 | ACNAM | `Muster Pumpenwerk GmbH` |

## Partners

| segnum | segnam | field | value |
|---|---|---|---|
| 000002 | E1EDKA1 | PARVW | `RS` |
| 000002 | E1EDKA1 | PARTN | `` |
| 000002 | E1EDKA1 | LIFNR | `0000470815` |
| 000002 | E1EDKA1 | NAME1 | `Muster Pumpenwerk GmbH` |
| 000002 | E1EDKA1 | STRAS | `Industriestrasse 12` |
| 000002 | E1EDKA1 | ORT01 | `Stuttgart` |
| 000002 | E1EDKA1 | PSTLZ | `70565` |
| 000002 | E1EDKA1 | LAND1 | `DE` |
| 000002 | E1EDKA1 | TELF1 | `0711 123456-0` |
| 000002 | E1EDKA1 | SPRAS | `D` |
| 000002 | E1EDKA1 | REGIO | `08` |
| 000002 | E1EDKA1 | SPRAS_ISO | `DE` |
| 000003 | E1EDKA1 | PARVW | `AG` |
| 000003 | E1EDKA1 | PARTN | `0000200000` |
| 000003 | E1EDKA1 | NAME1 | `Beispiel Holding AG` |
| 000003 | E1EDKA1 | STRAS | `Ringstrasse 1` |
| 000003 | E1EDKA1 | ORT01 | `Berlin` |
| 000003 | E1EDKA1 | PSTLZ | `10115` |
| 000003 | E1EDKA1 | LAND1 | `DE` |
| 000003 | E1EDKA1 | REGIO | `11` |
| 000004 | E1EDKA1 | PARVW | `RE` |
| 000004 | E1EDKA1 | PARTN | `0000200100` |
| 000004 | E1EDKA1 | LIFNR | `` |
| 000004 | E1EDKA1 | NAME1 | `Beispiel Stadtwerke AG` |
| 000004 | E1EDKA1 | STRAS | `Am Hafen 5` |
| 000004 | E1EDKA1 | ORT01 | `Hamburg` |
| 000004 | E1EDKA1 | PSTLZ | `20457` |
| 000004 | E1EDKA1 | LAND1 | `DE` |
| 000004 | E1EDKA1 | TELF1 | `040 987654-0` |
| 000004 | E1EDKA1 | REGIO | `02` |
| 000005 | E1EDKA1 | PARVW | `WE` |
| 000005 | E1EDKA1 | PARTN | `0000200101` |
| 000005 | E1EDKA1 | NAME1 | `Beispiel Stadtwerke AG Werk Nord` |
| 000005 | E1EDKA1 | STRAS | `Kaistrasse 9` |
| 000005 | E1EDKA1 | ORT01 | `Kiel` |
| 000005 | E1EDKA1 | PSTLZ | `24103` |
| 000005 | E1EDKA1 | LAND1 | `DE` |
| 000005 | E1EDKA1 | REGIO | `01` |

## Items

| segnum | segnam | field | value |
|---|---|---|---|
| 000020 | E1EDP01 | POSEX | `000010` |
| 000020 | E1EDP01 | MENGE | `4.000` |
| 000020 | E1EDP01 | MENEE | `PCE` |
| 000020 | E1EDP01 | PMENE | `PCE` |
| 000020 | E1EDP01 | VPREI | `1250.00` |
| 000020 | E1EDP01 | PEINH | `1` |
| 000020 | E1EDP01 | NETWR | `5000.00` |
| 000020 | E1EDP01 | MATNR | `KP-40-STD` |
| 000021 | E1EDP02 | QUALF | `001` |
| 000021 | E1EDP02 | BELNR | `PO-4711-2026` |
| 000021 | E1EDP02 | ZEILE | `000010` |
| 000021 | E1EDP02 | DATUM | `20261201` |
| 000022 | E1EDP02 | QUALF | `016` |
| 000022 | E1EDP02 | BELNR | `0080012345` |
| 000022 | E1EDP02 | ZEILE | `000010` |
| 000022 | E1EDP02 | DATUM | `20261210` |
| 000023 | E1EDP19 | QUALF | `002` |
| 000023 | E1EDP19 | IDTNR | `KP-40-STD` |
| 000023 | E1EDP19 | KTEXT | `Kreiselpumpe KP-40` |
| 000024 | E1EDP19 | QUALF | `003` |
| 000024 | E1EDP19 | IDTNR | `04012345000016` |
| 000025 | E1EDP26 | QUALF | `003` |
| 000025 | E1EDP26 | BETRG | `5000.00` |
| 000026 | E1EDP04 | MWSKZ | `A1` |
| 000026 | E1EDP04 | MSATZ | `19.000` |
| 000026 | E1EDP04 | MWSBT | `950.00` |
| 000027 | E1EDP01 | POSEX | `000020` |
| 000027 | E1EDP01 | MENGE | `3.000` |
| 000027 | E1EDP01 | MENEE | `PCE` |
| 000027 | E1EDP01 | VPREI | `49.90` |
| 000027 | E1EDP01 | PEINH | `1` |
| 000027 | E1EDP01 | NETWR | `149.70` |
| 000028 | E1EDP02 | QUALF | `001` |
| 000028 | E1EDP02 | BELNR | `PO-4711-2026` |
| 000028 | E1EDP02 | ZEILE | `000020` |
| 000028 | E1EDP02 | DATUM | `20261201` |
| 000029 | E1EDP02 | QUALF | `016` |
| 000029 | E1EDP02 | BELNR | `0080012345` |
| 000029 | E1EDP02 | ZEILE | `000020` |
| 000029 | E1EDP02 | DATUM | `20261210` |
| 000030 | E1EDP19 | QUALF | `002` |
| 000030 | E1EDP19 | IDTNR | `HB-PUMP-DE` |
| 000030 | E1EDP19 | KTEXT | `Wartungshandbuch Pumpen` |
| 000031 | E1EDP19 | QUALF | `003` |
| 000031 | E1EDP19 | IDTNR | `04012345000023` |
| 000032 | E1EDP26 | QUALF | `003` |
| 000032 | E1EDP26 | BETRG | `149.70` |
| 000033 | E1EDP04 | MWSKZ | `A2` |
| 000033 | E1EDP04 | MSATZ | `7.000` |
| 000033 | E1EDP04 | MWSBT | `10.48` |

## Totals

| segnum | segnam | field | value |
|---|---|---|---|
| 000034 | E1EDS01 | SUMID | `001` |
| 000034 | E1EDS01 | SUMME | `2` |
| 000035 | E1EDS01 | SUMID | `010` |
| 000035 | E1EDS01 | SUMME | `5149.70` |
| 000035 | E1EDS01 | WAERQ | `EUR` |
| 000036 | E1EDS01 | SUMID | `005` |
| 000036 | E1EDS01 | SUMME | `960.48` |
| 000037 | E1EDS01 | SUMID | `011` |
| 000037 | E1EDS01 | SUMME | `6110.18` |

## Records (for the record-level check)

| segnum | segnam | field | value |
|---|---|---|---|
| * | * | records | `38` |
| * | E1EDP01 | records | `2` |
| * | E1EDKA1 | records | `4` |
