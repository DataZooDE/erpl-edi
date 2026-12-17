---
name: erpl-edi-ksef
description: >
  Polish KSeF e-invoices (structure FA(3)) with the erpl_edi DuckDB extension: read a KSeF download folder into the
  same invoice columns as XRechnung or ZUGFeRD (plus a ksef column for annotations, VAT in PLN, corrections, advance
  and final invoices), and write FA(3) files for upload from billing tables with COPY ... (FORMAT ksef) or to_ksef,
  after check_invoice(b, 'ksef'), and sign the KSeF login request (XAdES) with a key in a CREATE SECRET (TYPE ksef)
  or check a XAdES signature (ksef_auth_request, xades_sign, xades_verify). Use when the user mentions KSeF, FA(3),
  faktura ustrukturyzowana, a Polish NIP invoice, KOR/ZAL/ROZ invoices, Adnotacje, split payment (MPP), the KSeF
  login, AuthTokenRequest, a qualified seal or XAdES, or wants to issue invoices to Polish customers from SQL.
---

# KSeF FA(3) with erpl_edi

## Setup

```text
-- get.erpl.io builds are not DuckDB-signed: start `duckdb -unsigned` (Python: config={'allow_unsigned_extensions': 'true'})
INSTALL erpl_edi FROM 'https://get.erpl.io';
LOAD erpl_edi;
```

erpl_edi reads and writes the files and signs the login request. The API calls (challenge, login, upload) and the KSeF
number KSeF assigns are the user's system's part: erpl_edi makes no network access. Annotations are tax statements of the issuer: tell the user to check them with their tax adviser;
never present a default as tax advice.

## Read

```sql
SELECT number, type_code, seller.vat_id, buyer.name, currency, totals.payable,
       ksef.kind, ksef.annotations.split_payment, ksef.annotations.reverse_charge
FROM read_invoice('test/data/ksef/*.xml');
```

- `format = 'ksef'`, `version = 'FA(3)'`; FA(2) files are detected, not mapped (`map.not_yet`, tree in `raw`).
- `ksef.kind`: `VAT` (380, 389 self-billed), `KOR` (381 when it reduces, amounts negated; 384 when it adds), `ZAL`
  (386, advance), `ROZ` (380, final; `totals.prepaid` the advances, `ksef.remaining` what is still to pay).
- A file does not hold its KSeF number: it is in the download's filename.
- Lines before a correction have `ksef.before_correction = true`, negated.
- Guide: docs/guides/09-ksef.md.

## Write

One row per invoice, the same shape as for XRechnung (see the erpl-edi-write-invoices skill). For FA(3):

- **Seller:** a Polish NIP: `seller.vat_id` `PL` + ten digits (check digit is checked), or the NIP in `tax_number`.
- **Buyer:** `vat_id` `PL…` is the NIP, another EU prefix `KodUE`/`NrVatUE`, otherwise `NrID`; none is `BrakID`.
- **Units are text** (`szt.`, `kpl.`, `godz.`): no UN/ECE code needed.
- **VAT rates** are the Polish ones: `S` 23/8/5 (22/7 and 4/3 as well), `Z` 0 KR, `K` 0 WDT, `G` 0 EX, `E` zw, `O`
  np I, `AE` oo or np II by the buyer's country. 19 % or any other rate is `write.code`, with the table.
- **Another currency** needs `ksef = {'exchange_rate': …}` (or the VAT in PLN in `ksef.vat_pln`).
- **Credit notes:** `type_code '381'`, `preceding_invoices`, and `ksef = {'correction': {'reason': '…'}}`.

```sql
CREATE TABLE billing AS SELECT
  'FV/2026/12/001' AS number, DATE '2026-12-15' AS issue_date, DATE '2027-01-14' AS due_date, 'PLN' AS currency,
  'K-1001' AS buyer_reference,
  {'name': 'Tekstylia Domowe Sp. z o.o.', 'vat_id': 'PL1111111111',
   'address': {'lines': ['ul. Marszałkowska 10/12'], 'postcode': '00-590', 'city': 'Warszawa', 'country': 'PL'}} AS seller,
  {'name': 'Hotel Pod Lipami', 'vat_id': 'PL2222222222', 'electronic_address': {'scheme': 'EM', 'id': 'faktury@podlipami.example'},
   'address': {'lines': ['ul. Lipowa 7'], 'postcode': '31-001', 'city': 'Kraków', 'country': 'PL'}} AS buyer,
  {'means_code': '58', 'accounts': [{'iban': 'PL61109010140000071219812874'}]} AS payment,
  [{'id': '1', 'quantity': 10, 'unit': 'szt.', 'price': {'net': 120.00}, 'vat': {'category': 'S', 'rate': 23},
    'item': {'name': 'Zasłony'}}] AS lines;
```

Check first, then decide what FA(3) cannot carry:

```sql
SELECT number, p.severity, p.rule, p.location, p.message
FROM billing b, unnest(check_invoice(b, 'ksef')) AS u(p)
WHERE p.severity = 'error';
```

- `write.not_carried` (an error): a filled field FA(3) has no place for (buyer reference, electronic addresses, order
  line references …). Ask the user per field: leave it NULL, or name it in `drop` (then `write.dropped`, info). The
  message names the exact `drop` entry. `allow_lossy` writes anyway without naming fields: prefer `drop`.
- `write.defaulted` (info): an annotation nothing decided, written as "no". Ask the user about `cash_accounting`
  (metoda kasowa) and `self_billing` (samofakturowanie) for their business; pass them as options or set the
  `ksef.annotations` column. Reverse charge, split payment for annex-15 goods over 15 000 PLN, and exemptions follow
  from the data.
- `write.converted` (info): a document allowance or charge became a line with a marker; it reads back as the
  allowance.

```sql
COPY (SELECT * FROM billing) TO 'out/ksef' (FORMAT ksef,
      drop ['buyer_reference', 'buyer.electronic_address'],
      cash_accounting false, self_billing false, OVERWRITE);
```

- Options: `drop`, `cash_accounting`, `self_billing`, `split_payment`, `triangular`, `prepared_at`
  (`DataWytworzeniaFa`; a TIMESTAMPTZ as is, a TIMESTAMP is session-local; written in UTC; default now),
  `system_info` (default `erpl_edi <version>`), `allow_lossy`, `file_column`. `drop` with a path FA(3) always carries is a
  binder error listing the valid paths; one it carries in some cases (a KOR's `preceding_invoices`, an
  `other_parties` role FA(3) has) is `write.usage` where the invoice writes it: remove it from the row instead.
  `erpl_edi_model()` shows per field what FA(3) does (`ksef`) and its `drop` entry (`ksef_drop`). The KSeF options on another format are a binder error.
- `to_ksef(b, drop := [...], cash_accounting := false, ...)` returns the XML; `check_invoice(b, 'ksef', drop := ...)`
  takes the same named options.
- All or nothing: one bad invoice writes no file. Every file is checked against the FA(3) schema and read back first.
- Examples: examples/10_billing_to_ksef.sql (writing FA(3)) and examples/12_ksef_login.sql (signing and verifying the
  login request).

## Sign the KSeF login (XAdES)

```sql
CREATE TEMPORARY SECRET ksef_seal (TYPE ksef, pkcs12_path 'test/data/xades/keys/rsa.p12', password 'test');
SELECT xades_sign(ksef_auth_request('20250604-CR-461EA5B000-537A6BA15D-D7', 'nip', '1111111111')) AS signed;
```

- The challenge (36 characters) comes from the KSeF API call the user's system makes. `context_type` is `nip`,
  `internal_id` or `nip_vat_ue`.
- The secret: `pkcs12_path` (local) or `pkcs12_base64` with `password`, or `private_key` + `certificate` (PEM). Always
  `TEMPORARY` (a persistent secret stores the password in plain text). Never echo, log or put a key or password in
  a file you write; never paste one into a message. A literal password stays in DuckDB's query log while logging is on.
- With two `ksef` secrets, name one: `secret := 'ksef_seal'`. The secret signs KSeF login requests only. It is
  looked up each time a query runs; `pkcs12_path` is read once at `CREATE` (a replaced file changes nothing:
  create the secret again). Sign right after asking for the challenge (it lives 10 minutes).
- Anyone who can query the connection can sign with the secret: recommend a separate connection or process.
- Errors end in `[xades.<code>]`: `key_invalid` (wrong password), `key_mismatch`, `key_too_small`,
  `root_not_allowed`, `bad_option` (a wrong NIP check digit, a challenge that is not 36 characters).

Check a signature:

```sql
SELECT v.intact, v.reason, v.signer.nip FROM (SELECT xades_verify(content) AS v FROM read_text('test/data/xades/positive/dss-rsa.xml'));
```

- `intact` with `reason = 'ok'`; otherwise the reason (`digest_mismatch`: edited after signing; guide 03 lists them).
- Intact is not trusted: no chain or revocation check. Read values from `signed_xml`, not from the file.
- Guide: docs/guides/09-ksef.md section 6.
