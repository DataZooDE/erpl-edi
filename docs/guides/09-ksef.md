# 09 KSeF: Polish e-invoices (FA(3))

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
| FA(3) files for upload from your billing data | `COPY (...) TO 'out' (FORMAT ksef, drop [...])`, `to_ksef(b)` ([5](#5-writing-fa3)) |
| what stands in the way of writing an invoice | `check_invoice(b, 'ksef', drop := [...])` |
| sign the KSeF login request, check a signature | `xades_sign(ksef_auth_request(…), secret := …)`, `xades_verify(xml)` ([6](#6-the-ksef-login-xades)) |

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
| `KOR` | `381` when the correction reduces (`P_15` < 0), else `384` (a zero sum too) | a `381` is negated, so it books like any credit note; a `384` is the difference as written |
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
(`map.not_yet`). [03 Errors](03-errors.md#ksef) lists the KSeF warnings and what the writer reports.

## 5. Writing FA(3)

`COPY (FORMAT ksef)` writes one FA(3) file per invoice, from the same columns any invoice has; `to_ksef(b)` returns
the XML of one row. Every file is checked against the FA(3) schema and read back before it is written: if the file
would not read back as the invoice given, nothing is written (`write.internal`). Uploading to KSeF (and the KSeF
number it assigns) is your system's part; erpl_edi writes the files. The example
[`examples/10_billing_to_ksef.sql`](../../examples/10_billing_to_ksef.sql) runs end to end.

```sql
CREATE TABLE billing_pl AS SELECT
  'FV/2026/12/001' AS number, DATE '2026-12-15' AS issue_date, DATE '2027-01-14' AS due_date, 'PLN' AS currency,
  'K-1001' AS buyer_reference,
  {'name': 'Tekstylia Domowe Sp. z o.o.', 'vat_id': 'PL1111111111',
   'address': {'lines': ['ul. Marszałkowska 10/12'], 'postcode': '00-590', 'city': 'Warszawa', 'country': 'PL'}} AS seller,
  {'name': 'Hotel Pod Lipami', 'vat_id': 'PL2222222222',
   'address': {'lines': ['ul. Lipowa 7'], 'postcode': '31-001', 'city': 'Kraków', 'country': 'PL'}} AS buyer,
  {'means_code': '58', 'accounts': [{'iban': 'PL61109010140000071219812874'}], 'terms': '30 dni od daty wystawienia'} AS payment,
  [{'id': '1', 'quantity': 10, 'unit': 'szt.', 'price': {'net': 120.00}, 'vat': {'category': 'S', 'rate': 23},
    'item': {'name': 'Zasłony'}}] AS lines;

-- what is in the way: here the buyer reference, which FA(3) has no place for
SELECT p.severity, p.rule, p.location, p.message FROM billing_pl b, unnest(check_invoice(b, 'ksef')) u(p)
WHERE p.severity = 'error';

COPY (SELECT * FROM billing_pl) TO 'ksef-out' (FORMAT ksef, drop ['buyer_reference'],
      cash_accounting false, self_billing false, OVERWRITE);
SELECT number, totals.payable, ksef.generated_at FROM read_invoice('ksef-out/*.xml');
```

How the columns become FA(3):

| Column | FA(3) |
|---|---|
| `seller.vat_id` | `Podmiot1` `NIP`: `PL` + the NIP, or the NIP in `seller.tax_number`; the check digit must be right (`write.value`) |
| `buyer.vat_id` | `NIP` for `PL`, `KodUE` + `NrVatUE` for another EU country, `NrID` elsewhere; no id is `BrakID` |
| `lines` | `FaWiersz`; the unit is `P_8A` as text (`szt.`, `kpl.`; no code list), a line note a `DodatkowyOpis` with its `NrWiersza` |
| `vat.category`/`rate` | the bucket: `S` 23 or 22 → `P_13_1`, 8 or 7 → `P_13_2`, 5 → `P_13_3`, 4 or 3 → `P_13_4` (`S` with `lines[].ksef.oss` → `P_13_5`); `Z` `0 KR`, `K` goods `0 WDT`, services `np II`; `G` `0 EX`, `E` `zw`, `O` `np I`; `AE` `oo` for a buyer in Poland, `np II` in another EU state, `np I` outside the EU. Any other rate is `write.code`, with this table |
| document `allowances_charges` | FA(3) has none: each becomes a line of its own (negative for an allowance), with a `DodatkowyOpis` marker `erpl-edi:v1:BG-20`/`BG-21` that reads back as the allowance or charge (`write.converted`, info) |
| line allowances | `P_10` (the discount of the line); a line charge has no place |
| `payment.means_code` | `FormaPlatnosci` 10 → 1, 48/54/55 → 2, 20 → 4, 30/31/42/58 → 6, 68 → 7; others `PlatnoscInna` with `means_text` |
| `payment.terms` | `TerminPlatnosci/TerminOpis` when it reads `<number> <unit> <event>` (`30 dni od daty wystawienia`); any other text (at most 256 characters) a `DodatkowyOpis` with `Klucz` `erpl-edi:v1:BT-20`, which reads back as `payment.terms` |
| `ksef.payment` | `paid` with `paid_date` is `Zaplacono`; `partial` the `ZaplataCzesciowa` list with `ZnacznikZaplatyCzesciowej` 1 (a part paid), or 2 when `paid` is true and two or more parts paid it all |
| `totals.prepaid` | `Rozliczenie/Odliczenia` with the reason `Zapłacono wcześniej (BT-113)`; `DoZaplaty` is what is left |
| `type_code` 381 | `KOR` with the amounts negated (a credit reduces): give a 381 positive amounts, else `write.value` names 384; `preceding_invoices` and `ksef.correction.reason` are needed. A 384 is the difference as given, any sign: read back, one below zero is a 381, a zero sum a 384. A correction with annex-15 lines needs `ksef.annotations.split_payment` or the option (`write.missing`): it follows the corrected invoice |
| dates, NIP, e-mail | what the FA(3) schema would refuse is `write.value` on the column: `P_1`, `P_6` and the correction dates from 2006-01-01, payment dates from 2016-07-01, to 2050-01-01; a NIP not starting with 0 nor with 00 after the first digit; an e-mail `text@text`; `ksef.generated_at` UTC without an offset |
| another currency | `KursWaluty` per line and the VAT in PLN (`P_14_xW`) from `ksef.exchange_rate`, or the buckets in `ksef.vat_pln` |

### What FA(3) cannot carry: `drop`

A filled field FA(3) has no place for (the buyer reference, a Leitweg-ID, an electronic address, an order number
…) is an error `write.not_carried`, and nothing of that invoice is written. Decide per field: leave it NULL, or name
it in `drop`; then it is an info `write.dropped`. The message names the entry to use:

```sql
SELECT to_ksef(b, drop := ['buyer_reference'], prepared_at := TIMESTAMPTZ '2026-12-16 09:00:00+00') LIKE '%<P_15>1476.00</P_15>%'
FROM billing_pl b;
```

`drop` takes only paths FA(3) may leave out; any other path is a binder error that lists them. A path FA(3) carries
only in some cases (`preceding_invoices` outside a KOR, `other_parties` in a role FA(3) has no place for,
`lines[].item.classifications` other than PKWiU, CN and PKOB) is accepted, but when the invoice at hand writes it, it is
an error `write.usage` at that place: drop cannot take back what the file says; remove it from the row instead. The
`payee` is never written as such (a factor goes as `other_parties` with role 1). `erpl_edi_model()` lists for every
field what FA(3) does with it (`ksef`: `written`, `conditional`, `derived`, `routing` or `not_carried`) and the
`drop` entry that covers it (`ksef_drop`). `allow_lossy := true` writes the file and turns every `write.not_carried`
into a warning, without naming each field: prefer `drop`.

### Annotations: the issuer's statements

`Adnotacje` are statements of the issuer: cash accounting (`P_16`), self-billing (`P_17`), reverse charge (`P_18`),
split payment (`P_18A`), exemption, new means of transport, the simplified triangular procedure (`P_23`), margin
schemes, and since FA(3) `JST` and `GV`. erpl_edi sets what the data decides (a reverse-charge bucket is `P_18 1`,
a `389` is self-billing, annex-15 goods over 15 000 PLN gross are split payment, an exemption reason from the
`E` lines' `exemption_reason`). The rest comes from the `ksef.annotations` column or the COPY options
`cash_accounting`, `self_billing`, `split_payment`, `triangular`; what nothing decides is written as "no" and
listed as an info `write.defaulted`. These are tax statements: check them with your tax adviser; erpl_edi gives no
tax advice.

### COPY options

| Option | Means |
|---|---|
| `drop` | a list of paths FA(3) leaves out, left out on purpose (`write.dropped`) |
| `cash_accounting`, `self_billing`, `split_payment`, `triangular` | the issuer's annotations for every invoice of the COPY; the `ksef.annotations` column of a row wins |
| `prepared_at` | `DataWytworzeniaFa`: a `TIMESTAMPTZ` as it is, a `TIMESTAMP` as local time of the session's `TimeZone`; written in UTC. Default: the start of the transaction that runs the statement (also for a prepared one) |
| `system_info` | `SystemInfo`; default `erpl_edi <version>` |
| `allow_lossy`, `file_column` | as for every format ([05](05-writing-invoices.md)); the files are `<number>.xml` |

`to_ksef` and `check_invoice(b, 'ksef', ...)` take the same options as named arguments.

## 6. The KSeF login: XAdES

To open a KSeF session, your system asks the KSeF API for a challenge, signs an `AuthTokenRequest` with a qualified
seal or signature (XAdES), and sends it back. erpl_edi builds and signs the request and checks signatures; the calls to
the API stay in your system: erpl_edi makes no network access.
[`examples/12_ksef_login.sql`](../../examples/12_ksef_login.sql) signs a request, verifies it, and shows what a changed
request gives.

```sql
-- the key, in a TEMPORARY secret (a persistent secret stores the password in plain text)
CREATE TEMPORARY SECRET ksef_seal (TYPE ksef, pkcs12_path 'test/data/xades/keys/rsa.p12', password 'test');

SELECT xades_sign(ksef_auth_request('20250604-CR-461EA5B000-537A6BA15D-D7', 'nip', '1111111111')) AS signed;
```

- `ksef_auth_request(challenge, context_type, context_value, subject_type := 'certificateSubject')`: the challenge is
  the 36 characters the API returned; `context_type` is `nip` (checked with the check digit), `internal_id` or
  `nip_vat_ue`; `subject_type` `certificateSubject` or `certificateFingerprint`.
- `CREATE SECRET (TYPE ksef, …)`: `pkcs12_path` (a local file) or `pkcs12_base64`, with `password`; or
  `private_key` and `certificate` as PEM (`password` for an encrypted key). The key must match the certificate, RSA
  with at least 2048 bits or ECDSA P-256/384/521; a key that cannot sign is refused at `CREATE`. `pkcs12_path` is
  read once, at `CREATE`: the secret keeps the file's bytes (as `pkcs12_base64`, redacted), so replacing or deleting
  the file later changes nothing; create the secret again to take a new certificate.
- `xades_sign(xml, secret := 'name', signing_time := …, rsa_padding := 'pss')`: with one `ksef` secret, `secret :=`
  is not needed. The secret is looked up each time the query runs, so a prepared statement stops signing once its
  secret is dropped. `SigningTime` is the start of the transaction that runs the query, in UTC, unless given. A
  secret signs KSeF login requests only (its `sign_roots`); anything else is `xades.root_not_allowed`. KSeF's
  documentation gives a challenge a lifetime of 10 minutes and says nothing about `SigningTime`: sign right after
  asking for the challenge.

Check a signature, yours or one you received:

```sql
SELECT v.intact, v.reason, v.shape, v.signer.nip, v.signing_time
FROM (SELECT xades_verify(content) AS v FROM read_text('test/data/xades/positive/dotnet-rsa.xml'));
```

`xades_verify(xml)` (VARCHAR, or BLOB from `read_blob`) returns `intact`, `reason` (`ok` or why not: the codes are in
[03 Errors](03-errors.md#xades)), `detail`, `shape` (`csharp`, `dss` or `erpl`), `algorithm`, `digest`,
`signing_time` (as signed), `signer` (`subject`, `issuer`, `serial`, `sha256`, `not_before`, `not_after`, `nip`,
`pesel`, `organization_identifier`) and `signed_xml`, the canonical text the signature covers: read values from it,
not from the file. On any failure the signer and the rest are NULL. `certificate := pem` also requires that exact
signer. **Intact is not trusted:** no certificate chain or revocation is checked; KSeF does that.

The key stays in the secret: `duckdb_secrets()` shows `private_key`, `password` and `pkcs12_base64` as `redacted`,
and no error, plan (`EXPLAIN`), log entry or telemetry of erpl_edi carries key material. Two things are yours to
mind:

- **Anyone who can run queries on the connection can sign** with a secret they can name. Sign on a connection or in a
  process of its own, and keep `sign_roots` at its default.
- **DuckDB's query log keeps each statement's text.** A password written as a literal in `CREATE SECRET` is in it
  while logging is on (`CALL enable_logging()`); turn logging off for that statement, or read the password from a
  file into a variable (`SET VARIABLE pw = (SELECT trim(content) FROM read_text('…'))`, then `password
  getvariable('pw')`).
