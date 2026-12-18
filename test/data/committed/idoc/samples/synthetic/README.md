# invoic02_de_sd_billing.idoc: SYNTHETIC German SD billing INVOIC02

**This file is synthetic.** No SAP system produced it. It stands in for a German SD billing output until a
real one exists (ADR 0011 decision 14, owner decision Q4 of 2026-12-17); a real file replaces it then. Every
company, person, number, VAT id, IBAN and GTIN in it is made up for the test, and none refers to a real
party. Licence: written for erpl_edi, same licence as the repository.

## How it was made

- Modelled on the real SD billing sample `../blueseer/ACME_IDOC_INVOIC02out.txt` (MIT): the same record
  sequence and sender conventions. SEGNAM holds the segment definition (`E2EDK01005`, `E2EDKA1003`,
  `E2EDP01011`, ...), as a file port writes it. RS carries LIFNR (our number at the customer) and no PARTN.
  Values are left-justified. Each data record is 63 header characters plus the segment's full SDATA
  length, as in blueseer (E1EDK01 357, E1EDKA1 995, E1EDK02 58, E1EDK03 17, E1EDK04 107, E1EDK18 89,
  E1EDK28 225, E1EDP01 625, E1EDP02 186, E1EDP19 282, E1EDP26 21, E1EDP04 107, E1EDS01 27). The control
  record is 524 characters. Records end with LF.
- Changed from blueseer: EUR instead of USD, German VAT (E1EDK04 and E1EDP04 with 19 % and 7 %, no
  jurisdiction code), German parties with addresses, KUNDEUINR and EIGENUINR in E1EDK01, E1EDK28 with an
  IBAN, two lines that add up to the totals. Dropped: the extension segments (ZE1EDK81, ZE1EDP81), CIMTYP,
  conditions (E1EDK05, E1EDP05), texts, E1EDK14/E1EDK17, E1EDP03. No SEGNUM gaps.
- ASCII only (`Industriestrasse`, no umlauts), so a character is a byte and the widths cannot shift.
- Written by `scripts/gen_invoic02_de_sample.py` from values chosen by hand (`--check` compares the committed
  bytes). `sap_idoc_validate` of erpl-idoc 1ccccba against `invoic02.structure.csv` / `invoic02.dict.csv`
  returns no rows. The values are listed field by field, read back from the bytes, in `HAND-READ.md`.

## Content

| What | Value |
|---|---|
| IDoc | INVOIC02 / INVOIC, DOCREL 750, direction 1 (outbound), DOCNUM 0000000000421337, client 100 |
| Envelope | LS/S4DCLNT100 (port SAPS4D) to KU/0000200100 (function RE, port EINVOICE), created 2026-12-15 10:15:00 |
| Invoice | number 0090012345 (E1EDK01 BELNR = E1EDK02 009), BSART INVO, billing date 026 and document date 012 2026-12-15 |
| Seller (RS) | Muster Pumpenwerk GmbH, Industriestrasse 12, 70565 Stuttgart, DE, region 08; LIFNR 0000470815; VAT id DE123456789 (EIGENUINR) |
| Sold-to (AG) | Beispiel Holding AG, Ringstrasse 1, 10115 Berlin, DE; PARTN 0000200000 |
| Bill-to (RE): the buyer, because RE comes before AG | Beispiel Stadtwerke AG, Am Hafen 5, 20457 Hamburg, DE, region 02; PARTN 0000200100; VAT id DE987654321 (KUNDEUINR) |
| Ship-to (WE) | Beispiel Stadtwerke AG Werk Nord, Kaistrasse 9, 24103 Kiel, DE; PARTN 0000200101 |
| References | customer PO (001) PO-4711-2026 of 2026-12-01; sales order (002) 0000123456; delivery (012) 0080012345 of 2026-12-10 |
| Dates | delivery (001) 2026-12-10; baseline (024) 2026-12-15; due (028) 2027-01-14 |
| Terms | E1EDK18 001: 14 days 2.000 %; E1EDK18 002: 30 days net (PRZNT 0) |
| Bank | E1EDK28: IBAN DE02120300000000202051, BIC COBADEFFXXX, account holder Muster Pumpenwerk GmbH |

## Arithmetic (by hand)

| Line | Item | Quantity | Unit price | Net (NETWR, E1EDP26 003) | Tax code, rate | Tax (E1EDP04 MWSBT) |
|---|---|---|---|---|---|---|
| 000010 | KP-40-STD Kreiselpumpe KP-40, GTIN 04012345000016 | 4 PCE | 1250.00 per 1 | 4 × 1250.00 = **5000.00** | A1, 19 % | 5000.00 × 0.19 = **950.00** |
| 000020 | HB-PUMP-DE Wartungshandbuch Pumpen (a book: reduced rate), GTIN 04012345000023 | 3 PCE | 49.90 per 1 | 3 × 49.90 = **149.70** | A2, 7 % | 149.70 × 0.07 = 10.479, rounded **10.48** |

VAT breakdown (E1EDK04), one row per rate:

| MWSKZ | MSATZ | Taxable | MWSBT |
|---|---|---|---|
| A1 | 19.000 | 5000.00 | 950.00 |
| A2 | 7.000 | 149.70 | 10.48 |

Totals (E1EDS01):

| SUMID | Meaning | Value | Check |
|---|---|---|---|
| 001 | number of items | 2 | two E1EDP01 |
| 010 | net (tax exclusive) | 5149.70 | 5000.00 + 149.70 |
| 005 | tax | 960.48 | 950.00 + 10.48 |
| 011 | gross (tax inclusive, payable) | 6110.18 | 5149.70 + 960.48 |

Payment terms: baseline 2026-12-15 + 30 net days = 2027-01-14, which is the E1EDK03 028 date
(December 15 + 16 days = December 31, + 14 days = January 14). Cash discount: 2 % within 14 days, so up to
2026-12-29, as `#SKONTO#TAGE=14#PROZENT=2.00#`.

Check digits: the GTINs are GTIN-13 `4012345000016` and `4012345000023` with a leading zero to 14 digits
(weights 1, 3, 1, ... over 401234500001: 34, check digit 6; over 401234500002: 37, check digit 3). The IBAN
passes the ISO 13616 mod-97 check (remainder 1).
