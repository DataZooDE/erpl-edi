# ADR 0009: KSeF FA(3), ZUGFeRD 1.0 and XAdES (W3)

Status: proposed, 2026-12-16.

**Crew review.** The design crew reviewed the first draft (run 20261216_170328: four members, all REQUEST_CHANGES,
findings F1–F24, action items 1–10). Every action item is taken over below, with one exception. Action item 1 asked to
split W3 into four PRs; the product owner (PO) decided to keep one PR. Instead, "Order of work" puts the XAdES spike
first and lets the FA(3) work run beside it, without waiting for the spike. The crew's resolutions of its three
disagreements are adopted: decisions 2, 5 and 6.

**PO decisions of 2026-12-16**, marked **(PO)** below:
- XAdES in C++ with OpenSSL, narrow profile;
- `xades_verify` accepts only the official client shapes and our own;
- a nested `ksef` STRUCT;
- document-level allowances and charges become lines;
- Adnotacje flags are derived first, then taken from issuer options, then default to "no" with a diagnostic;
- XAdES login only;
- FA(2) reading later, on request;
- one PR.

## Context
Since 1 February 2026 every structured invoice in Poland is an FA(3) XML file sent to KSeF, the Ministry of Finance's
national e-invoicing system. A company that reads XRechnung with `read_invoice` and writes it with `COPY` wants the same
for KSeF:
- read the invoices it downloads;
- write the ones it issues;
- check them before upload;
- sign the authentication request KSeF asks for.

The failure to avoid is the one in ADR 0005: a value lost or moved without a word. Here there are two more: a tax
annotation asserted without anyone deciding it, and a signature reported as intact over something other than what the
caller reads.

FA(3) is not EN 16931:
- VAT is reported per rate bucket (`P_13_x`/`P_14_x`).
- Corrections (KOR) carry differences.
- Mandatory annotations (`Adnotacje`) have no EN 16931 term.
- There are no document-level allowances or charges.

ZUGFeRD 1.0 is detected today but not mapped (`map.root`).

Sources, pinned in `docs/dev/FIXTURE-SOURCES.md`:
- **FA(3) XSD.** `schemat_FA(3)_v1-0E.xsd` plus `bazowe/StrukturyDanych_v10-0E.xsd` → `ElementarneTypyDanych_v10-0E.xsd`
  → `KodyKrajow_v10-0E.xsd`, namespace `http://crd.gov.pl/wzor/2025/06/25/13775/`. From CIRFMF/ksef-api (the renamed
  ksef-docs), MIT, byte-identical to crd.gov.pl.
- **Samples.** 13 distinct FA(3) templates from CIRFMF/ksef-client-csharp and -java (MIT), placeholders filled; all pass
  xmllint. None is a KOR, ZAL, ROZ or foreign-currency invoice.
- **MF brochure.** The FA(3) brochure ("information sheet", EN, 2026-08), with 58 example fragments.
- **XAdES requirements.** ksef-api `auth/podpis-xades.md` and `uwierzytelnianie.md`.
- **The two official signers:**
  - The C# client (`KSeF.Client/Api/Services/SignatureService.cs`) uses .NET `SignedXml`.
  - The Java client uses EU DSS 6.3: XAdES-BASELINE-B, enveloped, XPath-Filter2 `subtract /descendant::ds:Signature` +
    exc-c14n.

### Answers to the crew's open questions

| Question | Answer and source |
|---|---|
| Size limit | **Answered.** 1 000 000 bytes without attachments, 3 000 000 with. KSeF support can raise them per organisation. Source: ksef-api `faktury/weryfikacja-faktury.md` "Rozmiar pliku" and `limity/limity.md`. |
| Do a KOR's before and after lines share `NrWierszaFa`? | **Ambiguous in the MF brochure.** The field text of `StanPrzed` says "as separate lines with separate numbering". Example 23 shows before and after with the same number (1/1, 2/2). We read both forms and write separate numbers (decision 3). |
| Do ROZ buckets carry remaining or full amounts? | **Not confirmed.** The brochure says `P_15` is "the amount remaining to be paid" for ROZ, and that lines show "the full value of the order". For `P_13_x` it names only advance and corrective invoices. Art. 106f ust. 3 suggests remaining amounts. Decision 3 assumes that; a tax adviser must confirm it (Risks). |
| Does .NET emit an exc-c14n Transform on the SignedProperties reference? | **Yes.** The code adds `XmlDsigExcC14NTransform` to both references. It does **not** set `SignedInfo.CanonicalizationMethod`, and .NET's default there is **inclusive C14N 1.0** (`http://www.w3.org/TR/2001/REC-xml-c14n-20010315`). Real C# signatures therefore need inclusive C14N for `SignedInfo` (decision 13). This is read from the code and .NET's documented default, not executed: no .NET SDK was available. The real .NET vectors of decision 16 settle it. |
| KSeF-token authentication (RSA-OAEP)? | **No (PO).** XAdES login only. |
| Can other SQL callers use the signing secret? | **Yes:** every query on the connection can. Decision 15 limits what the secret signs, and the guide says so. |
| FA(2) after W3? | **Later, on request (PO).** |
| Does KSeF check `SigningTime` against the challenge? | **Not documented.** ksef-api `uwierzytelnianie.md` gives the challenge a lifetime of 10 minutes ("Czas życia challenge'a wynosi 10 minut"); neither it, `auth/podpis-xades.md` nor the changelog (which only adds `timestampMs` to the challenge response) ties `SigningTime` to the challenge. We default `SigningTime` to the running transaction's start, and the guide says to sign right after asking for the challenge. |

## Scope
- **FA(3):** read (`read_invoice`, `read_document`), validate (`validate_document`, generated XSD tables), write
  (`COPY … (FORMAT ksef)`, `to_ksef`, `check_invoice(…, 'ksef')`).
- **ZUGFeRD 1.0:** read only, BASIC, COMFORT and EXTENDED, XML and PDF.
- **XAdES:** `xades_sign`, `xades_verify`, and the helper `ksef_auth_request` (KSeF XAdES login only).

**Out of scope:**
- any KSeF API call or other network access (challenge, upload, session, token);
- KSeF-token login (RSA-OAEP);
- UPO, the KSeF receipt;
- KSeF numbers assigned by the system;
- OCSP/CRL, trust lists and certificate chains: "valid" means intact, never trusted;
- FA(2) mapping. It stays detected with a helpful `map.not_yet`: "FA(2) is detected and kept in `raw`; mapping is
  planned on request";
- FA_RR, PEF;
- writing ZUGFeRD 1.0;
- `Zalacznik` and `Zamowienie` on write.

## Order of work inside the one PR (PO: one PR)
The XAdES spike starts first because it carries the most risk. FA(3) does not wait for it. The PR merges only when
every track is green.

1. **Day 1, red tests first:**
   - the hand-written FA(3) samples (KOR reduction and increase, both with `StanPrzed`; ZAL; ROZ; EUR; reverse charge;
     margin), all xmllint-valid;
   - the XAdES vector harness with the real .NET and DSS vectors (decision 16).
2. **Track A, XAdES spike** (decisions 12–15) against the vector gate (decision 16). Then `xades_sign`, `xades_verify`
   and the secrets. If the gate fails, the PO decides on bergshamra; tracks B–D go on.
3. **Track B, XSD facets** (decision 10). First the regression: the regenerated CII and UBL tables are unchanged. Then
   the FA(3) tables.
4. **Track C, ZUGFeRD 1.0 dialect** (decision 11). Small and independent.
5. **Track D, FA(3):** reader, then projection and writer, then `check_invoice`, then self-check (decisions 1–9). It
   needs B for `write.schema`, and until then validates with xmllint in tests.
6. **Last:** docs, examples, skills, oracle wiring.

## Surface

```text
-- a KSeF download folder next to the XRechnung inbox: same columns, plus the FA(3)-only data in `ksef`
SELECT filename, format, version, number, issue_date, seller.vat_id, totals.payable,
       ksef.kind, ksef.annotations.split_payment,
       regexp_extract(filename, '(\d{10}-\d{8}-[0-9A-F]{6}-?[0-9A-F]{6}-[0-9A-F]{2})') AS ksef_number  -- not in the XML
FROM read_invoice('ksef/inbox/*.xml');                       -- format 'ksef', version 'FA(3)'

-- every problem before upload, including what was derived or defaulted (Info rows)
SELECT number, unnest(check_invoice(b, 'ksef', cash_accounting := false)) AS problem FROM billing_pl b;

-- the guide 05 billing view, unchanged: name the routing fields FA(3) has no place for
COPY (SELECT * FROM billing) TO 'out/ksef' (FORMAT ksef,
      drop ['buyer_reference', 'seller.electronic_address', 'buyer.electronic_address'],
      cash_accounting false, self_billing false, prepared_at TIMESTAMPTZ '2026-12-16 09:00:00+00', system_info 'ERP 4.2');
SELECT number, to_ksef(b, drop := ['buyer_reference']) AS xml FROM billing_pl b;

-- KSeF login: build, sign with a key held in a TEMPORARY secret, check
CREATE TEMPORARY SECRET ksef_seal (TYPE ksef, pkcs12_path 'certs/seal.p12', password '…');
CREATE TEMPORARY SECRET ksef_test (TYPE ksef, private_key '-----BEGIN PRIVATE KEY-----…',
                                   certificate '-----BEGIN CERTIFICATE-----…');
SELECT xades_sign(ksef_auth_request('20250604-CR-461EA5B000-537A6BA15D-D7', 'nip', '1111111111'),
                  secret := 'ksef_seal') AS signed;
SELECT (xades_verify(signed)).* FROM requests;
-- intact | reason | detail | shape | algorithm | digest | signing_time
--        | signer {subject, issuer, serial, sha256, not_before, not_after, nip, pesel, organization_identifier}
--        | signed_xml
SELECT * FROM requests WHERE xades_verify(signed).reason = 'digest_mismatch';
SELECT xades_verify(signed, certificate := pem).intact FROM requests;   -- also requires this exact signer
```

## Decisions

### FA(3) data

1. **One pipeline, one path table** (crew F6). Writing runs in this order:
   1. canonical `CompleteInvoice` (unchanged; ADR 0005);
   2. **FA(3) projection** `ProjectKsef(completed, options)`. It classifies every line and every document
      allowance/charge into a bucket *before* aggregating (decision 4), creates the converted allowance lines (which
      exist only here; decision 5), derives the annotations (decision 6), and composes the addresses (decision 2). The
      projection's buckets must reproduce completion's VAT per category and rate. A (category, rate) group that splits
      over two buckets (OSS and domestic at the same rate) is taxed per bucket, and the bucket taxes must add up to
      completion's tax for the group within 0.01 per extra bucket. Otherwise it is `write.total`, naming both buckets;
   3. serialise;
   4. `write.schema` against the generated FA(3) tables;
   5. read back with the FA(3) reader and compare under the path table. A difference is `write.internal`. The
      comparison knows which paths the projection changed (converted lines, composed or split addresses, excused
      paths).

   The code: `src/edi/edi_map_ksef.cpp` reads, and `edi_project_ksef.cpp` with `edi_write_ksef.cpp` writes. One table
   classifies every model path as *written*, *derived*, *routing*, *not carried* or *refused*, as in ADR 0006
   decision 15.

   | Model | FA(3) |
   |---|---|
   | number, issue_date, currency | `Fa/P_2`, `P_1`, `KodWaluty` |
   | delivery.date; period_start, period_end | `P_6`; `OkresFa/P_6_Od`, `P_6_Do` |
   | seller | `Podmiot1`: `NIP` (decision 7), `Nazwa`, `Adres`, `DaneKontaktowe` ×3 (email, phone) |
   | buyer | `Podmiot2`: `NIP` (decision 7), or `KodUE`+`NrVatUE`, or `KodKraju`+`NrID` (→ `tax_number`), or `BrakID` |
   | other_parties | `Podmiot3`. `Rola` 1–11 ↔ UNTDID 3035 where one exists (1 factor `FC`, 6 payer `PR`, …; the table is in code with its source), else role `KSEF-<n>`. The rest goes in `other_parties[].ksef` |
   | tax_representative | `PodmiotUpowazniony` with `RolaPU` 3 |
   | lines | `FaWiersz`. `NrWierszaFa` is 1..n in order; the model id goes to `UU_ID` when it is not that number. `P_7` name, `P_8A` unit, `P_8B` quantity, `P_9A` = `price.net / price.base_quantity` (more than 8 decimals is `write.value`), `P_10` = the sum of line allowances, `P_11` net amount, `P_12` rate, `Indeks` seller id, `GTIN` (scheme 0160), `PKWiU`/`CN`/`PKOB`, `P_6A` line delivery date |
   | preceding_invoices | `DaneFaKorygowanej{DataWystFaKorygowanej, NrFaKorygowanej}`. The KSeF number goes in the new nested field `preceding_invoices[].ksef_number`; empty gives `NrKSeFN` 1. The canonical list is the only owner (crew F11) |
   | payment | Decision 8 |
   | references | `WarunkiTransakcji/Zamowienia` purchase order, `Umowy` contract, `WZ` despatch advice |
   | notes | `DodatkowyOpis{Klucz, Wartosc}` (subject code → `Klucz`, else `Uwagi`); seller `legal_info` → `Stopka/Informacje` |
   | prepaid, payable | Decision 3 |
   | type_code, kind | Decision 3 |

   **Not carried** (`write.not_carried`: an error unless the path is in `drop` or `allow_lossy` is set):
   - buyer_reference, electronic_address, contact name, trading_name, buyer legal_id;
   - sales order, project, tender, receiving-advice and accounting references, invoiced objects;
   - the remittance reference (BT-83), card, mandate, payee (unless it is the factor);
   - item description, buyer item id, origin country, attributes;
   - `price.gross` and `price.discount` (BT-148/147). `P_9B` is the price *including* VAT, so neither is ever written
     there;
   - a `base_unit` other than the line unit;
   - line charges, line notes, line periods, attachments, rounding.

   **Routing**, an Info note only: specification_id and business_process.

   **`drop LIST<VARCHAR>`** (crew F8). It turns the named not-carried paths into Info `write.dropped`; an unknown path
   is a binder error. The `write.not_carried` message shows the `drop [...]` that fixes it, so the guide 05 billing
   view writes unchanged.

2. **Addresses.** On write, `AdresL1` = the address lines joined with `, `, and `AdresL2` = `postcode city`, with
   `, subdivision` appended when present. Each part has at most 512 characters (`write.value`).

   On read, `AdresL1` and `AdresL2` always go into `address.lines`. A Polish postcode is split out only under a fixed
   format, not a guess (crew resolution): when `KodKraju` = PL and `AdresL2` matches `^\d{2}-\d{3} (.+)$` exactly,
   `postcode` and `city` are set too (`00-001 Warszawa` → 00-001, Warszawa). Otherwise both stay NULL. The round trip
   excuses `address.lines` (one entry with a composed line) and, outside PL, postcode and city.

3. **Corrections, advances, settlement and signs** (crew F1, F2, F10). Written as red tests first, with hand-written
   samples.
   - **type_code ↔ `RodzajFaktury`:**
     - 380 ↔ VAT, 386 ↔ ZAL, 381/384 ↔ KOR.
     - `ksef.kind` selects ROZ, UPR, KOR_ZAL or KOR_ROZ and must agree with `type_code`: ROZ/UPR need 380, KOR_* need
       381 or 384. A conflict is `write.code`. The reader maps ROZ and UPR to 380, KOR_ZAL and KOR_ROZ to 381/384 by
       sign, and keeps the kind.
   - **Signs:**
     - EN 16931 credit notes (381) carry positive amounts. KOR carries signed differences.
     - **Write 381:** every amount is negated (line quantity and net amount, buckets, `P_15`). The price stays positive
       (`P_8B` −1, `P_9A` 90, `P_11` −90, as in brochure example 23).
     - **Write 384:** the amounts as given (differences), whatever their sign.
     - **A 381 states positive amounts**; one that adds up below zero is `write.value` on `type_code`, naming 384
       (user decision after the crew's F1).
     - **Read KOR** with `P_15` < 0 → 381 with every amount negated; with `P_15` ≥ 0, a zero sum included → 384 as
       written. The read-back compares this normalised form: a negative 384 that reads back as a positive 381 is the
       same invoice, and so is a zero-sum 381 that reads back as a 384.
   - **Before-correction lines (`StanPrzed`).**
     - The reader turns each before line into a model line with its quantity and net amount negated (the "removal"
       method, which the brochure calls equivalent) and `lines[].ksef.before_correction` = true. So the lines add up
       to the difference in `P_13_x`, and BR-CO-10 holds.
     - The writer turns them back: `StanPrzed` 1, signs restored.
     - Before and after lines may share `NrWierszaFa` when read (brochure example 23). Model line ids need not be
       unique (ADR 0005 decision 5). The writer numbers 1..n and keeps the model id in `UU_ID`.
   - **Prepaid and payable.** `totals.prepaid` is written as one `Rozliczenie/Odliczenia` with `Powod`
     `Zapłacono wcześniej (BT-113)`, then `SumaOdliczen`, and `DoZaplaty` = payable (a negative payable is written as
     `DoRozliczenia`).
     - Reading: an `Odliczenia` with exactly that `Powod` → prepaid; other charges and deductions → `ksef.settlement`;
       payable = `DoZaplaty`, else −`DoRozliczenia`, else `P_15`.
     - Totals are never corrected. A payable that the settlement entries make differ from inclusive − prepaid keeps
       both values, with `map.totals`.
   - **ROZ (final invoice after advances).** Assumption to confirm, see Context: lines show the full value, buckets
     the remaining value, and `P_15` the remainder.
     - Reading: `vat_breakdown` is computed from the lines (full value); the bucket values go to
       `ksef.remaining LIST<{category, rate, taxable, tax}>`; `totals.prepaid` = full gross − `P_15`; and
       `ksef.advance.invoices` lists the `FakturaZaliczkowa` entries.
     - Writing ROZ needs `ksef.advance.invoices` and the deducted VAT per bucket (`ksef.advance.vat`). Buckets = full −
       deducted, and `totals.prepaid` must equal full gross − `P_15` (`write.total`).
   - **ZAL (advance invoice).** Buckets and `P_15` are the advance. Lines are optional. `Zamowienie` stays in `raw`,
     and its `P_12Z` gives the bucket rates when there are no lines.

4. **VAT per rate bucket** (crew F3, F16). The projection classifies lines and converted allowances by category, rate,
   buyer location and two line facts: `lines[].ksef.supply` (`goods` | `services`) and `lines[].ksef.oss`. Buyer
   location comes from `buyer.address.country`, else from the `vat_id` prefix; when needed and missing, it is
   `write.missing`. **The table needs a Polish tax adviser's confirmation before release (Risks).**

   | Category, rate, facts | Bucket | `P_12` |
   |---|---|---|
   | S 23 or 22 | `P_13_1`, `P_14_1` | `23`, `22` |
   | S 8 or 7 | `_2` | `8`, `7` |
   | S 5 | `_3` | `5` |
   | S 4 or 3 (taxi flat rate) | `_4` | `4`, `3` |
   | S, any rate, `oss` | `_5` | `P_12_XII` = rate |
   | Z 0 | `P_13_6_1` | `0 KR` |
   | K 0, `supply` goods | `P_13_6_2` | `0 WDT` |
   | K, `supply` services | `P_13_9` | `np II` |
   | G 0 | `P_13_6_3` | `0 EX` |
   | E (reason → `P_19A`, or `ksef.annotations.exemption_basis_*`) | `P_13_7` | `zw` |
   | O | `P_13_8` | `np I` |
   | AE, buyer in PL | `P_13_10` | `oo` |
   | AE, buyer in another EU state | `P_13_9` | `np II` |
   | AE, buyer outside the EU | `P_13_8` | `np I` |
   | E with VATEX-EU-D/F/I/J (margin scheme) | `P_13_11` and `PMarzy` (D travel, F second-hand, I art, J antiques) | none |

   - Anything else is `write.code` with this table in the message: S 19 without `oss`, L, M, or K without `supply`.
   - **Reading** reverses the table. A bucket's rate comes from the lines' `P_12`. Without lines it comes from
     `P_14/P_13` matched against the bucket's allowed rates within 0.01; when that is ambiguous or impossible, the rate
     is NULL with `map.ksef_rate`. For ZAL, `P_12Z` gives it.
   - **Foreign currency.** When `KodWaluty` is not PLN, `P_14_xW` is required. It comes from `ksef.vat_pln` per
     (category, rate), or is computed from `ksef.exchange_rate`. BT-111 (`totals.tax_in_tax_currency`, when given, else
     round(Σ tax × rate, 2)) is split over the buckets by the largest-remainder method, so the parts always add up.
     Neither a rate nor `vat_pln` is `write.missing`. The reader fills `ksef.vat_pln` and sets `tax_currency` = PLN.

5. **Document-level allowances and charges become lines (PO; crew F9 and resolution).**
   - Entry *k* of `allowances_charges` becomes a line after the last real line, in the projection only:
     - `NrWierszaFa` = n + k;
     - `P_7` = the reason; else the code's name from UNTDID 5189/7161; else `Rabat` (allowance) or `Obciążenie`
       (charge);
     - `P_8B` = −1 for an allowance or 1 for a charge, with `P_9A` = the amount (positive) and `P_11` = the signed
       amount;
     - its bucket from its `vat_category` and `vat_rate` (required, BR-32/37; else `write.missing`). `supply` and
       `oss` are taken from the lines of the same category and rate when they all agree, else `write.missing`.
   - A line-level `DodatkowyOpis` with `NrWiersza` = that line, `Klucz` = `erpl-edi:v1:BG-20` (allowance) or `:BG-21`
     (charge), and `Wartosc` = `reason=<pct>;code=<pct>;base=<pct>;percent=<pct>` carries what the line cannot hold.
     All four keys are always present; an empty value means absent. Values are percent-encoded (RFC 3986 unreserved
     characters kept).
   - The 10 000-line limit is checked after conversion.
   - Each conversion is an Info `write.converted` naming `allowances_charges[k]` and the line number; `check_invoice`
     lists it.
   - **Read-back.** A line becomes an allowance or charge again only when all of these hold; otherwise it stays a line
     with Info `map.converted_kept` saying which invariant failed:
     - exactly one marker for that line, version `v1`;
     - all four keys parse;
     - `P_8B` is −1 or 1 matching the marker;
     - `P_9A` = |`P_11`|;
     - no `P_9B`, `P_10`, `Indeks`, `GTIN`, `UU_ID` or classification on the line;
     - the line is after every real line.

     If they hold, the result is Info `map.converted`, so our own files round-trip exactly. Other issuers' lines are
     never touched.
   - Line allowances: one marker per allowance (`erpl-edi:v1:BG-27`, with the amount), and their sum in `P_10`. A line
     charge is `write.not_carried`.

6. **Adnotacje: derived, then issuer options, then "no" with a diagnostic (PO; crew F4, F5).** For each flag, in this
   order:
   1. A model fact that decides it:
      - `type_code` 389 → `P_17` (self-billing) 1;
      - buckets 9 or 10 → `P_18` (reverse charge) 1;
      - bucket 7 → `Zwolnienie/P_19` with its basis;
      - bucket 11 → `PMarzy`;
      - split payment: any line with `lines[].ksef.annex15` and a gross total that *exceeds* 15 000 PLN (converted with
        `ksef.exchange_rate` when the currency is not PLN; no rate is `write.missing`) → `P_18A` 1.

      An explicit row value that contradicts a derived 1 is `write.value`, naming the fact.
   2. The row's `ksef.annotations.*`.
   3. The issuer-level option of COPY, `to_ksef` and `check_invoice`: `cash_accounting` (P_16), `self_billing` (P_17),
      `split_payment` (P_18A), `triangular` (P_23).
   4. "No" (`2` / `P_19N` / `P_22N` / `P_PMarzyN`), with an Info `write.defaulted` naming each flag.

   `Podmiot2/JST` and `GV` follow steps 2–4. The guide and `write.defaulted` say: **this is not tax advice**. The
   derivations need a tax adviser's confirmation (Risks).

7. **NIP and VAT ids** (crew F12).
   - **Reading:** `Podmiot1/NIP` and `Podmiot2/NIP` go into `vat_id` as `PL` + NIP and into `tax_number` as the bare
     NIP. FA(3) has no flag for a seller exempt under art. 113, so its NIP still appears as `vat_id`. The guide states
     this, and shows the join `replace(vat_id, 'PL', '') = nip`.
   - **Writing:** NIP comes from `vat_id` (a `PL` prefix is stripped; another country is `write.value` for `Podmiot1`),
     else from `tax_number` when it is a valid NIP. If both are given and differ, it is `write.value`.
   - Every NIP is checked with the checksum (weights 6 5 7 2 3 4 5 6 7), as KSeF does.

8. **Payment means, many to one** (crew F17). The write table, with an explicit inverse on read:

   | UNCL 4461 | `FormaPlatnosci` | Read back as |
   |---|---|---|
   | 10 | 1 cash | 10 |
   | 48, 54, 55 | 2 card | 48 |
   | 20 | 4 cheque | 20 |
   | 30, 31, 42, 58 | 6 transfer | 30 |
   | 68 | 7 mobile | 68 |
   | anything else | `PlatnoscInna` 1 + `OpisPlatnosci` = the code and its name | that code |

   3 (voucher) and 5 (credit) read as means_code NULL with the Polish name in `means_text`. The round trip excuses
   exactly the many-to-one codes. Accounts go to `RachunekBankowy{NrRB, SWIFT, NazwaBanku}`; due date to
   `TerminPlatnosci/Termin`.

9. **The `ksef` STRUCT (PO), with owners made explicit** (crew F11). NULL for other formats. It gets a release note
   under ADR 0004 decision 2.
   - **Top-level `ksef`:**
     - `kind`, `generated_at`, `system_info`, `issue_place` (P_1M);
     - `annotations {cash_accounting, self_billing, reverse_charge, split_payment, triangular, new_transport,
       margin_scheme, exemption_basis_act, exemption_basis_directive, exemption_basis_other}`;
     - `buyer_jst`, `buyer_vat_group`, `buyer_customer_number`, `buyer_id`, `seller_status`, `seller_eori`,
       `buyer_eori`;
     - `correction {reason, type, period}` (the corrected invoices themselves are in `preceding_invoices`);
     - `advance {invoices LIST<{number, ksef_number}>, partial LIST<{date, amount, exchange_rate}>, vat LIST<…>}`;
     - `remaining LIST<…>`;
     - `payment {paid, paid_date, partial LIST<{amount, date, means}>, link, ipksef, factor_accounts, discount_terms,
       discount_amount}`;
     - `settlement {charges, deductions LIST<{amount, reason}>}`;
     - `exchange_rate`, `vat_pln LIST<{category, rate, tax}>`, `fiscal_receipt`, `related_parties`, `excise_refund`.
   - **Nested fields elsewhere**, so nothing depends on list positions:
     - `lines[].ksef {gtu, procedure, annex15, supply, oss, excise_amount, vat_amount, gross_price, gross_amount,
       exchange_rate, before_correction}`;
     - `other_parties[].ksef {role_code, role_text, share, customer_number, buyer_id}`;
     - `preceding_invoices[].ksef_number`.
   - **Precedence** for `generated_at` and `system_info` (crew F19): the row's value, then the option, then the
     default.
     - `generated_at` reuses the existing `prepared_at` option. A TIMESTAMPTZ is taken as is; a TIMESTAMP is local
       time and is converted to UTC. The default is the transaction start in UTC.
     - The default for `system_info` is `erpl_edi <version>`.
   - Everything else in FA(3) (`NoweSrodkiTransportu` details, `Transport`, `Zamowienie`, `Zalacznik`) is read into
     `raw` only; when given on write it is `write.not_carried`.

10. **XSD codegen learns the facets FA(3) uses** (crew F22). `codegen/xsd_codegen.py` and `edi_xsd.cpp` change
    together.
    - **Patterns.** XSD regex is compiled into an NFA program. The supported subset is classes, ranges, `\d`, `{m,n}`,
      `?*+`, groups and alternation; anything else fails the build.
      - Matching works on code points (UTF-8 decoded).
      - `\d` is ASCII `[0-9]`, a recorded deviation from `\p{Nd}`: we are stricter than xmllint, the agreement test
        lists it.
      - Patterns of one derivation step are alternatives; patterns of different steps must all match.
      - The program is capped at 4 096 states at codegen. Matching is O(text × states) with no recursion; `std::regex`
        is out.
    - **Facet order.** whiteSpace normalisation, then length, pattern and enumeration on the normalised text, then the
      value facets. The value facets (`minInclusive`, `maxInclusive`, `minExclusive`, `totalDigits`,
      `fractionDigits`) are compared exactly with `edi_decimal` and lexical dates.
    - **Also supported:** `union`, and `xsd:import`/`xsd:include` from a local directory (no http).
    - **Agreement test.** The regenerated CII and UBL tables must be byte-identical to today's. The FA(3) tables must
      agree with xmllint on the 13 samples, our samples, and mutants (`test/data/xsd_mutants`), one per facet kind and
      one per pattern.
    - **Checked before writing, beyond the XSD** (ADR 0005 decision 8): NIP checksums, dates 2006-01-01..2050-01-01,
      at most 10 000 lines after conversion, at most 100 Podmiot3, code lists (currency, country, GTU, procedure), and
      the size limit (1 000 000 bytes; `write.value`).

### FA(3) as built (for the crew's review)

Where the writer, as built in Phase 2, differs from or adds to the decisions above:

- **Line notes are carried** (decision 1 left them out): a line note is `Fa/DodatkowyOpis` with `NrWiersza` = the
  line's number, `Klucz` the subject code (`Uwagi` when there is none) and `Wartosc` the text; the reader gives a
  `Uwagi` key back as an empty subject code. The allowance markers of decision 5 use the same element.
- **`P_6A`** (the line's date of supply) is written when a line's `period_start` equals its `period_end`; a real
  period has no place on a line and is `write.not_carried`.
- **A buyer without a Polish or EU VAT id** goes as `NrID` with `KodKraju`; it reads back as `buyer.tax_number`, so
  the self-check excuses `buyer.vat_id` there.
- **One `TerminPlatnosci`.** `due_date` is `Termin`; `payment.terms` is `TerminOpis` (`Ilosc`, `Jednostka`,
  `ZdarzeniePoczatkowe`) when it reads `<number> <unit> <event>`. Any other text is a document `DodatkowyOpis` with
  `Klucz` `erpl-edi:v1:BT-20` (at most 256 characters), which the reader gives back as `payment.terms` (crew F10).
- **`KursWaluty` on the lines** (`FaWiersz/KursWaluty`) for an invoice in another currency; `KursWalutyZ` only on ZAL.
- **`ZnacznikZaplatyCzesciowej`** follows its XSD annotation: written with the partial payments (the schema puts it in
  their sequence), `1` while a part is paid, `2` when `ksef.payment.paid` is true and two or more parts paid it in
  full; the reader maps `2` to `paid`. One part that pays all is `Zaplacono` with its date.
- **The read-back compares each bucket**: every written `P_13_x`/`P_14_x` against what the VAT breakdown puts into
  it (signed as written), besides the totals; a ROZ writes what is still to pay, which the totals check covers.
- **What only the schema would refuse is the row's `write.value`** (crew F4), never `write.schema`: the NIP pattern
  `[1-9]((\d[1-9])|([1-9]\d))\d{7}` (also in `ksef_auth_request`), the date ranges (`TDataT` 2006-01-01, `TData`
  2016-07-01, both to 2050-01-01), `DataWytworzeniaFa` as a UTC dateTime without an offset, and an e-mail `text@text`.
  `write.schema` stays the backstop for a bug of ours.
- **FA(3) flags are 1 or absent**: an explicit `false` (`before_correction`, `annex15`, `oss`, `fiscal_receipt`, …)
  reads back as absent, and the read-back takes the two as equal (crew F5).
- **One table classifies every model path** (crew F11): `KsefPathRules()` in `edi_write_ksef.cpp` says per pattern
  whether FA(3) writes it, writes it in some cases, derives it, treats it as routing or has no place for it, whether
  `drop` may name it, and how the read-back compares it. The projection's sweep, the `drop` check and the
  self-check use it, and `erpl_edi_model()` shows it (`ksef`, `ksef_drop`); a SQL test pins it against the model.
- **`drop` on a written path is `write.usage`** (crew F2): a conditional path the invoice writes (a KOR's
  `preceding_invoices` and `ksef.correction`, an `other_parties` entry in a role FA(3) has) cannot be dropped; the
  error is per place. `payee` is never written: a factor is `other_parties` with role 1, so `drop ['payee']` is fine.
- **The read-back compares more** (crew F9): the account numbers (`NrRB` against `iban` or `account_number`), each
  line's bucket (category, rate, OSS, supply), the classifications as written (`PKWiU`, `CN`, `PKOB`), `base_unit`,
  `prepaid` and `tax_exclusive`. Addresses and means of payment read back in another form and stay excused.
- **Split payment on a correction is not derived** (crew F13): a KOR with annex-15 lines needs
  `ksef.annotations.split_payment` or the option `split_payment`, else `write.missing`; the correction's own `P_15`
  says nothing about the corrected invoice's gross. Question 2 for the tax adviser (Risks).

### XAdES in SQL as built

- `xades_verify(xml)` takes VARCHAR or BLOB (`read_blob`), so a UTF-16 file reaches the verifier (`malformed`) instead
  of failing `read_text`. `signing_time` is VARCHAR, as signed (.NET writes seven fractional digits); the signer's
  `not_before`/`not_after` are TIMESTAMPTZ.
- The key is loaded and checked at `CREATE SECRET`, and again each time a query runs `xades_sign` (crew F3): the
  bind data holds only the secret's name, `signing_time` and the padding; the secret, its key and the default
  `SigningTime` are resolved per execution (the function's local state), so `PREPARE`, `DROP SECRET`, `EXECUTE`
  fails with "no ksef secret", and a prepared statement signs with the time of the transaction that runs it.
  `xades_sign` is VOLATILE. The same holds for the default `prepared_at` of `to_ksef`, `check_invoice` and
  `COPY (FORMAT ksef)`; `to_ksef` and `check_invoice` are CONSISTENT_WITHIN_QUERY, so no plan folds a time in.
- `pkcs12_path` is read at `CREATE SECRET` only; the secret stores the bytes as `pkcs12_base64` (redacted in
  `duckdb_secrets()`), so a file replaced later does not change the key (crew F3).
- Copies of key material (the PEM key, the password, the PKCS#12 bytes and their base64) are wiped with
  `OPENSSL_cleanse` by an RAII buffer, also when an exception passes (crew F12).
- `xades_sign` and `xades_verify` pass a `ParseContext` whose cancel check polls the query's interrupt (crew F8);
  a cancelled call stops the query. An unparsable `certificate :=` is `xades_verify: … [xades.bad_option]` (F14).
- Canonicalisation is linear in attributes and namespace declarations (crew F7): one namespace map per pass,
  changed on the way down and restored on the way up (no copy per element), inclusive C14N compares only what an
  element declares against its parent, and attributes merge with inherited `xml:*` by one set lookup. Hostile
  shapes (100 000 attributes on one element; 4 000 namespaces over 60 000 elements) are core tests with a time
  bound, `make fuzz` mutates signed requests through `Verify`, and `scripts/test_interrupt.py` interrupts
  `xades_verify` over 2 000 rows of a 4 MB request.
- DuckDB's own query log keeps statement text, so a password written as a literal in `CREATE SECRET` is there while
  logging is on; the guide says so and shows `getvariable`. erpl_edi itself logs nothing.
- `ksef_auth_request` checks a NIP's check digit; an `InternalId` or `NipVatUe` value only for 1 to 64 printable
  characters (no official pattern is pinned offline).

### ZUGFeRD 1.0

11. **A dialect switch in the CII reader, with context-aware renames** (crew F23). `MapCiiInvoice` takes a
    `CiiDialect`: the namespaces (rsm `urn:ferd:CrossIndustryDocument:invoice:1p0`, ram `…:12`, udt `…:15`) and a
    rename table keyed by **parent and child** local name:

    | ZUGFeRD 1.0 (parent / child) | CII D16B |
    |---|---|
    | (root) `CrossIndustryDocument` | `CrossIndustryInvoice` |
    | `SpecifiedExchangedDocumentContext`, `HeaderExchangedDocument`, `SpecifiedSupplyChainTradeTransaction` | `ExchangedDocumentContext`, `ExchangedDocument`, `SupplyChainTradeTransaction` |
    | transaction / `ApplicableSupplyChainTrade{Agreement,Delivery,Settlement}` | `ApplicableHeaderTrade*` |
    | line item / `SpecifiedSupplyChainTrade{Agreement,Delivery,Settlement}` | `SpecifiedLineTrade*` |
    | header settlement / `SpecifiedTradeSettlementMonetarySummation` | `SpecifiedTradeSettlementHeaderMonetarySummation` |
    | line settlement / `SpecifiedTradeSettlementMonetarySummation` | `SpecifiedTradeSettlementLineMonetarySummation` |
    | `ApplicableTradeTax` or `CategoryTradeTax` / `ApplicablePercent` | `RateApplicablePercent` |
    | line settlement / `SpecifiedTradeAccountingAccount` | `ReceivableSpecifiedTradeAccountingAccount` |
    | `*ReferencedDocument` / `ID` | `IssuerAssignedID` |

    Other differences:
    - Reference `IssueDateTime` is ISO text and is read too.
    - `SpecifiedLogisticsServiceCharge` becomes a document charge.
    - `AdditionalReferencedDocument/TypeCode` uses UNTDID 1153 qualifiers: ON → purchase order, VN → sales order,
      others go to `raw` with `map.not_carried`.

    `specification_id` keeps the guideline id, and `profile` stays BASIC/COMFORT/EXTENDED. Validation stays NULL: no
    ZUGFeRD 1.0 schema with a clear licence.

### XAdES

12. **Our own code, C++ and OpenSSL (PO).**
    - `src/edi/edi_c14n.{hpp,cpp}` and `edi_xades.{hpp,cpp}` contain no DuckDB.
    - `register_xades.cpp` registers `xades_sign`, `xades_verify`, `ksef_auth_request` and the secret type.
    - OpenSSL 3.6 is already linked, so nothing new enters the build.
    - Bergshamra (Rust, BSD-2) is the fallback, only if the gate (decision 16) fails and the PO agrees.

13. **A byte-faithful parse, and the C14N scope** (crew F14, F21).
    - **Parsing.** The signature code parses with pugixml using full flags: comments, processing instructions and
      whitespace text kept; EOL and attribute normalisation and character references as XML 1.0 requires. DOCTYPE is
      still rejected. Input must be UTF-8, else `malformed`.
    - **Budgets**, before allocation; past a budget the reason is `limit`:
      - every node kind kept (elements, attributes, text, comments, PIs) is counted in the pre-count;
      - input at most 16 MiB;
      - canonical output at most 4 × input + 64 KiB;
      - at most 2 `Reference`s, 10 certificates and 64 KiB per decoded certificate;
      - cancellation checked every 64 KiB of canonical output.
    - **Source offsets.** A small depth-tracking scan (tags, comments, PIs, CDATA) records the byte offsets of the root
      start and end tags, cross-checked against the pugixml tree.
    - **Signing** splices the `ds:Signature` text before the root's end tag; nothing else of the caller's bytes
      changes. An empty-element root (`<R/>`) is rewritten to `<R>…</R>`; C14N treats both forms the same.
    - **C14N, exactly what the shapes use:**
      - exclusive C14N 1.0 ± comments, over the document or an element's subtree, minus the signature;
      - **inclusive C14N 1.0 without comments, for `SignedInfo` only** (the .NET default; Context). Its inherited
        `xml:*` attributes and namespace context follow the spec.
      - `InclusiveNamespaces PrefixList`, C14N 1.1 and every other variant are rejected.
    - **"Text as C14N sees it."** `xades_verify` returns `signed_xml`, the canonical bytes of the signed root without
      the signature; the guide tells callers to read values from it. A comment inside signed text is intact (the spec
      removes comments for `URI=""`), and `signed_xml` shows the joined text.

14. **The accepted grammar, normative** (PO: only the official shapes and ours; crew F7, F18). Namespaces:
    `ds` = `http://www.w3.org/2000/09/xmldsig#`, `xades` = `http://uri.etsi.org/01903/v1.3.2#`,
    `f2` = `http://www.w3.org/2002/06/xmldsig-filter2`. Whitespace-only text between elements is ignored; any other
    child, attribute or text that is not listed rejects the signature.
    - **Document.** Exactly one `ds:Signature` anywhere, a child of the document element.
    - **`ds:Signature`** (attribute `Id` required) = `ds:SignedInfo`, `ds:SignatureValue`, `ds:KeyInfo`, `ds:Object`,
      each exactly once and in this order.
    - **`ds:SignedInfo`** = `CanonicalizationMethod` (C14N 1.0 inclusive, or exc-c14n ± comments), `SignatureMethod`,
      then exactly two `ds:Reference`s:
      - **R1**: `URI=""`, no `Type`. Transforms are exactly one of:
        - [enveloped-signature, exc-c14n] (C# and ours);
        - [`f2` with exactly one child `f2:XPath`, `Filter="subtract"`, trimmed text `/descendant::ds:Signature`, and
          the prefix `ds` in scope on that element bound to the `ds` namespace; then exc-c14n] (DSS).
      - **R2**: `URI="#x"`, `Type="http://uri.etsi.org/01903#SignedProperties"`, Transforms = [exc-c14n].
    - **Id resolution.** Ids are the attributes {`Id`, `ID`, `id`, `xml:id`}. Any value that occurs twice anywhere is
      `duplicate_id`. `#x` must resolve to exactly one element, and it must be the **only**
      `xades:SignedProperties`, child of the **only** `xades:QualifyingProperties` (with `Target` = `#` + the Signature
      Id), which is the only child of the only `ds:Object`.
      - `SigningTime` and `SigningCertificate` (v1 `Cert/CertDigest[/IssuerSerial]`, or `SigningCertificateV2`) are
        read **only from that resolved node**.
      - `UnsignedProperties` is ignored.
    - **`ds:KeyInfo`** = one `X509Data` with 1–10 `X509Certificate`. The signer is the certificate whose digest equals
      `CertDigest`, and there must be exactly one.
      - `IssuerSerial` is informational. .NET writes the serial through a little-endian `BigInteger`, which can be
        negative, and the issuer in .NET's own format, so a mismatch goes into `detail` and is not rejected.
        `CertDigest` is the binding.
    - **Algorithms.**
      - Digests: SHA-256/384/512.
      - Signatures: RSA PKCS#1 v1.5 and RSA-PSS (MGF1) with SHA-256/384/512, RSA at least 2048 bits; ECDSA
        P-256/384/521 with SHA-256/384/512, `SignatureValue` as R‖S of the curve's length.
      - SHA-1, MD5 and SHA-3 are `algorithm_not_allowed`.
    - **Result.**
      - `reason` is a closed code; `detail` VARCHAR names the reference, URI or algorithm. The codes: `ok`,
        `malformed`, `limit`, `no_signature`, `multiple_signatures`, `not_enveloped`, `duplicate_id`,
        `unresolved_reference`, `external_reference`, `reference_not_allowed`, `transform_not_allowed`,
        `c14n_not_allowed`, `algorithm_not_allowed`, `key_too_small`, `signed_properties_missing`,
        `cert_digest_mismatch`, `digest_mismatch`, `signature_mismatch`, `signer_mismatch`.
      - `intact` is true only with `ok`. `shape` is `csharp`, `dss` or `erpl`. On any failure, `signer`,
        `signing_time`, `algorithm` and `signed_xml` are NULL.
      - NULL input gives NULL. Nothing is fetched; no chain or revocation is checked.
    - **Our signer** writes the C# shape, but with exc-c14n for `SignedInfo`:
      - digest SHA-256 (SHA-384/512 for P-384/521);
      - RSA PKCS#1 v1.5 (`rsa_padding 'pss'` as an option);
      - `SigningTime` = the transaction start in UTC, or `signing_time`;
      - ECDSA with RFC 6979 nonces (OpenSSL `nonce-type`), so golden files are stable;
      - Ids `Signature` and `SignedProperties`. An input that already uses them gets `duplicate_id`.

15. **Keys and who can use them** (crew F15; open question).
    - **Secret `TYPE ksef`.** Either `private_key` + `certificate` (PEM; an encrypted key needs `password`), or
      `pkcs12_path` (a local path only: remote schemes are refused, and `enable_external_access` is respected) or
      `pkcs12_base64`, each with `password`.
    - **Restriction.** `sign_roots` (default `['{http://ksef.mf.gov.pl/auth/token/2.0}AuthTokenRequest',
      '{…/2.1}AuthTokenRequest']`) limits what the secret signs; anything else is refused unless the secret widens the
      list.
    - **Choosing the secret.** `secret :=` names it. Without it, the only `ksef` secret is used; with two or more, the
      error lists their names.
    - **Protection.**
      - Key material is redacted in `duckdb_secrets()` and never appears in errors, diagnostics or telemetry.
      - Buffers are cleared with `OPENSSL_cleanse`.
      - The key must match the certificate and meet the sizes of decision 14.
      - An expired certificate is a warning; KSeF decides.
    - **Who can sign.** Any SQL caller on the connection can sign with a secret it can name, so the secret is a signing
      oracle for whoever can run queries there. The guide says this plainly and recommends:
      - `TEMPORARY` secrets: a persistent secret stores the password in plain text;
      - a separate connection or process for signing;
      - keeping `sign_roots` at its default.
    - **`ksef_auth_request(challenge, context_type, context_value, subject_type := 'certificateSubject')`.**
      - `context_type`: `nip`, `internal_id` or `nip_vat_ue`, case-insensitive, also as the official element names
        `Nip`, `InternalId` and `NipVatUe`.
      - `subject_type`: `certificateSubject` or `certificateFingerprint`, case-insensitive.
      - The challenge must have 36 characters (API changelog). A NIP is checked with the checksum.
      - It writes namespace `…/token/2.0`, as both official clients do. The 2.0 XSD is not used: its IP patterns are not
        XSD regex.

16. **Spike gate: crypto validity and profile acceptance are separate** (crew F13). Every vector records two
    expectations:
    - `crypto_valid`: both oracles (EU DSS 6.3 and xmlsec1) must agree on it;
    - `profile_accepted`: our policy, assigned by hand with the decision number it follows from.

    Vectors:
    - **Positive vectors:**
      - **real .NET signatures** (RSA and P-256) from the CIRFMF ksef-client-csharp `SignatureService`, run in a
        pinned `dotnet/sdk:10.0` container by `make oracle` and committed;
      - DSS (= the Java client) RSA, P-256, P-384, P-521;
      - our own signatures.
    - **Attack mutants** (18):
      - tampered Nip, whitespace in Nip, tampered SigningTime and SignatureValue;
      - root wrapping;
      - an injected second ContextIdentifier;
      - an external reference;
      - the SignedProperties reference removed;
      - a comment in signed text (crypto_valid and accepted);
      - a duplicate Id.
    - **Grammar mutants**, one per rule of decision 14:
      - a second QualifyingProperties or SignedProperties;
      - an `f2` filter with `intersect`, another namespace, another XPath, or an extra child;
      - `ID`/`id`/`xml:id` duplicates;
      - a CertDigest that matches no certificate;
      - an empty-element root (signing);
      - PrefixList, C14N 1.1;
      - SHA-1, RSA-1024, P-192;
      - enveloping, two signatures, a signature not a child of root.
    - **Budget mutants** for decision 13.
    - **C14N vectors:** the W3C C14N 1.0 and exc-c14n examples.

    The gate is 100 % agreement on `crypto_valid` and 100 % `profile_accepted` as assigned. The spike also records:
    - our LoC;
    - the delta of the stripped loadable extension on linux_amd64;
    - CI builds on linux_amd64 (and musl), linux_arm64, osx_arm64 and windows_amd64 (MSVC);
    - one hour of libFuzzer on `xades_verify`, with no crash.

## Tests and oracles
- **Committed data:**
  - the FA(3) XSDs (MIT);
  - the 13 filled templates;
  - hand-written samples, validated by xmllint before commit, never produced by our writer: KOR reduction and
    increase, each with `StanPrzed` lines; ZAL; ROZ; EUR with `P_14_xW`; reverse charge PL and EU; OSS; margin.
- **XAdES vectors.** `test/data/xades/` holds keys made only for tests (the password in the README), all vectors with
  their two expectations, and a regeneration script.
- **`make oracle`:**
  - EU DSS 6.3 (pinned by SHA-256 in `scripts/oracle_tools.sh`) verifies every signature we make and signs the DSS
    vectors;
  - xmlsec1 verifies the same;
  - the .NET container makes the C# vectors;
  - xmllint validates every written FA(3) file.

  None of these run at query time.
- **Stories (SQL):**
  - a KSeF folder read, with buckets, signs and annotations checked by hand;
  - **the guide 05 view unchanged**, with `drop` → `COPY (FORMAT ksef)` → read back;
  - a 381 credit note → KOR with negative amounts → read back as 381;
  - a 10 % discount allowance → a converted line plus `write.converted` → read back as the allowance; the same file
    with the marker edited → kept as a line plus `map.converted_kept`;
  - an AE invoice to a German buyer → `np II` with `P_18` 1;
  - annex-15 goods over 15 000 PLN in EUR without a rate → `write.missing`;
  - a bad row (NIP checksum, S 19, kind ROZ with 381) → nothing written, each problem named;
  - sign → verify → `intact`; `replace()` in SQL → `reason = 'digest_mismatch'`.
- **Round trips:**
  - every FA(3) sample: read → write → read gives the same invoice, except the paths of decisions 2 and 8;
  - the EN 16931 corpus → ksef → read: exactly the dropped, not-carried and converted paths differ;
  - ZUGFeRD 1.0: the 3 akretion files with hand-read values; the 21 ZUGFeRDv1 PDFs (fetched) read, or a listed reason.
- **Hostile input** under `ulimit -v`: 10 000 lines, a million comments in a signed request, 1 MB attribute values,
  1 000 certificates, a DOCTYPE, and fuzz seeds from every vector.

## Docs
- **Guide `08-ksef.md`:**
  - reading, the `ksef` struct, the KSeF number from the filename;
  - the bucket table, corrections and signs;
  - Adnotacje: derived, options, defaults, and "not tax advice";
  - allowance → line;
  - `drop`;
  - checks before upload;
  - login signing with a TEMPORARY secret, who can use a secret, "valid" means intact, and reading from
    `signed_xml`.
- **Guide 01**, for AP staff: FA(2) archives are not mapped yet, and how `raw` helps.
- **`03-errors.md`:** `write.converted`, `write.defaulted`, `write.dropped`, `map.converted`, `map.converted_kept`,
  `map.ksef_rate`, and the `reason` codes.
- **README:** the format table, ZUGFeRD 1.0 marked as read.
- **Skills:** extend `erpl-edi-read-inbox` and `erpl-edi-write-invoices`; add `erpl-edi-ksef`.
- **Example:** `examples/09_billing_to_ksef.sql`, CI-tested.
- **Release note:** the new `ksef` column and the new nested fields.

## Risks
- **Polish tax law in code.** The bucket table (decision 4), the Adnotacje derivations (decision 6), the KOR sign rule
  and ROZ (decision 3) must be confirmed by a Polish tax adviser before release. Until then the guide marks them as
  "not tax advice". Defaults of "no" may be wrong for some issuers, and `write.defaulted` makes every one visible.
  Questions for the tax adviser:
  1. Do ROZ buckets carry what is still to pay (decision 3)?
  2. Does split payment (`P_18A`) on a correction follow the corrected invoice's gross (crew F13)? Until answered,
     the writer asks the row or the option instead of deriving it.
- **C14N bugs are signature-bypass bugs.** Mitigations: the narrow normative grammar, two oracles, attack, grammar and
  budget mutants, fuzzing, and the gate. Inclusive C14N for `SignedInfo` widens the code; it is needed only for the
  .NET shape.
- **Real .NET compatibility rests on the container vectors.** If .NET differs from the reading in Context, decision 13
  follows the vectors.
- **Allowance lines are visible to the recipient's books.** The marker is ours; another system's edit keeps them as
  lines (`map.converted_kept`).
- **A signing secret is usable by every query on its connection.** Mitigations: `sign_roots`, TEMPORARY secrets, and a
  separate connection.
- **Thin official samples.** Our hand-written KOR, ZAL and ROZ samples are checked by xmllint, not by KSeF's semantic
  validation.
- **The schema and auth rules can change.** XSDs are pinned by hash, and the docs repo has been renamed once already.
  The pattern subset fails loudly on new syntax.
- **One PR is large.** The order of work keeps FA(3) independent of the gate; the review is per track.
