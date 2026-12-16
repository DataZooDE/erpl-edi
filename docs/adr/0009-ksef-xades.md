# ADR 0009: KSeF FA(3), ZUGFeRD 1.0 and XAdES (W3)

Status: proposed, 2026-12-16. Product-owner decisions of 2026-12-16 are marked **(PO)**. Research, vectors and the
DSS oracle used below: scratchpad `w3-research/` (to be moved into the repo as described under Tests).

## Context
Since 1 February 2026 every structured invoice in Poland is an FA(3) XML file sent to KSeF, the Ministry of Finance's
national e-invoicing system. A German or Polish
company that reads XRechnung with `read_invoice` and writes it with `COPY` wants the same for KSeF: read the invoices
it downloads, write the ones it issues, check them before upload, and sign the authentication request KSeF asks for.
The failure we must avoid is the same as in ADR 0005: a value lost or moved without a word, and here also a signature
reported as valid when what it covers is not what the caller reads.

FA(3) is not EN 16931. VAT is reported per rate bucket (`P_13_x`/`P_14_x`), parties have Polish-specific identifiers
and flags, mandatory annotations (`Adnotacje`) have no EN 16931 term, and there are no document-level allowances or
charges. ZUGFeRD 1.0 is detected today but not mapped (`map.root`); three corpus files and 21 ZUGFeRD/corpus PDFs exist.

Sources (all pinned in `docs/dev/FIXTURE-SOURCES.md`):
- FA(3) XSD `schemat_FA(3)_v1-0E.xsd` plus `bazowe/StrukturyDanych_v10-0E.xsd` → `ElementarneTypyDanych_v10-0E.xsd`
  → `KodyKrajow_v10-0E.xsd`, namespace `http://crd.gov.pl/wzor/2025/06/25/13775/`. Source: CIRFMF/ksef-api (the
  renamed ksef-docs), MIT, byte-identical to crd.gov.pl.
- Samples: 13 distinct FA(3) templates from CIRFMF/ksef-client-csharp and -java (MIT), placeholders filled; all 13
  pass xmllint. There is no KOR (correction), ZAL (advance) or foreign-currency sample.
- XAdES requirements: ksef-api `auth/podpis-xades.md` and `uwierzytelnianie.md`.
- The two official signers: the C# client uses .NET SignedXml with enveloped-signature + exc-c14n. The Java client uses
  EU DSS 6.3 (XAdES-BASELINE-B, enveloped) with XPath-Filter2 `subtract /descendant::ds:Signature` + exc-c14n.

## Scope
- **FA(3):** read (`read_invoice`, `read_document`), validate (`validate_document`, generated XSD tables), write
  (`COPY … (FORMAT ksef)`, `to_ksef`, `check_invoice(…, 'ksef')`). FA(2) stays detected and unmapped (`map.not_yet`).
- **ZUGFeRD 1.0:** read only, BASIC, COMFORT and EXTENDED, XML and PDF.
- **XAdES:** `xades_sign`, `xades_verify`, and the helper `ksef_auth_request` that builds the unsigned
  `AuthTokenRequest`.

**Out of scope:** any KSeF API call or other network access (challenge, upload, session, token), UPO (the KSeF receipt),
KSeF numbers assigned by the system, OCSP/CRL, trust lists and certificate chains ("valid" means intact, never trusted),
FA_RR, PEF, writing ZUGFeRD 1.0, the `Zalacznik` attachment block on write.

## Surface

```text
-- a KSeF download folder next to the XRechnung inbox: same columns, plus the FA(3)-only data in `ksef`
SELECT filename, format, version, number, issue_date, seller.vat_id, totals.payable,
       ksef.kind, ksef.annotations.split_payment, ksef.correction.reason
FROM read_invoice('ksef/inbox/*.xml');                       -- format 'ksef', version 'FA(3)'

-- every problem before upload; NIP checksums, Adnotacje, VAT buckets, size limit
SELECT number, unnest(check_invoice(b, 'ksef')) AS problem FROM billing_pl b;

-- one file per invoice; generated_at fills Naglowek/DataWytworzeniaFa
COPY (SELECT * FROM billing_pl) TO 'out/ksef' (FORMAT ksef);
COPY (SELECT * FROM billing_pl) TO 'out/ksef' (FORMAT ksef, generated_at TIMESTAMPTZ '2026-12-16 09:00:00+00',
                                               system_info 'ERP 4.2', allow_lossy);
SELECT number, to_ksef(b) AS xml FROM billing_pl b;

-- KSeF authentication: build, sign with a key held in a secret, check
CREATE SECRET ksef_seal (TYPE ksef, pkcs12 'certs/seal.p12', password '…');
CREATE SECRET ksef_test (TYPE ksef, private_key '-----BEGIN PRIVATE KEY-----…', certificate '-----BEGIN CERTIFICATE-----…');
SELECT xades_sign(ksef_auth_request('20250604-CR-461EA5B000-537A6BA15D-D7', 'nip', '1111111111'),
                  secret := 'ksef_seal') AS signed;
SELECT (xades_verify(signed)).* FROM requests;
-- intact | reason | shape | algorithm | digest | signing_time | signer {subject, issuer, serial, sha256, not_before,
--        not_after, nip, pesel, organization_identifier} | signed_xml
SELECT xades_verify(signed, certificate := pem).intact FROM requests;   -- also requires this exact signer
```

## Decisions

1. **One mapper per direction, one path table (as ADR 0006 decision 15).** `src/edi/edi_map_ksef.cpp` reads and
   `edi_write_ksef.cpp` writes. One table classifies every model path for FA(3) as *written*, *derived*, *routing* or
   *not carried*. The writer check, the read-back self-check and the round-trip tests all use it. The mapping, in
   short:

   | Model | FA(3) |
   |---|---|
   | number, issue_date, currency | `Fa/P_2`, `P_1`, `KodWaluty` |
   | delivery.date / period_start, period_end | `P_6` / `OkresFa/P_6_Od`, `P_6_Do` |
   | seller | `Podmiot1`: `NIP` (vat_id without `PL`; a `PL` prefix is stripped, another country is `write.value`), `Nazwa`, `Adres`, `DaneKontaktowe` ×3 |
   | buyer | `Podmiot2`: `NIP`, or `KodUE`+`NrVatUE` (EU VAT id split), or `KodKraju`+`NrID`, or `BrakID`; `NrKlienta` from `ksef` |
   | other_parties | `Podmiot3`; `Rola` 1–11 ↔ UNTDID 3035 where one exists (1 factor `FC`, 6 payer `PR`, …; the table is in code with its source), else role `KSEF-<n>`. `RolaInna` keeps `OpisRoli` in `ksef.third_parties`. |
   | tax_representative | `PodmiotUpowazniony` with `RolaPU` 3 |
   | lines | `FaWiersz`: `NrWierszaFa` (1..n; the model id is written to `UU_ID` when it is not that number), `P_7` name, `P_8A` unit, `P_8B` quantity, `P_9A` net price, `P_10` line allowances (sum), `P_11` net amount, `P_12` rate, `Indeks` seller id, `GTIN` (scheme 0160), `PKWiU`/`CN`/`PKOB` classifications, `P_6A` line delivery date |
   | payment | `TerminPlatnosci/Termin` due date; `FormaPlatnosci` 1–7 ↔ UNCL 4461 (closed table, both directions); `RachunekBankowy{NrRB, SWIFT, NazwaBanku}`; `Skonto` from terms text only when given in `ksef` |
   | references | `WarunkiTransakcji/Zamowienia` purchase order, `Umowy` contract, `WZ` despatch advice |
   | preceding_invoices | `DaneFaKorygowanej{DataWystFaKorygowanej, NrFaKorygowanej}`, plus the KSeF number from `ksef.correction` |
   | notes | `DodatkowyOpis{Klucz, Wartosc}` (subject code → `Klucz`); seller `legal_info` → `Stopka/Informacje` |
   | type_code | `RodzajFaktury`: 380 ↔ VAT, 381/384 ↔ KOR, 386 ↔ ZAL; `ksef.kind` names ROZ, UPR, KOR_ZAL, KOR_ROZ and wins on write; the reader maps them to 380/381 and keeps the kind |

   `price.gross` is never written to `P_9B`: P_9B is the price including VAT, BT-148 is the price before discount.
   **Not carried** (`write.not_carried`, an error unless `allow_lossy`): buyer_reference, electronic_address, contact
   name, trading_name, tax_number, buyer legal_id, sales order, project, tender, receiving-advice and accounting
   references, invoiced objects, remittance reference (BT-83), card, mandate, payee (unless it is the factor), item
   description, buyer item id, origin country, attributes, line charges, line notes, line periods, attachments, rounding.
   **Routing**, an Info note only: specification_id and business_process.

2. **Addresses are composed, never split.** `AdresL1` = the address lines joined with `, `. `AdresL2` = `postcode city`,
   with the subdivision appended after `, ` when present. Each part has at most 512 characters (`write.value`). The
   reader puts `AdresL1` and `AdresL2` into `address.lines` and leaves city and postcode NULL. Splitting
   `00-001 Warszawa` would be a guess (ADR 0005 decision 4). The round-trip test excuses exactly these paths.

3. **VAT per rate bucket.** The writer groups `vat_breakdown` (computed as in ADR 0005 decision 4) into buckets:

   | Category, rate | Bucket | `P_12` |
   |---|---|---|
   | S 23 or 22 | `P_13_1`, `P_14_1` | `23`, `22` |
   | S 8 or 7 | `_2` | `8`, `7` |
   | S 5 | `_3` | `5` |
   | S 4 or 3 (taxi flat rate) | `_4` | `4`, `3` |
   | S, another rate, with `lines[].ksef.oss` (OSS procedure) | `_5` | `P_12_XII` |
   | Z 0 | `P_13_6_1` | `0 KR` |
   | K 0 | `P_13_6_2` | `0 WDT` |
   | G 0 | `P_13_6_3` | `0 EX` |
   | E (exemption reason → `P_19A`, or `ksef.annotations.exemption_basis_*`) | `P_13_7` | `zw` |
   | O | `P_13_8` | `np I` |
   | AE, buyer country PL | `P_13_10` | `oo` |
   | AE, buyer country not PL | `P_13_9` | `np II` |
   | E with VATEX-EU-D/F/I/J (margin scheme) | `P_13_11` and `PMarzy` | none |

   Any other combination (S 19, L, M, AE without a buyer country) is `write.code` with the table in the message. The
   reader reverses the table. For buckets 1, 2 and 4 the rate comes from the lines' `P_12`. Without lines (allowed
   for KOR and ZAL) bucket 1 reads as 23, 2 as 8 and 4 as 4, with the warning `map.ksef_rate`. When `KodWaluty` is not
   PLN, `P_14_xW` (the VAT in PLN per bucket) is required: from `ksef.vat_pln`, or computed as round(tax × `ksef.exchange_rate`, 2)
   per bucket. When `totals.tax_in_tax_currency` is given, the bucket sum must equal it (`write.total`). The reader
   fills `ksef.vat_pln` and sets `tax_currency` = PLN.

4. **FA(3)-only data in a nested `ksef` STRUCT (PO).** NULL for every other format. It is readable and writable, and
   gets a release note under ADR 0004 decision 2 (a new top-level column). Line data sits in `lines[].ksef` (a new
   nested field, allowed by ADR 0004) so that it cannot fall out of step with the lines.
   - `ksef`:
     - `kind`, `generated_at`, `system_info`, `issue_place` (P_1M);
     - `annotations {cash_accounting, self_billing, reverse_charge, split_payment, triangular, new_transport,
       margin_scheme, exemption_basis_act, exemption_basis_directive, exemption_basis_other}`;
     - `buyer_jst`, `buyer_vat_group`, `buyer_customer_number`, `buyer_id`, `seller_status`, `seller_eori`,
       `buyer_eori`;
     - `third_parties LIST<{index, role, role_text, share, customer_number}>`, aligned with `other_parties`;
     - `correction {reason, type, corrected LIST<{number, issue_date, ksef_number}>, period, total_before}`;
     - `advance {invoices LIST<{number, ksef_number}>, partial LIST<{date, amount, exchange_rate}>}`;
     - `payment {paid, paid_date, partial LIST<{amount, date, means}>, link, ipksef, factor_accounts LIST<…>,
       discount_terms, discount_amount}`;
     - `settlement {charges LIST<{amount, reason}>, deductions LIST<{amount, reason}>, to_pay, to_settle}`;
     - `exchange_rate`, `vat_pln LIST<{category, rate, tax}>`, `fiscal_receipt`, `related_parties`, `excise_refund`.
   - `lines[].ksef`: `{gtu, procedure, annex15, excise_amount, vat_amount, gross_price, gross_amount,
     exchange_rate, before_correction, oss}`.

   The flags `cash_accounting`, `self_billing`, `triangular`, `new_transport`, `buyer_jst` and `buyer_vat_group`
   default to "no" (`2`) when NULL. They mark exceptions, and an ordinary invoice has none. `reverse_charge` follows
   from bucket 10; the exemption and margin flags follow from decision 3. `split_payment` NULL is "no", except when a
   line has `annex15` and the gross total is at least 15 000 PLN: then it is `write.missing` (art. 106e ust. 1 pkt 18a).
   Everything else in FA(3) (`NoweSrodkiTransportu` details, `Transport`, `Zamowienie`, `Zalacznik`) is read into
   `raw` only. When given on write it is `write.not_carried`.

5. **Document-level allowances and charges become lines (PO).** FA(3) has no place for them (`Rozliczenie` lies
   outside the VAT base). Entry *k* of `allowances_charges` becomes the line after the last real line:
   - `NrWierszaFa` = n + k;
   - `P_7` = the reason, else the code's name from UNTDID 5189/7161, else `Rabat` (allowance) or `Obciążenie` (charge);
   - `P_8B` = 1 and `P_9A` = `P_11` = the amount, negative for an allowance;
   - `P_12` and the bucket from its `vat_category` and `vat_rate` (required, BR-32/BR-37; else `write.missing`).
   - A line-level `DodatkowyOpis` (`NrWiersza` = that line) with `Klucz` `erpl-edi:BG-20` or `erpl-edi:BG-21` and
     `Wartosc` `reason_code=…;base_amount=…;percent=…` keeps what the line cannot hold.
   - Each conversion is an Info diagnostic `write.converted` naming `allowances_charges[k]` and the line number.
     `check_invoice` lists it.

   Totals do not change: the converted lines move the amounts from `allowances`/`charges` into the line total, and the
   VAT buckets are the same. **Read-back:** our reader turns a line with that marker back into an allowance or charge
   (Info `map.converted`), so our own files round-trip exactly. Lines from other issuers stay lines, and are what every
   other FA(3) reader sees. A line allowance becomes `P_10` (the sum, with its reasons in a line-level
   `DodatkowyOpis`). A line charge is `write.not_carried`.

6. **What FA(3) requires is checked before writing** (as ADR 0005 decision 8):
   - mandatory elements;
   - the NIP checksum (weights 6 5 7 2 3 4 5 6 7) for every Podmiot, as KSeF checks;
   - dates between 2006-01-01 and 2050-01-01;
   - at most 10 000 lines and 100 third parties;
   - amounts with at most 2 decimals and prices with at most 8;
   - code lists (currency, country, `FormaPlatnosci`, GTU, procedure);
   - the file size: at most 1 000 000 bytes (`write.value`).

   Every written file is validated against the generated FA(3) tables (`write.schema`) and read back by the FA(3)
   reader under the path table (`write.internal` on a difference), as in ADR 0006 decision 17.

7. **XSD codegen learns the facets FA(3) uses.** `codegen/xsd_codegen.py` and `edi_xsd.cpp` change together, as
   `edi_xsd.hpp` requires.
   - **Patterns** (23 in FA(3)). The generator parses XSD regex into a small NFA program for the subset that occurs:
     classes, `\d`, ranges, `{m,n}`, `?*+`, groups, alternation. Anything else fails the build. The matcher runs in
     linear time with no recursion. `std::regex` is out because of its recursive, superlinear matching on hostile text.
   - **Ranges and digits:** `minInclusive`, `maxInclusive`, `minExclusive`, `totalDigits` and `fractionDigits` are
     compared exactly with `edi_decimal` and lexical dates.
   - **Other constructs:** one `union`, `whiteSpace`, and `xsd:import`/`xsd:include` resolved from a local directory
     (no http).
   - **Agreement test:** the FA(3) tables must agree with xmllint on the 13 samples, on our own samples, and on
     generated mutants (`test/data/xsd_mutants`).

8. **ZUGFeRD 1.0 through a dialect switch in the CII reader.** `MapCiiInvoice` takes a `CiiDialect`: the namespace
   URIs (rsm `urn:ferd:CrossIndustryDocument:invoice:1p0`, ram `…:12`, udt `…:15`) and a rename table read by `V`:

   | ZUGFeRD 1.0 element | CII D16B element |
   |---|---|
   | `CrossIndustryDocument` | `CrossIndustryInvoice` |
   | `SpecifiedExchangedDocumentContext` | `ExchangedDocumentContext` |
   | `HeaderExchangedDocument` | `ExchangedDocument` |
   | `SpecifiedSupplyChainTradeTransaction` | `SupplyChainTradeTransaction` |
   | `ApplicableSupplyChainTrade{Agreement,Delivery,Settlement}` | `ApplicableHeaderTrade*` |
   | `SpecifiedSupplyChainTrade{…}` | `SpecifiedLineTrade*` |
   | `SpecifiedTradeSettlementMonetarySummation` | `…Header…` / `…Line…MonetarySummation` |
   | `ApplicablePercent` | `RateApplicablePercent` |
   | line `SpecifiedTradeAccountingAccount` | `ReceivableSpecifiedTradeAccountingAccount` |
   | `ReferencedDocument/ID` | `IssuerAssignedID` |

   Other differences:
   - Reference `IssueDateTime` is ISO text (`2013-04-01T00:00:00`) instead of format 102; both are read.
   - `SpecifiedLogisticsServiceCharge` becomes a document charge.
   - `AdditionalReferencedDocument/TypeCode` uses UNTDID 1153 qualifiers: ON → purchase order, VN → sales order,
     others go to `raw` with `map.not_carried`.

   `specification_id` keeps the guideline id, and `profile` stays BASIC/COMFORT/EXTENDED. Validation stays NULL: no
   ZUGFeRD 1.0 schema with a clear licence is committed.

9. **Signatures: our own code, C++ and OpenSSL (PO).** `src/edi/edi_xades.{hpp,cpp}` (signing and verifying) and
   `edi_c14n.{hpp,cpp}`. OpenSSL 3.6 is already linked (telemetry); nothing new enters the build. Bergshamra (Rust,
   BSD-2) is the fallback, and only if the spike (decision 14) fails its gate.

10. **A byte-faithful parse of its own.** The shared `XmlDocument` drops whitespace-only text and comments, so it cannot
    feed C14N.
    - The signature code parses with pugixml (vendored) using full flags: comments, processing instructions and
      whitespace text kept; EOL and attribute normalisation and character references as XML 1.0 requires. DOCTYPE is
      still rejected, and the ParseContext limits apply.
    - Namespace scoping is computed by our code.
    - Input must be UTF-8. Anything else is `malformed`.
    - **Signing** splices the `ds:Signature` text before the root's end tag in the caller's bytes. Nothing else of the
      input changes.
    - **"Text as C14N sees it":** `xades_verify` returns `signed_xml`, the canonical bytes of the signed root without
      the signature. The guide tells callers to read values from it, never from the input. A comment inside signed text
      (`1111<!--x-->111111`) is intact (the spec removes comments for `URI=""`), and `signed_xml` shows `1111111111`.

11. **C14N scope (PO).** Exclusive C14N 1.0, with and without comments, over a whole document or the subtree of an
    element, minus the signature. That covers every reference the three shapes use. `InclusiveNamespaces PrefixList`
    is rejected: none of the shapes writes one. Inclusive C14N 1.0/1.1 is not implemented.

12. **Policy: an allow-list of three shapes; everything else is rejected by name (PO).**
    - **Structure:**
      - exactly one `ds:Signature`, a child of the document element;
      - `SignedInfo` canonicalised with exc-c14n (± comments);
      - exactly two `Reference`s:
        - `URI=""` with transforms [enveloped-signature, exc-c14n] (C# client and ours) or [XPath-Filter2 `subtract`
          with the literal `/descendant::ds:Signature`, exc-c14n] (DSS/Java client);
        - `URI="#<id>"` with `Type` `http://uri.etsi.org/01903#SignedProperties` and [exc-c14n].
    - **Algorithms:** digests SHA-256/384/512; signatures RSA PKCS#1 v1.5 and RSA-PSS (MGF1) with SHA-256/384/512,
      RSA at least 2048 bits; ECDSA P-256/384/521 with SHA-256/384/512, `SignatureValue` as R‖S of the curve's
      length.
    - **XAdES:** `QualifyingProperties/@Target` = `#` + the Signature Id. `SigningCertificate` (v1) or
      `SigningCertificateV2`: its digest must match the signer certificate in `KeyInfo/X509Data` (several certificates
      are allowed; the signer is the one that matches). When `IssuerSerial` is present, it must match too.
      `SigningTime` is returned.
    - **Rejected:**
      - every `Id` value that occurs twice anywhere;
      - external or other references (`external_reference`), Manifest, RetrievalMethod;
      - XSLT, XPath 1.0 and base64 transforms;
      - SHA-1, MD5 and SHA-3;
      - enveloping and detached signatures, more than one signature;
      - a `ds:Object` other than the qualifying properties.
    - **`reason` values:** `ok`, `malformed`, `no_signature`, `multiple_signatures`, `not_enveloped`, `duplicate_id`,
      `external_reference`, `reference_not_allowed`, `transform_not_allowed`, `c14n_not_allowed`,
      `algorithm_not_allowed: <uri>`, `key_too_small`, `signed_properties_missing`, `cert_digest_mismatch`,
      `digest_mismatch: <reference>`, `signature_mismatch`, `signer_mismatch`.
    - `intact` is true only with `ok`. `shape` is `csharp`, `dss` or `erpl`. NULL input gives NULL. Nothing is fetched,
      and no chain or revocation is checked.
    - **Our signer** writes the C# shape: enveloped-signature + exc-c14n, digest SHA-256 (SHA-384/512 for P-384/521, as
      the Java client does), RSA PKCS#1 v1.5 (option `rsa_padding 'pss'`), and `SigningTime` = the transaction start
      in UTC unless `signing_time` is given. ECDSA uses deterministic nonces (RFC 6979, OpenSSL `nonce-type`), so
      golden files are stable. Ids are `Signature` and `SignedProperties`; if the input already uses them, signing
      fails with `duplicate_id`.

13. **Keys only from DuckDB secrets.**
    - `TYPE ksef`, with either `private_key` + `certificate` (PEM, optionally an encrypted key + `password`) or
      `pkcs12` (a path read through DuckDB's FileSystem, or base64) + `password`.
    - `secret :=` names the secret; without it, the only `ksef` secret is used, and two of them is an error.
    - Key material is redacted in `duckdb_secrets()` and never appears in errors, diagnostics or telemetry: messages
      name the secret, never its values.
    - Buffers are cleared with `OPENSSL_cleanse`.
    - Before signing, the key must match the certificate and meet the sizes in decision 12.
    - A certificate that is expired at signing time gives a warning, not an error (KSeF decides).

14. **Spike gate.** First, a 2–3 day spike of decisions 10–12. It must reach 100 % on the vector set, with both
    oracles agreeing on every vector:
    - **Positive vectors:**
      - DSS-signed RSA and P-256;
      - C#-shape RSA and P-256 signed by xmlsec1;
      - P-384 and P-521;
      - our own signatures, verified by DSS 6.3 and xmlsec1.
    - **Attack mutants** (18):
      - tampered Nip, whitespace in Nip, tampered SigningTime and SignatureValue;
      - root wrapping;
      - an injected second ContextIdentifier;
      - an external reference;
      - the SignedProperties reference removed;
      - a comment in signed text (must stay intact);
      - a duplicate Id.
    - **Policy negatives:** SHA-1, MD5, XSLT and XPath transforms, RetrievalMethod, two signatures, a signature not a
      child of root, enveloping, PrefixList, a CertDigest mismatch, RSA-1024, P-192.
    - **C14N vectors:** the W3C exc-c14n examples.

    The spike also records:
    - our LoC;
    - the delta of the stripped loadable extension on linux_amd64;
    - CI builds on linux_amd64 (and musl), linux_arm64, osx_arm64 and windows_amd64 (MSVC);
    - one hour of libFuzzer on `xades_verify` locally, with no crash.

    If the gate fails, bergshamra is measured with the same harness and the PO decides again.

15. **Where the code is.**
    - No DuckDB: `edi_map_ksef.cpp`, `edi_write_ksef.cpp`, `edi_c14n.*`, `edi_xades.*` and the generated
      `edi_xsd_gen_ksef_fa3.cpp`.
    - `register_write.cpp`: the `ksef` format and its options (`generated_at`, `system_info`, `allow_lossy`).
    - `register_xades.cpp`: `xades_sign`, `xades_verify`, `ksef_auth_request` and the secret type.
    - `ksef_auth_request(challenge, context_type, context_value, subject_type := 'certificateSubject')` writes
      namespace `http://ksef.mf.gov.pl/auth/token/2.0`, as both official clients do. We do not use the 2.0 XSD: its IP
      patterns are not XSD regex. The 2.1 XSD compiles but is not needed for these four fields.

## Tests and oracles
- **Committed data:**
  - the FA(3) XSDs (MIT);
  - the 13 filled templates;
  - our own KOR, ZAL, foreign-currency (EUR with `P_14_xW`), reverse-charge and margin samples, written by hand from
    the MF brochure and validated by xmllint before commit (not by our writer).
- **Test keys:** `test/data/xades/` holds keys made only for tests (RSA-2048, P-256/384/521, self-signed, the
  password in the README), the positive vectors, and the 18 attack and policy mutants. A script regenerates them.
- **`make oracle`:**
  - EU DSS 6.3 (Maven, pinned by SHA-256 in `scripts/oracle_tools.sh`) verifies every signature we make and signs the
    DSS vectors;
  - xmlsec1 verifies the same;
  - xmllint with the FA(3) XSDs validates every written FA(3) file.

  None of these run at query time.
- **Stories (SQL):**
  - a KSeF download folder read: numbers, buckets and annotations checked by hand from the files;
  - the guide 05 billing view with Polish parties → `COPY (FORMAT ksef)` → read back;
  - an invoice with a 10 % discount allowance → a converted line plus `write.converted` → read back as the allowance;
  - a bad row (NIP checksum, S 19, a missing rate on an allowance, annex 15 over 15 000 PLN without split payment):
    nothing written, each problem named;
  - sign → verify → `intact`; then tamper with it in SQL (`replace`) → `digest_mismatch`.
- **Round trips:**
  - every FA(3) sample: read → write → read gives the same invoice, except the paths of decision 2;
  - the EN 16931 corpus → ksef → read: exactly the `not_carried` and converted paths differ;
  - ZUGFeRD 1.0: the 3 akretion files with hand-read values; the 21 ZUGFeRDv1 PDFs (fetched) read without error, or
    with a listed reason.
- **Hostile input** under `ulimit -v`: 10 000 lines, deep nesting in signatures, 1 MB attribute values, a billion-laughs
  attempt (DOCTYPE rejected), a 10 000-Reference SignedInfo (rejected at the count, before any digest), and the fuzz
  seeds from every vector.

## Docs
- Guide `08-ksef.md`: reading, the `ksef` struct, the VAT bucket table, the defaults of decision 4, allowance → line,
  checks before upload, and signing the auth request with a secret. It must say that "valid" means intact, and to read
  from `signed_xml`.
- `03-errors.md`: `write.converted`, `map.converted`, `map.ksef_rate`, and the `reason` values.
- README: the format table, and ZUGFeRD 1.0 marked as read.
- Skills: extend `erpl-edi-read-inbox` and `erpl-edi-write-invoices`, and add `erpl-edi-ksef` (signing).
- `examples/09_billing_to_ksef.sql`, CI-tested.
- A release note for the new `ksef` column.

## Risks
- **C14N bugs are signature-bypass bugs.** Mitigations: the narrow allow-list, two oracles, attack vectors, fuzzing,
  and the spike gate.
- **The allowance → line conversion is visible to the recipient's tax books.** Lines from our conversion are marked; a
  KSeF reviewer may still prefer `Rozliczenie`. The guide says so.
- **Defaults of "no" for Adnotacje flags can be wrong** for cash-accounting or self-billing issuers; the guide lists
  them first.
- **Thin official samples** (no KOR/ZAL). Our hand-written samples are checked by xmllint only, not by KSeF's semantic
  validation.
- **The schema and auth rules can change.** The XSD is pinned by hash, and the docs repo has been renamed once
  already (ksef-docs → ksef-api).
- **The pattern subset may not cover a future XSD revision.** The generator fails loudly, and the fix is in codegen.
- **Trust and OCSP stay with KSeF**, so users may read `intact` as "authorised". The field name and the guide counter
  this.
