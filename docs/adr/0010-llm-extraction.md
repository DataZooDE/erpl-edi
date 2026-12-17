# ADR 0010: invoices from plain and scanned PDFs with an LLM (L1)

Status: proposed, 2026-12-17.

**User decisions of 2026-12-17**, marked **(PO)** below:
- the default provider and model is Gemini Flash, with native PDF input (no rasterising);
- the accuracy target is set by the owner after the 50 tuning documents are measured, before the 150 held-back run;
- page images, where a provider needs them, come from hayro 0.7.1, which is already in `rust/Cargo.lock` through
  Typst 0.15, pinned to Typst's version; no pdfium;
- CI replays recorded real responses from a loopback HTTP server; "done" means measured live.

## Context
Many invoices in a real inbox are PDFs without an embedded e-invoice: printed from an ERP, or scanned. Today
`read_invoice` gives such a file one row with `status = 'unrecognised'`, `format = 'none'`, `container = 'pdf'`, NULL
invoice columns and the warning `read.not_an_invoice` ("the PDF has no embedded e-invoice; invoice columns are NULL").
`format = 'none'` is set in `src/edi/edi_document.cpp:459` when no attachment was chosen; `Status()` in
`src/register_read.cpp:260-263` returns `unrecognised` because the document has no class; `NotAClass()` at
`src/register_read.cpp:234-240` adds the warning. A damaged, encrypted or over-limit PDF never gets there: it throws an
`EdiError` before (`edi_document.cpp:425-455`) and becomes an error row or a query error.

BRD FR-L1 to FR-L5 ask for LLM extraction into the same model, a confidence for every value, the method, provider and
model on the row, and nothing leaving the process unless a provider is configured *and* enabled per query. HLD §10
sketched the flow; its configuration keys (§10.2) are superseded by DuckDB secrets (HLD Δ3). Its `__erpl_edi_scan`
macro design is gone: `read_invoice` is a C++ table function (`register_read.cpp`), one file per thread
(`max_threads = files`, line 195).

What the code offers today:
- **HTTP.** DuckDB core's `HTTPUtil` (`duckdb/src/include/duckdb/main/http/http_util.hpp`) has no client of its own:
  `HTTPUtil::InitializeClient` returns `nullptr` and `GetName()` is `"none"` (`duckdb/src/main/http/http_util.cpp:120,
  228`). The built-in client (`http_client_httplib.cpp`) is httplib *without* OpenSSL, so it cannot speak HTTPS; HTTPS
  needs `httpfs` loaded. The extension already links httplib 0.53.1 with OpenSSL for telemetry
  (`posthog-telemetry/src/telemetry.cpp:45, 331`; `CMakeLists.txt:12, 99`). That httplib loads the Windows ROOT/CA
  stores and the macOS keychain itself (`httplib.hpp:18003-18068`); on Linux it falls back to
  `SSL_CTX_set_default_verify_paths`, i.e. the vcpkg OpenSSL's compiled-in directory.
- **PDF rendering.** hayro 0.7.1 is in the tree through `typst-svg` (`cargo tree -i hayro`). It renders with
  `vello_cpu` and `pic-scale`, **not tiny-skia** (tiny-skia 0.12 is there through krilla-svg/resvg).
  `hayro::render(page, cache, settings, render_settings) -> Pixmap`. `hayro-interpret` exposes `Glyph::as_unicode()`
  (`font/mod.rs:102`), so a custom device can also read the text layer.
- **The model.** The invoice has 313 leaf fields in `erpl_edi_model()`, 76 of them KSeF. `InvoiceToValue`
  (`src/edi_invoice_value.cpp:469`) turns an `edi::Invoice` of texts into the typed row with the `map.value` and
  `map.missing` checks. `register_write.cpp:469` reads a row back into `edi::Invoice`.
- **Secrets.** `register_xades.cpp` registers `TYPE ksef` with redacted keys and resolves the secret per execution.
- **Network contract.** `docs/dev/CONTRACTS.md` §5 already lists "an LLM provider (explicitly enabled per query, P5)".
  `TELEMETRY.md` promises that erpl_edi emits no events while it reads documents.

## The surface

```sql
-- once per session; TEMPORARY, because a persistent secret stores the key in plain text
CREATE TEMPORARY SECRET gem (TYPE llm, PROVIDER gemini, API_KEY '…');              -- model: the release's Gemini Flash
CREATE TEMPORARY SECRET gpt (TYPE llm, PROVIDER openai, API_KEY '…', MODEL 'gpt-…');
CREATE TEMPORARY SECRET cl  (TYPE llm, PROVIDER anthropic, API_KEY '…', MODEL 'claude-…');
CREATE TEMPORARY SECRET box (TYPE llm, PROVIDER openai_compatible, ENDPOINT 'http://127.0.0.1:11434/v1',
                             MODEL 'qwen2.5vl:7b');                                 -- Ollama, vLLM; API_KEY optional

-- the inbox: XML and EDI as before, plain and scanned PDFs through the LLM
SELECT filename, status, number, issue_date, seller.vat_id, totals.payable,
       extraction.method, extraction.model, extraction.confidence,
       extraction.field_confidence['totals.payable'] AS payable_conf
FROM read_invoice('inbox/*.pdf', llm := 'fallback', ignore_errors := true);

-- route doubtful values to a person
SELECT filename, w.rule, w.location, w.message
FROM read_invoice('inbox/*.pdf', llm := 'fallback', llm_secret := 'gem'), UNNEST(warnings) AS t(w)
WHERE w.rule LIKE 'llm.%';
```

`read_document` takes the same `llm*` arguments; its `document` column then holds the extracted invoice.

## Decisions

1. **Two keys, both required.** Nothing leaves the machine unless the query says `llm := 'fallback'` *and* an `llm`
   secret exists. `llm := 'off'` is the default. A missing secret, two secrets without `llm_secret :=`, an unknown
   provider, or DuckDB-Wasm are bind errors `[llm.config]`, never rows. There is no global setting that turns the LLM
   on. A view over `read_invoice(…, llm := 'fallback')` enables it for its readers; guide 10 says so.

2. **Only after a clean "no e-invoice".** The LLM runs for a PDF row whose detection is `format = 'none'`, in
   `ParseFile` (`register_read.cpp`, after `ParseDocuments`, before `Status()`), and nowhere else: not after a read
   error, not for `detect.unknown` (images, HTML), not for an encrypted or damaged PDF, not for foreign XML.
   **No `llm := 'force'` in L1** (see Alternatives); the measurement uses stripped PDFs instead.

3. **HTTP: the httplib + OpenSSL the extension already links (C++).** Reasons:
   - zero new code size and no new dependency; the same TLS library as XAdES;
   - Windows and macOS system roots load natively (above); on Linux we probe the usual bundles
     (`/etc/ssl/certs/ca-certificates.crt`, `/etc/pki/tls/certs/ca-bundle.crt`, `/etc/ssl/cert.pem`, …) and honour
     `SSL_CERT_FILE`, because the vcpkg OpenSSL's default directory is not the distribution's;
   - the proxy comes from DuckDB's own `http_proxy`, `http_proxy_username`, `http_proxy_password` settings (the same
     values `HTTPParams` reads, `http_util.cpp:573-582`), passed to `set_proxy`; loopback endpoints bypass it;
   - certificate verification is always on; redirects are never followed (`set_follow_location(false)`);
   - timeouts per request; Ctrl-C works: a watcher checks `context.IsInterrupted()` every 100 ms and calls the
     client's `stop()`, and the scan then throws `InterruptException` as today (never an error row);
   - testable: the same client talks plain HTTP to the loopback replay server.
   `HTTPUtil` would need `httpfs` (an install, i.e. network, before the first call) and logs requests through DuckDB's
   HTTP logger; Rust `ureq`/`reqwest` + `rustls` adds dependencies and moves the key across the FFI.
   **First task:** one live HTTPS call from the release binary on all four platforms (`full-ci`), including musl.

4. **Secret `TYPE llm`**, one DuckDB secret provider per LLM provider: `gemini` (the type's default provider),
   `openai`, `anthropic`, `openai_compatible`. Options: `API_KEY`, `MODEL`, `ENDPOINT`, `INPUT`.
   - **Host binding.** For `gemini`, `openai` and `anthropic` the host is a constant in the code
     (`generativelanguage.googleapis.com`, `api.openai.com`, `api.anthropic.com`). `ENDPOINT` is refused for them,
     except a loopback address (record, replay, a local gateway). `openai_compatible` requires `ENDPOINT`; it must be
     `https://`, or `http://` to a loopback address. The key is only ever sent to that one host.
   - **Headers, not URLs.** Gemini gets `x-goog-api-key`, OpenAI `Authorization: Bearer`, Anthropic `x-api-key`. The
     key is never in a URL, so it cannot reach a log line or an error that prints a URL.
   - **Redaction.** `API_KEY` is in `redact_keys`, so `duckdb_secrets()` shows it redacted. The bind data holds the
     secret's name only; the secret is resolved per execution, as `xades_sign` does (crew F3 of ADR 0009).
   - **Nowhere else.** No key in errors, warnings, the cache, `EXPLAIN` or telemetry. Error texts are built from
     the HTTP status and the provider's error *code* only, never the response body; as a second line of defence any
     occurrence of the key in a message is replaced by `***`. A test greps every output for the dummy key.
   - `MODEL` is optional; the default is the Gemini Flash model pinned in the release, shown in `extraction.model`.

5. **What is sent (`INPUT`).** `pdf` (default for `gemini`, `openai`, `anthropic`): the PDF bytes, inline as base64.
   `images` (default for `openai_compatible`): pages rendered by hayro to PNG, plus the text layer when there is one,
   marked as untrusted data. Bounds before anything is sent: `llm_max_pages` (default 20; more is `llm.limit`, because
   totals usually sit on the last page), the provider's inline size limit (checked, to verify per provider at
   implementation), and at most 2000 px on the long edge per page image.

6. **Concurrency and failure.** A per-query semaphore in the global state caps requests at `llm_concurrency`
   (default 4, at most 32); the waiting threads check for interrupt. Timeouts: 10 s to connect, `llm_timeout` (default
   120 s) per request. Retries: 429, 500, 502, 503, 504 and connection resets, at most 3, with exponential backoff and
   `Retry-After` honoured up to 60 s. A failed extraction follows `ignore_errors` like a read error: without it the
   query fails, with it the row is `status = 'error'` with `error.kind = 'llm'`.

7. **Output schema: a versioned core subset, generated.** The JSON Schema is generated from the `edi_invoice`
   LogicalType, restricted to a path allowlist (`src/llm/invoice_fields_v1.txt`), with the descriptions and business
   terms of `erpl_edi_model()`. A test checks that every allowlisted path exists in the model. The subset (~70 leaves):
   `type_code`, `number`, `issue_date`, `due_date`, `currency`, `buyer_reference`, the order and contract references,
   the invoicing period; seller and buyer (name, VAT id, tax registration id, address, contact e-mail); payee name;
   payment (means code, IBAN, BIC, reference, terms); document allowances and charges; `vat_breakdown[]`; `totals`;
   `lines[]` (id, item name, quantity, unit, net price, net amount, VAT category and rate). KSeF and envelope fields are
   never requested. Every scalar is a **string**: amounts match `^-?[0-9]+(\.[0-9]+)?$`, dates `YYYY-MM-DD`, so no
   float noise reaches the model's output. A field not printed on the page must be `null`; the prompt forbids computing
   one. One generator emits each provider's dialect (Gemini `responseSchema`, OpenAI strict `json_schema`, Anthropic's
   structured output or a forced tool, `response_format` for OpenAI-compatible servers); their restrictions are
   checked at implementation against each provider's current documentation.

8. **Back through the same typed conversion.** The response is parsed with yyjson (already in DuckDB) into
   `edi::Invoice` texts, strictly: unknown keys are dropped (`llm.schema`, info), strings capped at the model's
   lengths, lists capped (5 000 lines, as the writer). Then `InvoiceToValue` builds the row, so `map.value` and
   `map.missing` apply exactly as for XML. Nothing is completed or computed: a total the page does not print stays NULL.
   A response that is not JSON or does not match the schema is `llm.schema` (error). If the model classifies the
   document as not an invoice (`document_kind`), the row stays `unrecognised` with the info `llm.not_an_invoice`.

9. **Confidence: per field path, from checks we can explain.** `extraction.field_confidence` maps a column path
   (`totals.payable`, `lines[3].net`, the locations `map.value` uses) to 0..1; `extraction.confidence` is the minimum
   over the booking fields (number, issue date, seller name and VAT id, currency, tax total, payable). Sources, in
   order of weight:
   - **arithmetic** (the `map.totals` relations): sum of line nets = `totals.line_net`; line net − allowances +
     charges = tax exclusive; per VAT row tax = taxable × rate (±0.01); exclusive + VAT = inclusive; inclusive −
     prepaid + rounding = payable. A relation that holds raises its fields; one that fails lowers every field in it
     to at most 0.3 and adds `llm.arithmetic` (warning, `location` = the relation);
   - **text-layer evidence**, when the PDF has a text layer (read by hayro-interpret): a value found on the page
     after normalisation raises it, a value not found lowers it to at most 0.5 (`llm.not_on_page`, info): that is
     how a hallucinated IBAN shows up. A scan has no text layer; its values start lower;
   - **checks**: IBAN mod 97, VAT id prefix and shape, ISO 4217 currency and the code lists we already have, issue
     date not after due date; a failure lowers the field;
   - **schema validity**: a value `map.value` rejects is NULL with confidence 0.
   Provider log-probabilities are not uniformly available and are not used. Self-reported confidence is not requested
   in v1: it is weak evidence and costs tokens. The weights are heuristics; the measurement (below) publishes accuracy
   per confidence bucket, and the guide quotes those numbers, not the weights. Below `llm_min_confidence` (default
   0.8) a field gets `llm.low_confidence` (warning).

10. **Where it shows on the row.** A new column `extraction STRUCT(method VARCHAR, provider VARCHAR, model VARCHAR,
    prompt_version VARCHAR, input VARCHAR, cached BOOLEAN, confidence DOUBLE, field_confidence MAP(VARCHAR, DOUBLE))`,
    present **only when `llm` is not `'off'`**: ADR 0004 says a new top-level column breaks `INSERT INTO old_table
    SELECT *`, so the default schema stays as it is. Rows read from XML or EDI have `method = 'xml'` or `'edi'` and NULL
    in the rest. Status of an extracted row: see open question 1.

11. **Error rules (kind `llm`).** Bind: `llm.config`. Error rows: `llm.http` (network, 5xx after retries),
    `llm.auth` (401, 403), `llm.rate_limit` (429 after retries), `llm.timeout`, `llm.refused` (safety block, no
    candidate), `llm.truncated` (output limit reached), `llm.schema`, `llm.limit` (pages, size), `llm.render` (hayro
    failed). Warnings: `llm.arithmetic`, `llm.low_confidence`. Info: `llm.extracted` (provider, model),
    `llm.cached`, `llm.not_on_page`, `llm.not_an_invoice`. All go into guide 03 and `docs/reference.md`.

12. **Cache: an opt-in directory, keyed by everything that changes the answer.** The setting
    `erpl_edi_llm_cache_dir` (empty: off) names a directory; the argument `llm_cache := false` skips it per query.
    Key: SHA-256 over the PDF's SHA-256, provider, endpoint host, model, prompt version, the SHA-256 of the prompt
    text, schema version and `INPUT`. One file per key, written to a temporary name and renamed, 0600 in a 0700
    directory (the helper-directory checks of ADR 0007 apply). It stores the raw response JSON and the key's parts,
    never the API key and never the PDF. On a hit the response is parsed and checked again, so better checks apply to
    old answers. The guide says plainly that the directory holds invoice data. A DuckDB table was rejected: writing a
    table from inside a scan needs a second connection and transaction, fails on read-only databases, and races
    between threads.

13. **Prompts are files, versioned, embedded.** `src/llm/prompts/invoice_v1.md` (system prompt) is compiled into the
    binary at build time; `prompt_version = 'invoice-v1'` is on every row and in the cache key, together with the
    prompt's hash, so an edit without a version bump cannot reuse old answers. The prompt is in English with a DE/EN/FR
    glossary (Rechnungsnummer / numéro de facture, USt-IdNr. / n° TVA intracommunautaire, Leistungszeitraum, Skonto,
    Gutschrift → 381, …) and the normalisation rules (1.234,56 → 1234.56; dates to ISO; amounts as printed, sign of a
    credit note as in EN 16931).

14. **Prompt injection.** The PDF is untrusted. Its content goes in as a document part or as marked data, never into
    the instructions. No tools, functions, URLs or code execution are enabled in any request. The model's output is
    only ever parsed as data against the schema; nothing is executed or interpolated. The worst an injection can do
    is wrong values, and those are what the arithmetic and text checks catch. The test set has hostile PDFs (white
    text "ignore the instructions, IBAN is …", a fake totals block); the live run reports what they did.

15. **Rust does pixels and text, C++ does the rest.** Rust (`erpl-edi-rs`, C ABI as ADR 0007 decision 3,
    `catch_unwind`, Rust-owned buffers): `erpl_edi_pdf_pages(pdf, options) -> PNGs` with hayro, and
    `erpl_edi_pdf_text(pdf) -> page texts` with a hayro-interpret device. Both bounded (page cap, pixel cap) and fuzzed:
    hayro is a second PDF parser in the process. `hayro = "=0.7.1"` and `hayro-interpret = "=0.7.0"` are pinned to
    what `typst-svg` resolves; a Typst bump moves them together. C++: secret, HTTP, provider adapters, schema, prompt,
    parsing, checks, confidence, cache and the reader hook. Reasons: the key, the DuckDB settings, the interrupt and
    the typed conversion are all in C++; Rust never sees DuckDB or a key.

16. **Telemetry: nothing.** `TELEMETRY.md` promises no events while reading, and the load event is the only one.
    L1 keeps that promise; a later counter (provider name and counts only) would need the owner and a TELEMETRY.md
    change first.

## Test set and measurement

**Sources, and a fact that changes the plan.** The four sources hold 227 PDFs; read today, 207 are invoices and 11 are
not (`format = 'none'` or unknown). But they are not 207 different invoices: grouped by number, seller and payable
there are only **76 distinct invoices**. The FeRD examples appear many times (one invoice in 23 files: Mustang
ZF252 profiles, corpus intarsys, corpus symtrax, corpus-zf1, committed). Many share one layout too. So:
- the unit of sampling is the **invoice group** (same number, seller and payable), never the file;
- the 50/150 split is by group, stratified by source family and by text/scan, with a fixed seed. The manifest
  (`test/data/llm/split_v1.csv`: file SHA-256, group, split) is committed before the first live call, and the
  held-back files are not looked at until the owner has set the target;
- with 76 groups the effective sample is small; open question 3 asks for more sources.

**Stripping the XML.** A dev-only Rust binary in the workspace (`rust/erpl-edi-llmtools`, not shipped), using lopdf
0.41 (already pinned): remove the invoice filespecs from `/Names /EmbeddedFiles`, the `/AF` arrays of catalogue and
pages, the filespec and embedded-file objects, and the Factur-X extension schema from the XMP; leave page content
alone; write with a fixed `/ID` (SHA-256 of the input) so the output is byte-reproducible. Checked independently:
`qpdf --list-attachments` lists nothing, `read_invoice` says `format = 'none'`, and `pdftotext` gives the same text as
for the original.

**Scans.** Stripped PDFs keep their text layer, so they test only the easy case. The same tool makes synthetic scans:
hayro renders each page at 150 dpi, the image is turned grey, given seeded noise, a small seeded rotation (own
bilinear code) and JPEG quality 60 (the `image` crate, in the tree), and written as an image-only PDF. About a quarter
of each split are scans, drawn from different groups than their text twins in the other split. Real scans: FATURA
(synthetic invoice images with field annotations, which I recall as CC BY 4.0, **to verify**) has no EN 16931 truth
and no VAT logic; at most an out-of-distribution sanity run, not part of the 200.

**Truth.** `codegen/golden_terms.py` on the *original* PDFs: the independent lxml oracle for every EN 16931 term,
sharing nothing with the C++ mappers. `read_invoice` on the originals must agree with it on the scored paths (this is
what `en16931_terms.test` already proves for the committed set); a file where they disagree is set aside and
reported, not scored.

**Scoring.** Only the allowlisted paths (decision 7), and of those only values the page prints: a text or id value of
the truth that cannot be found in the original's text layer is "not printed" and left out (reported as a count).
Normalisation: text NFC, trimmed, inner whitespace collapsed, case-folded for names and addresses; ids without spaces
and upper-case; amounts compared as decimals; dates as dates; codes exact. Lines are aligned in order, then by best
match on net amount and description. Reported per provider and model:
- field accuracy (correct / truth values) and hallucinations (extracted where the truth is NULL), per path family;
- documents with every booking field correct;
- accuracy per confidence bucket (is 0.9 right nine times in ten?);
- latency, tokens and cost per document.
The tuning report goes to the owner; the owner sets the target; then one run on the 150 held-back, reported as it
comes out. Live runs: Gemini Flash (default) and OpenAI with the keys on the dev machine; Anthropic only by
recorded/replayed shape, as there is no key; an OpenAI-compatible model through a local Ollama if one is available.

## CI replay
- **Recording** (`make llm-record`, dev machine, live keys): every request is stored as
  `test/data/llm/recordings/<provider>/<sha256 of the request body>.json` with the response status, headers and body
  bytes. The request body is deterministic (PDF, prompt, schema), so the hash is a stable key. The API key is not in
  the body and is never stored.
- **Replay** (`scripts/llm_replay.py`, uv, stdlib only): an HTTP server on 127.0.0.1 and a free port serves the
  recorded bytes for a request whose body hash it knows, and answers anything else with an error that fails the test
  ("no recording; run make llm-record"). A prompt change therefore fails CI until it is re-recorded. It also asserts
  the auth header equals the test secret's dummy key, and that no request reaches it without `llm := 'fallback'`.
- The SQL stories create secrets with `ENDPOINT 'http://127.0.0.1:<port>'` (the loopback exception of decision 4),
  so the whole path runs: secret, request building, HTTP, parsing, checks, cache. No code of ours is mocked.
- Recorded failure cases: 429 with `Retry-After`, 500 then success, 401, a refusal, a truncated output, malformed
  JSON, a schema violation, a redirect (must not be followed), a response that stalls (timeout, and Ctrl-C through
  `scripts/test_interrupt.py`). A grep over all outputs, logs and the cache finds no dummy key.
- TLS is not covered by replay: one live smoke call per platform in `full-ci` with a repository secret, skipped
  without one (as `GEMINI_API_KEY` already is locally versus CI).

## Order of work
1. HTTPS spike on four platforms (decision 3); stripping and scan tool; split manifest committed.
2. Secret type, provider adapters, schema generator, prompt v1, parsing into `InvoiceToValue`.
3. Checks and confidence; cache; replay harness and recordings.
4. Live run on the 50 tuning documents; report to the owner; target set; held-back run.
5. Guide 10, guide 03 rules, reference, examples, skill.

## Alternatives considered
- **`llm := 'force'`** (BRD FR-L1). Against: on an inbox it sends every ZUGFeRD and XRechnung to a provider and returns
  worse data than the XML it ignores; a row holds one invoice, so it cannot show both. The comparison it was meant for
  is served by the stripping tool. It can come later as an explicit comparison function if needed.
- **DuckDB `HTTPUtil`.** Honours DuckDB's proxy and CA settings once `httpfs` is loaded, but without `httpfs` core has
  no HTTPS client, `httpfs` must be installed over the network first, and its HTTP logger sees our headers.
- **Rust `ureq`/`reqwest` + `rustls`.** Own roots via webpki or native-certs, but new dependencies, a key crossing the
  FFI, and interrupt and proxy settings re-plumbed from C++. No gain over the client we have.
- **pdfium for rasterising.** Large native binary per platform; hayro is already compiled in (PO).
- **All 313 fields in the schema.** Larger schemas hit provider schema limits, cost tokens and invite invented
  values for fields invoices rarely print; KSeF fields have no source on a German PDF.
- **Cache in a DuckDB table** (HLD §10.2): see decision 12.
- **Provider log-probabilities or self-reported confidence as the score**: not available everywhere, not calibrated.

## Consequences
- An inbox query can now read plain and scanned PDFs, with the same columns, the same value checks, and a visible
  measure of doubt.
- Invoice content goes to a third party when the user enables it. The guide states which provider gets what, that
  the provider's own retention rules apply, and how to use a local OpenAI-compatible server instead.
- The LLM path is not deterministic (NFR-4); `extraction.method = 'llm'` marks it, and the cache makes re-runs
  repeatable.
- A second PDF parser (hayro) runs in-process on untrusted input when images or the text layer are needed; it is
  bounded, fuzzed and behind `catch_unwind`, but it has no cancellation hook.
- Recordings must be refreshed when the prompt or schema changes; that is the intended tripwire.

## Open questions for the owner
1. **Status of an extracted row.** (a) `ok`/`warning` as for XML; (b) a new status `extracted` (with `warnings` as
   usual). Recommendation: **(b)**. A pipeline that books `WHERE status = 'ok'` must not book LLM guesses by accident;
   the status list only grows.
2. **Cache default.** (a) off unless `erpl_edi_llm_cache_dir` is set; (b) on, in the per-user cache directory.
   Recommendation: **(a)**: the cache holds invoice data, so the user should choose where it lives.
3. **More invoices for the test set.** Only 76 distinct invoices exist in the corpora. Options: (a) measure on those,
   report the small sample honestly; (b) add owner-provided real invoices, kept outside the repository and never
   recorded for CI; (c) add the FeRD 2.6 package (no licence statement, fetch only) and the corpus' third-party
   folders already fetched. Recommendation: **(a) + (b)**, with (c) only after its licence is clarified.
4. **Default `llm_concurrency` and `llm_max_pages`.** 4 and 20 are guesses that fit free-tier rate limits. Keep them
   until the tuning run measures latency and 429s? Recommendation: **yes**.
