# 08 KSeF: Polish e-invoices (FA(3))

Since 2026 an invoice between Polish taxpayers is an XML file in the national system KSeF, in the structure FA(3).
`read_invoice` reads FA(3) files into the same columns as an XRechnung or a ZUGFeRD invoice, so one query books
both inboxes. What FA(3) has and EN 16931 has not (annotations, the VAT in PLN, the amounts still to pay on a final
invoice, the roles of further parties) is in one extra column, `ksef`, which is NULL for every other format.

| You want | Use |
|---|---|
| the invoices of a KSeF download folder | `read_invoice('ksef/*.xml')` |
| the FA(3) data without an EN 16931 term | the `ksef` column, e.g. `ksef.annotations.split_payment` |
| the structural check against the FA(3) schema | `validate_document('ksef/*.xml')` (schema `ksef-fa3`) |
| FA(2), the structure before February 2026 | detected (`version = 'FA(2)'`), not mapped: the tree is in `raw` |

## 1. Read a KSeF folder

```sql
SELECT number, type_code, issue_date, seller.vat_id AS seller_nip, buyer.name AS buyer, currency, totals.payable,
       ksef.kind, ksef.annotations.split_payment
FROM read_invoice('test/data/ksef/*.xml')
ORDER BY number;
```

`format` is `ksef`, `syntax` `ksef` and `version` `FA(3)`. The usual columns come from the FA elements:

| Column | FA(3) |
|---|---|
| `number`, `issue_date`, `delivery.date` | `P_2`, `P_1`, `P_6` (one delivery date for the whole invoice); `OkresFa` is `period_start`/`period_end` |
| `seller.vat_id`, `seller.tax_number` | `Podmiot1/DaneIdentyfikacyjne/NIP` as `PL` + NIP, and the NIP alone |
| `buyer.vat_id` | `PL` + NIP, or `KodUE` + `NrVatUE` for an EU buyer; a foreign `NrID` is `buyer.tax_number`, `IDWew` an entry of `ids` |
| `address` | `AdresL1`/`AdresL2`. A Polish second line `00-807 Warszawa` is split into postcode and city; other lines stay in `address.lines` |
| `other_parties` | `Podmiot3`: role 5 (issuer) is `II`, role 6 (payer) `PR`, the others `KSEF-<Rola>`, with `ksef.role_code` |
| `vat_breakdown` | one row per filled bucket `P_13_x`/`P_14_x`: 23 % and 8 % are `S`, `0 KR` `Z`, `0 WDT` `K`, `0 EX` `G`, `zw` `E`, `np I` `O`, `np II` and `oo` `AE` |
| `lines` | `FaWiersz`; `P_8B` quantity, `P_9A` price, `P_11` net amount, `P_12` rate, `GTIN`, `PKWiU`/`CN`/`PKOB` as classifications |
| `totals.tax_inclusive` | `P_15`; `totals.payable` is `Rozliczenie/DoZaplaty` when present |
| `payment` | `FormaPlatnosci` 1 cash `10`, 2 card `48`, 4 cheque `20`, 6 transfer `30`, 7 mobile `68`; 3 voucher and 5 credit as text |

A KSeF file does not hold its own KSeF number: KSeF assigns it on receipt and names downloads after it. Keep the
filename, or extract the number from it:

```sql
SELECT regexp_extract(filename, '(\d{10}-\d{8}-[0-9A-F]{6}-?[0-9A-F]{6}-[0-9A-F]{2})') AS ksef_number, number
FROM read_invoice('test/data/ksef/*.xml');
```

## 2. Corrections, advance and final invoices

FA(3) has one structure for all kinds; `ksef.kind` is `RodzajFaktury`.

| `ksef.kind` | `type_code` | Amounts |
|---|---|---|
| `VAT` | `380` (`389` with self-billing, `P_17`) | as written |
| `KOR` | `381` when the correction reduces (`P_15` ≤ 0), else `384` | a `381` is negated, so it books like any credit note; a `384` is the difference as written |
| `ZAL` | `386` | the advance received; `vat_breakdown` from `P_13_x`/`P_14_x` |
| `ROZ` | `380` | `lines` and `vat_breakdown` at full value, `totals.prepaid` the advances; the buckets (what is still to pay) are in `ksef.remaining` |

A correction says what it corrects in `preceding_invoices` (number, date and `ksef_number`) and why in
`ksef.correction`. Lines before the correction (`StanPrzed`) are kept with `ksef.before_correction = true` and
their quantity and amount negated, so that the lines of a correction add up to its buckets:

```sql
SELECT number, type_code, l.id, l.quantity, l.net_amount, l.ksef.before_correction
FROM read_invoice('test/data/ksef/kor_*.xml'), unnest(lines) t(l)
ORDER BY number, l.id, l.ksef.before_correction DESC NULLS LAST;
```

## 3. Annotations and the ksef column

`Adnotacje` are booleans, so a filter reads like the law:

```sql
SELECT number, totals.payable
FROM read_invoice('test/data/ksef/*.xml')
WHERE ksef.annotations.split_payment          -- mechanizm podzielonej płatności: pay to the VAT account
   OR ksef.annotations.reverse_charge;        -- odwrotne obciążenie
```

An invoice in another currency carries its VAT in PLN as well: `totals.tax_in_tax_currency` is the sum,
`ksef.vat_pln` the buckets, `ksef.exchange_rate` the rate. `erpl_edi_model()` describes every field of `ksef`.

## 4. What is not read

Attachments (`Zalacznik`), the order of an advance invoice (`Zamowienie`), registers, transport data and a few
identifiers have no column. Each such element is an info `map.not_carried` once per element; the tree is in
`raw` (`read_invoice(..., include_raw := true)` or `read_document`). FA(2) files are detected but not mapped
(`map.not_yet`). [03 Errors](03-errors.md#ksef) lists the KSeF warnings.
