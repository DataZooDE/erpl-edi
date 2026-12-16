# Hand-written KSeF FA(3) samples

Written by hand for ADR 0009 ("Tests and oracles"), never produced by erpl_edi's writer. The 13 committed client
templates (`test/data/committed/ksef/fa3`) have no correction, advance, settlement or foreign-currency invoice; these
fill that gap. Each one validates against the FA(3) XSD with libxml2 before it is committed:

    XML_CATALOG_FILES=test/data/committed/ksef/schemy/FA/catalog.xmlcat \
      xmllint --noout --nonet --schema 'test/data/committed/ksef/schemy/FA/schemat_FA(3)_v1-0E.xsd' test/data/ksef/*.xml

| File | What it shows |
|---|---|
| `kor_reduction.xml` | KOR, returned goods; before (`StanPrzed`) and after lines share `NrWierszaFa` (MF brochure example 23); `P_15` < 0 |
| `kor_increase.xml` | KOR, price increase; before and after numbered separately; `P_15` > 0; `NrKSeFN` |
| `zal.xml` | ZAL advance invoice: no lines, the rate only in `Zamowienie/P_12Z`, paid |
| `roz.xml` | ROZ after `zal.xml`: lines at full value, bucket at the remaining value, `FakturaZaliczkowa` |
| `eur.xml` | EUR invoice with `P_14_1W` and `KursWaluty` on every line |
| `rc_eu.xml` | services to a German VAT payer: `np II`, `P_13_9`, `P_18` 1 |
| `rc_pl.xml` | domestic reverse charge: `oo`, `P_13_10`, `P_18` 1 |
| `oss.xml` | distance sale under OSS: `P_13_5`, `P_12_XII` 19 |
| `margin.xml` | second-hand goods under the margin scheme: `P_13_11`, `P_PMarzy_3_1`, gross line values |
| `mixed.xml` | four buckets (23, 8, 5, zw), annex-15 goods (split payment), four Podmiot3 roles, a tax representative, a prepayment in `Rozliczenie`, notes and references |

Amounts are invented. The NIPs (1111111111 ... 5555555555) pass the NIP checksum, as in the committed templates.

`fa2/kor_increase_fa2.xml` is `kor_increase.xml` with the FA(2) namespace (`http://crd.gov.pl/wzor/2023/06/29/12648/`): a
detection probe for "FA(2) is detected and not mapped", not a valid FA(2) file.
