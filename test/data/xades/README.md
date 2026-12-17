# XAdES test vectors (ADR 0009 decision 16)

**The keys in `keys/` are throwaway test keys, generated for these tests only. They are not secret and must never be
trusted for anything.** The PKCS#12 password is `test`. All certificates are self-signed.

| Key | Made with | Used for |
|---|---|---|
| `rsa`, `ec` (P-256) | openssl, 2026-12-16 | the DSS, xmlsec1 and .NET vectors; our signer |
| `p384`, `p521` | openssl | DSS and xmlsec1 vectors; our signer |
| `rsa-b` | openssl | a certificate that does not match `CertDigest` |
| `rsa1024`, `p192` | openssl | `key_too_small`, `algorithm_not_allowed` |
| `rsa-legacy-rc2.p12` | `openssl pkcs12 -legacy` (RC2-40) | the key loader refuses legacy PKCS#12 encryption |

## Layout

- `positive/` signatures the profile accepts:
  - `dotnet-*.xml`: the KSeF C# client's `SignatureService` (copied into `dotnet-signer/` with its `Guard` helper inlined, MIT, CIRFMF
    ksef-client-csharp @d4d9dc43) run in `mcr.microsoft.com/dotnet/sdk:10.0@sha256:8e275ae1…46da`:

    ```sh
    docker run --rm -u $(id -u):$(id -g) -e HOME=/w/.home -e DOTNET_CLI_HOME=/w/.home -v $PWD:/w -w /w/dotnet-signer \
      mcr.microsoft.com/dotnet/sdk:10.0@sha256:8e275ae10c1e25bad09a33afd15ae38a96fb8c7b7183b3a158a35d58e4dd46da \
      sh -c 'dotnet build -c Release -o /tmp/b && dotnet /tmp/b/signer.dll /w/src/auth.xml /w/keys/rsa.p12 /w/out.xml'
    ```
  - `dss-*.xml`: EU DSS 6.3 with the KSeF Java client's parameters (XAdES-BASELINE-B, enveloped, XPath-Filter2);
  - `xmlsec-*.xml`: xmlsec1 1.3.13 from templates (`gen_vectors.py`; `xmlsec-rsa.xml`/`xmlsec-ec.xml` from
    `src/tmpl-*.xml`).
- `attacks/`: the attack mutants of decision 16 (tampered Nip, SigningTime, SignatureValue, whitespace, root wrapping,
  injected ContextIdentifier, external reference, removed SignedProperties reference, comment in signed text,
  duplicate Id).
- `policy/`: one vector per rule of decisions 13 and 14, from `gen_vectors.py` (xmlsec1-signed where a signature can
  be made, so the policy and not the cryptography rejects them; textual mutants otherwise).
- `tampered/`: files edited after signing, for the SQL stories (`erpl-rsa-other-nip.xml` is `ours/erpl-rsa.xml`
  with the Nip changed to 2222222222 by `sed`); not oracle vectors.
- `ours/`: signatures made by erpl_edi (`scripts/oracle_xades.sh` regenerates and checks them).
- `c14n/`: the W3C C14N 1.0 (section 3) and exc-c14n (section 2.2) examples with their canonical forms, DTD parts
  removed; checked with `xmllint --c14n/--exc-c14n` and lxml.
- `expected.tsv`: per vector `crypto_valid` (EU DSS 6.3 and xmlsec1 agree; `disputed` where they do not, which then
  does not count), `profile_accepted` and `reason` (assigned by hand from the ADR; the `source` column names the
  decision). Never taken from erpl_edi's output.
- `oracle/`: the raw oracle verdicts behind `crypto_valid`.

## Regenerating

```sh
python3 -I test/data/xades/gen_vectors.py                                       # policy/ and xmlsec positives
XADES_DSS_ORACLE=<dss-oracle dir> scripts/oracle_xades.sh build/inc/core_tests  # ours/ and both oracles
```
