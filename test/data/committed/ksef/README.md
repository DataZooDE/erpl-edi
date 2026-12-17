# KSeF FA(3): schemas and samples

Pinned in `test/data/MANIFEST.toml` (source `ksef`, SHA-256 per file; `scripts/fixtures.py verify` checks them).
All files are MIT, copyright Ministerstwo Finansów (`LICENSE.txt`, the same text in all three repositories).

| Path | Source |
|---|---|
| `schemy/FA/schemat_FA(3)_v1-0E.xsd`, `schemy/FA/bazowe/*.xsd` | [CIRFMF/ksef-api](https://github.com/CIRFMF/ksef-api) (formerly ksef-docs) at `5e35900ad2a5aff16fd82a6ed63b87a92c15f38a`, `faktury/schemy/FA/`; byte-identical to `crd.gov.pl/wzor/2025/06/25/13775/schemat.xsd` |
| `fa3/cs-*.xml` | FA(3) templates of [CIRFMF/ksef-client-csharp](https://github.com/CIRFMF/ksef-client-csharp) at `d4d9dc43a0521e4af3f73f02215937b8159fd538` (`<project>/Templates/`) |
| `fa3/java-*.xml` | FA(3) templates of [CIRFMF/ksef-client-java](https://github.com/CIRFMF/ksef-client-java) at `3abba21f4bd17410f0cb96c772afcd369abf5ef8` (`demo-web-app/src/*/resources/xml/invoices/sample/`) |
| `schemy/FA/catalog.xmlcat` | ours: maps the schema's absolute import to `bazowe/` for xmllint |

The samples are the 13 distinct FA(3) templates of both clients with their `#placeholders#` filled by test values
(`fill_ksef` in `scripts/fixtures.py`; `fixtures.py commit` re-derives them from the pinned templates). All 13
validate with libxml2:

    XML_CATALOG_FILES=test/data/committed/ksef/schemy/FA/catalog.xmlcat \
      xmllint --noout --nonet --schema 'test/data/committed/ksef/schemy/FA/schemat_FA(3)_v1-0E.xsd' test/data/committed/ksef/fa3/*.xml

`schemat_FA(3)_v1-0E.xsd` imports `StrukturyDanych_v10-0E.xsd` by an absolute `http://crd.gov.pl/...` location;
`codegen/xsd_codegen.py` maps it to `bazowe/` (LOCAL_SCHEMA_SETS) and never fetches it.
