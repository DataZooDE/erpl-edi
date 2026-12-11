# erpl_edi internal contracts

The seams every module meets at. Changing one is an integrator decision and needs a
note in this file. The plan and the reasons are in the research repo
(`2026-12-06-erpl-edi-extension/`).

## 1. Layers

| Layer | Where | Rules |
|---|---|---|
| Format core | `src/edi/` | No DuckDB headers. Bytes in (`ByteView`), structs out. Builds and tests standalone: `make core_tests` (Catch2, seconds). |
| DuckDB layer | `src/*.cpp` | VFS, globbing, vectors, types, settings, secrets, telemetry. One `register_<module>.cpp` per module; `src/erpl_edi_functions.cpp` is the hub (integrator only). |
| Rust modules | `rust/` (from P2) | One staticlib via corrosion, C ABI with paired create/free functions. |

## 2. Resources and cancellation (`edi_core.hpp`)

Every parser takes a `ParseContext` and charges its work: `CheckInput` (one document's
bytes), `ChargeDecoded` (decompressed bytes, total), `ChargeNodes` (XML elements and
attributes, PDF objects, EDI segments), `CheckDepth`, `CheckAttachments`, `CheckCancel`.
A hit throws `EdiError{kind=Limit, rule="limit.*"}`. Table *and* scalar functions use them.

Every limit, its value and whether SQL can change it:

| Rule | Limit | Value | Configurable |
|---|---|---|---|
| `limit.input_bytes` | one file's bytes | 16 MiB in SQL (core default 64 MiB) | `maximum_object_size` |
| `limit.decoded_bytes` | decompressed bytes per file (PDF streams) | 256 MiB | no |
| `limit.nodes` | XML elements + attributes + `xmlns`, PDF objects; pre-counted before the DOM | 5,000,000 | no |
| `limit.depth` | XML/PDF nesting; nested PDF object loads (`Get`) | 256; 32 for nested loads | no |
| `limit.namespaces` | namespace declarations in scope on one element chain | 256 (`kMaxNamespaceDecls`) | no |
| `limit.attachments` | PDF embedded files (filespecs with `/EF`) | 64 | no |
| `limit.work` | PDF bytes scanned (strings, names, comments, failed parses) | 64 MiB + 4 × input | no |
| `limit.memory` | an allocation failed while parsing (safety net) | — | DuckDB `memory_limit` |
| `limit.cancelled` | the query was interrupted; surfaces as DuckDB's interrupt, never a row | — | — |

Fixed caps that do not raise an error:
- XMP packets over 1 MiB are ignored (`pdf.too_large`, caught; the XMP fields stay empty).
- The PDF scan fallback gives up after 16 trailer/catalogue candidates that ran into EOF.
- A PDF attachment that fails to decode does not fail the document while another invoice
  candidate decodes (`pdf.attachment_skipped` warning). Its partial output is given back to the
  decoded budget, but only until one budget has been given back per document; after that, and
  once the budget is used up, further attachments fail without decoding.

Non-limit rules: `read.no_files`, `read.io`, `detect.unknown`, `detect.format_mismatch`, `xml.malformed`, `xml.doctype`,
`xml.namespace`, `xml.internal`, `pdf.malformed`, `pdf.encrypted`, `pdf.cycle`,
`pdf.unsupported_filter`, `pdf.absurd_size`, `document.unmapped`, `internal`; warnings
`map.not_yet`, `map.date`, `map.value`, `map.root`, `pdf.xmp_profile`, `pdf.attachment_skipped`,
`pdf.hybrid_override`,
`read.not_an_invoice`. The read-inbox skill explains each for users.

## 3. Documents and raw

- XML is parsed into an ordered, namespace-aware `XmlDocument` (`edi_xml.hpp`): the XML
  infoset (element order, namespaces, attributes, text). It is authoritative for
  mapping, validation, writing and signatures.
- `raw` is a grouped view of it (`edi_raw.hpp`), cast to VARIANT in SQL. Original bytes
  are kept only where signatures and byte round trips need them.
- DOCTYPE is refused. pugixml never expands entities beyond the five predefined ones.

## 4. Errors

`EdiError` carries a `Diagnostic` (kind, severity, location, rule, message). Messages
never contain document content beyond a location. The DuckDB layer names the file and
appends the issue link (`DATAZOO_GUARD`); with `ignore_errors` the error becomes a row.

## 5. Network

Only these open connections: the VFS (paths the user gave), telemetry (allowlisted
fields only: never exception text, SQL, paths, hashes or payloads), an LLM provider
(explicitly enabled per query, P5), model download (P7). The core never does.

## 6. Parallel work (subagent task specs)

- Streams touch only the files their spec lists; the integrator owns this file, the
  registration hub, `CMakeLists.txt`, `test/data/MANIFEST.toml`, the README and the
  plugin manifest.
- Red/green is proven: a `test:` commit whose test fails, then a `feat:` commit that
  makes it pass (`scripts/prove_red.sh <test-commit> <feat-commit>`).
- Expected values in tests come from the source documents, read by hand or by the
  independent oracle (`codegen/golden_xpath.py`), never from our own output.
