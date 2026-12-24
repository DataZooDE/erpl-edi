# ADR 0010: invoices from plain and scanned PDFs with an LLM (L1)

Status: accepted, 2026-12-17 (owner decisions on test set, helper, providers, status and cache). Revised after the design crew (run 20261217_095406, findings F1–F18, all four members
REQUEST_CHANGES); every finding is addressed below, the crew's resolutions of its disagreements are adopted, and the
owner's decisions of the same day are marked **(PO)**:
- measured and accepted 2026-12-18 on the owner's invoices (booking fields: 96.4 %, with the 0 % tax rule
  `llm.derived` 97.3 %; 99.2 % of values rated 0.9 or higher right; no hallucinations); out of preview by the owner's
  decision the same day (docs/dev/llm-pilot-v2.md);
- default provider and model Gemini (`gemini-4-hydrogen` since 2026-12-18, first `gemini-3.8-flash`), native PDF input;
- page images and the text layer from hayro 0.7.1 (already in `rust/Cargo.lock` through Typst 0.15, pinned to Typst's
  version; no pdfium), run in the **existing guarded helper process** of ADR 0007 from the start;
- CI replays real responses from a loopback server; "done" means measured live;
- done = **Gemini and OpenAI**, both measured live; Anthropic and OpenAI-compatible servers are deferred;
- an LLM row always has `status = 'extracted'`; **no cache in L1**;
- the existing 76 invoice groups are a **pilot**; acceptance runs on real invoices the owner supplies, kept outside the
  repository, never recorded, sent only to the provider the owner approves. The target is set after the pilot.

## Context
A PDF without an embedded e-invoice reads today as one row with `status = 'unrecognised'`, `format = 'none'`,
`container = 'pdf'`, NULL invoice columns and the warning `read.not_an_invoice`: `format = 'none'` is set in
`src/edi/edi_document.cpp:459`, `Status()` (`src/register_read.cpp:260-272`) returns `unrecognised` for an empty
`document_class`, and `NotAClass()` (`:234-240`) adds the warning. A damaged, encrypted or over-limit PDF throws an
`EdiError` before that (`edi_document.cpp:425-455`). BRD FR-L1–L5 ask for LLM extraction into the same model, a
confidence for every value, method, provider and model on the row, and no content leaving the process unless a
provider is configured *and* enabled per query. HLD §10's configuration keys are superseded by secrets (HLD Δ3); its
`__erpl_edi_scan` macro no longer exists: `read_invoice` is a C++ table function with `max_threads = files` (`:195`).

What the code offers:
- **HTTP.** Core `HTTPUtil` has no HTTPS client without `httpfs` (`InitializeClient` returns `nullptr`,
  `http_util.cpp:120, 228`; the built-in httplib has no OpenSSL). The extension already links httplib 0.53.1 with
  OpenSSL for telemetry (`posthog-telemetry/src/telemetry.cpp:45, 331`). It loads the Windows ROOT/CA stores and the
  macOS keychain itself (`httplib.hpp:18003-18068`); on Linux it uses vcpkg OpenSSL's compiled-in directory.
- **hayro** 0.7.1 comes in through `typst-svg`, renders with `vello_cpu` and `pic-scale` (not tiny-skia, which is in the
  tree through krilla-svg/resvg), and `hayro-interpret` exposes `Glyph::as_unicode()` for the text layer.
- **The guarded helper** (`rust/erpl-edi-render-helper`, `rust/erpl-edi-rs/src/helper.rs`): a separate process with
  RLIMIT_AS 1 GiB (not on macOS), RLIMIT_CPU 10 s, RLIMIT_STACK, RLIMIT_FSIZE, RLIMIT_NOFILE 16 or a Windows Job
  Object, a 15 s wall kill, at most `MAX_HELPERS = 4` at once, installed in `erpl_edi_helper_dir` and hashed before
  every start. Its wait loop does not poll for interrupt today.
- **The model.** 313 leaf fields (76 KSeF). `InvoiceToValue` (`src/edi_invoice_value.cpp:469`) applies `map.value` and
  `map.missing`; locations use 1-based indexes (`lines[3].net`, `Idx`, `:219`). The invoice's paths, terms and
  descriptions are in `src/edi_model_catalog.cpp`; its SQL type is hand-written in `edi_types.cpp` (the `edi_fields`
  registry covers the shared sub-types and the other classes, not the invoice header). A totals checker exists for EDI
  under `map.totals` / `map.totals_unchecked` (`src/edi/edi_map_edi.cpp:225-280`).
- **Contracts.** `CONTRACTS.md` §5 already lists "an LLM provider (explicitly enabled per query, P5)"; §4 fixes the
  status order. `TELEMETRY.md` promises no events while reading.

## The surface

```sql
CREATE TEMPORARY SECRET gem (TYPE datazoo_ai, SERVICE 'gemini', API_KEY '…');     -- model: the release's default Gemini model
CREATE TEMPORARY SECRET gpt (TYPE datazoo_ai, SERVICE 'openai', API_KEY '…');     -- llm_model := 'gpt-…' per query

SELECT filename, status, number, issue_date, seller.vat_id, totals.payable,
       extraction.provider, extraction.model, extraction.confidence,
       extraction.field_confidence['totals.payable'] AS payable_conf
FROM read_invoice('inbox/*.pdf', llm := 'fallback', ignore_errors := true);      -- ignore_errors: guide 10 advises it

SELECT filename, w.rule, w.location, w.message                                    -- doubtful values to a person
FROM read_invoice('inbox/*.pdf', llm := 'fallback', llm_secret := 'gpt', llm_input := 'images',
                  ignore_errors := true), UNNEST(warnings) AS t(w)
WHERE status = 'extracted' AND w.severity <> 'info';
```

Arguments (only `read_invoice` and `read_document`; every other reader rejects them with `[read.option]`):
`llm` (`'off'` default, `'fallback'`), `llm_secret`, `llm_model` (default: the release's model of the provider),
`llm_input` (`'pdf'` default, `'images'`), `llm_concurrency`
(default 4, at most 32), `llm_timeout` (default 300 s per file), `llm_max_pages` (default 20), `llm_min_confidence`
(default 0.8).

## The extracted row (F1)

| Column | Value on an LLM row |
|---|---|
| `format`, `container` | `'none'`, `'pdf'` (unchanged: the file has no e-invoice) |
| `syntax`, `version`, `profile`, `specification_id` | NULL |
| `class` (`read_document`), internal `document_class` | `'invoice'`, so `FindClassSpec` picks the invoice spec |
| `status` | always `'extracted'`, whatever the warnings and confidence |
| invoice columns | from the response through `InvoiceToValue`; `map.value`, `map.missing` as for XML |
| `warnings` | `map.value`, `map.missing`, `map.totals`, `map.totals_unchecked`, the `llm.*` warnings and infos |
| `extraction` | filled (decision 9); NULL on every non-LLM row |
| `error` | NULL; a failed extraction is an error row (`kind = 'llm'`) under `ignore_errors` |

Status order (CONTRACTS §4) becomes: `error` → `unrecognised` → `not_a_<class>` → `unmapped` → **`extracted`** →
`warning` → `ok`. If the model says the document is no invoice (`document_kind`), the row stays `unrecognised` with
`read.not_an_invoice` and the info `llm.not_an_invoice`. `format :=` other than `'auto'` together with
`llm := 'fallback'` is the bind error `[llm.config]` (`format := 'zugferd'` asserts an embedded invoice).
A test checks that `WHERE status = 'ok'` over a mixed inbox returns no LLM row.

## Decisions

1. **Two keys, both required.** Nothing leaves the machine unless the query says `llm := 'fallback'` *and* a `datazoo_ai`
   secret for the service exists. No setting turns it on globally. A missing secret, two secrets without `llm_secret`, an unknown
   service, DuckDB-Wasm, or a reader other than the two above are bind errors, never rows. A view over
   `read_invoice(…, llm := 'fallback')` enables it for its readers; guide 10 says so.

2. **Only after a clean "no e-invoice".** The hook sits in `ParseFile` after `ParseDocuments`, for a PDF document with
   `format = 'none'`, before `Status()`. Never after a read error, `detect.unknown`, an encrypted or damaged PDF, or
   foreign XML. No `llm := 'force'` (see Alternatives).

3. **Three layers (F2).** The model's response is hostile input, partly written by whoever wrote the PDF.
   - **Core** `src/edi/edi_llm.{hpp,cpp}` (no DuckDB headers): the output schema and its provider dialects, prompt
     assembly, the endpoint validator (decision 5), response → `edi::Invoice` under `ParseContext` (bytes, depth,
     nodes, aggregate size; a new `DiagKind::Llm`, so failures travel as `EdiError` into the existing error-row
     ladder), the checks and the confidence. Catch2 tests, hostile fixtures, fuzz seeds.
   - **DuckDB layer** `src/register_llm.cpp`: the secret type, the HTTP transport, settings, arguments, the hook.
   - **Rust**: page images and text layer, in the helper only (decision 7).
   Response bytes are bounded before parsing: 8 MiB, after unpacking if a provider sends gzip although `identity` was
   asked for. A value longer than its column allows is rejected (`llm.schema`), never truncated.

4. **HTTP: `datazoo-http`, the client our extensions share (revised 2026-12-24, before: httplib used directly).** The
   same httplib and OpenSSL as before. Verification is always on; redirects are never followed. Roots: the file
   `SSL_CERT_FILE` names, else the system's (Windows and macOS natively, a list of the usual files on Linux). Proxy: DuckDB's `http_proxy`, `http_proxy_username`, `http_proxy_password` (the values
   `HTTPParams` reads, `http_util.cpp:573-582`); loopback bypasses it. Ctrl-C and `max_execution_time` end a request
   at once, in any phase; the scan then throws `InterruptException` (never an error row).
   `enable_external_access = false` fails the statement before the helper runs: it is a setting, not a fault of a file.
   DuckDB's HTTP log gets one entry per request, without headers and bodies. `HTTPUtil` needs `httpfs` installed over
   the network; Rust `ureq`/`rustls` adds dependencies and moves the key across the FFI.

5. **Secret `TYPE datazoo_ai`, key bound to one origin (F10; revised 2026-12-17, PO).** `TYPE llm` clashes with the
   community extension `duckdb-llm`, which registers that type (a second registration is an InternalException). The
   key lives in the secret type **`datazoo_ai`**, shared by every DataZooDE extension (anofox-decide adopts it later):
   header-only in `datazoo-ai-secret/include/datazoo_ai_secret.hpp` (DuckDB headers only, to become a shared
   repository like posthog-telemetry). `RegisterIfAbsent` registers the type and its providers only when no other
   extension did, in either load order.
   - Parameters: `SERVICE` (required; `gemini`, `openai`, `anthropic`, and anofox-decide's `typesafe`, `liquid`,
     `cloudflare`, `openrouter`, `huggingface`, `microsoft`, `systemone`; case-insensitive, stored lower-case),
     `API_KEY`, `ACCOUNT_ID` (cloudflare), and DuckDB's standard `SCOPE`. Provider `config` (default) takes
     `API_KEY`; provider `env` reads the service's variable (`GEMINI_API_KEY`, …) once at `CREATE`, and its errors
     name the variable, never a value. There is no implicit environment fallback: no secret is `llm.config`.
   - `SCOPE` binds the key to an origin: without it the secret's scope is the service's default origin
     (`https://generativelanguage.googleapis.com`, `https://api.openai.com`); with it (replay at
     `http://127.0.0.1:<port>`, a local gateway) only that. erpl_edi takes the endpoint from the secret's one `SCOPE`
     entry and validates it with the core's canonical parser at every execution: the provider's own `https` origin,
     or plain HTTP to a literal loopback IP (userinfo, fragments, control characters and host names for plaintext are
     rejected). Catch2 table: `localhost@evil.com`, `evil.com#@127.0.0.1`, `0.0.0.0`, `api.openai.com.evil.com`,
     `127.1`, `[::1]`, `[::ffff:127.0.0.1]`, `HTTP://LOCALHOST`, `localhost.` with their expected verdicts.
   - Which secret: `llm_secret := 'name'`, else the only `datazoo_ai` secret for the service, else the one whose
     `SCOPE` covers the official origin best (DuckDB's prefix match, `BaseSecret::MatchScore`, filtered by
     `SERVICE`); a tie is `llm.config`. The model is the argument `llm_model` (default: the release's pinned
     Gemini model), not a secret option, since the shared type knows no models.
   - The key goes in a header (`x-goog-api-key`, `Authorization: Bearer`), never in a URL.
   - `API_KEY` and `ACCOUNT_ID` are redacted. The bind data holds the secret's name only; the secret is resolved per
     execution (crew F3 of ADR 0009).
   - No key in errors, warnings, `EXPLAIN`, recordings or telemetry. Error messages are fixed texts per HTTP status
     and per known provider error code (F14); an unknown code gets a generic text; the body is never quoted. Any
     occurrence of the key in a message is replaced by `***` as a second line of defence.

6. **What is sent (F15, F18).** `llm_input := 'pdf'`: **the whole PDF file**, inline as base64. `format = 'none'` only
   means no e-invoice attachment was chosen: other attachments, metadata, hidden text and layers go to the provider
   too. Guide 10 says this plainly. `llm_input := 'images'`: PNG pages from the helper (at most 2000 px on the long
   edge) plus the text layer as marked data; nothing else of the file leaves. The input mode is a request policy, so it
   is an argument, not a secret option. **Fail closed** (revised after the L1 review, PO): a PDF is sent only after
   the guarded helper has inspected it, whatever `llm_input` is: its size (at most 64 MiB, checked before anything
   else), its page count (`llm_max_pages`; more, or none, is `llm.limit`; totals sit on the last page) and its text
   layer. When the helper cannot inspect it (no helper directory, a noexec directory, a crash, its memory or time
   limit, a PDF it cannot parse) the row is the error `llm.inspect` ("could not inspect the PDF (cause: X); nothing
   was sent"); the PDF is never sent unchecked. `llm.no_text` is only the info for an inspected PDF without a text
   layer (a scan), which is sent and rated without text evidence. The provider's inline size limit is still to verify
   per provider (`maximum_object_size` stays 16 MiB).

7. **hayro in the guarded helper (F3, PO).** The ADR 0007 helper gets two request kinds in its framed stdin protocol,
   `pages` and `text`, next to `render`; no second executable. Same OS limits, same `erpl_edi_helper_dir` checks.
   The parent's wait loop gets a cancel callback, polled every 100 ms, that kills the child on interrupt. The text
   layer is read for every fallback PDF (decision 10 needs it); pages only for `llm_input := 'images'`. CPU and wall
   limits for these kinds are set from measurement on the pilot (20 pages at 150 dpi). A helper failure is an error
   row: `llm.render` for the page images, `llm.inspect` for the text layer (decision 6: nothing is sent), each naming
   the cause (pdf, time, memory, crash, noexec directory, helper). `hayro = "=0.7.1"`, `hayro-interpret =
   "=0.7.0"`, pinned to what `typst-svg` resolves. Hostile fixtures (image bomb, deep XObject recursion, a 200 000 pt
   page box, broken fonts) and fuzz seeds for both kinds; `scripts/test_hostile_ulimit.sh` runs the hostile battery a
   second time with `llm := 'fallback'` against the replay server.

8. **Concurrency and deadlines (F9).** With `llm` on, `max_threads = min(files, llm_concurrency)`: no semaphore, no
   idle scheduler threads; the thread itself is the permit, taken before the helper runs. Default 4 (the pilot
   reports 429 count and p95 latency; the owner adjusts it). `llm_timeout` is one deadline per file over helper,
   connect, request, retries and backoff (connect at most 10 s), parsing the answer and rating it. Retries (revised
   2026-12-24: **what may be billed is sent once**): only when the request never left, or when the provider answered
   that it did not do the work: 429, 503, and from Gemini 500, 502 and 504, as Google bills no 4xx and 5xx. Not
   OpenAI's 500, 502 and 504, for which no such statement was found, and never after a connection was lost while or
   after the request was sent. At most 3, after 1, 2 and 4 s or `Retry-After`, within the deadline. A 429 or 503
   holds back every request of the process with the same origin, key and model, and lowers their number for a while; a
   file whose turn would come after its deadline is not sent (`llm.rate_limit`). Every wait is interruptible. A failed
   extraction follows `ignore_errors` like a read error. A configuration failure stops the scan (revised after the
   L1 review): the first request of a query goes alone, and after an `llm.auth`, `llm.model` or `llm.quota` answer
   every later file is an error row with the same rule, "(not sent: an earlier file got …)", and no request.

9. **The `extraction` column (F12, F13).** `extraction STRUCT(method VARCHAR, provider VARCHAR, model VARCHAR,
   prompt_version VARCHAR, confidence DOUBLE, field_confidence MAP(VARCHAR, DOUBLE))`, present only when `llm` is not
   `'off'` (ADR 0004: a new top-level column breaks stored tables), NULL on non-LLM rows. Frozen as v1 under ADR 0004
   and added to the model snapshot test. `field_confidence` keys are exactly `map.value` locations (`totals.payable`,
   `lines[3].net_amount`, 1-based); a test checks every key against that grammar and against the row's non-NULL
   fields (FR-L2: every value has one). `confidence` is the minimum over the booking fields: number, issue date,
   seller name and VAT id, currency, tax total, payable. The required ones (number, issue date, seller name,
   currency, payable) count as 0 when the answer has none, with the info `llm.missing` at the field; the seller's VAT
   id and the tax total count only when present (a small-business invoice has neither).

10. **Confidence: consistency evidence, honestly named.**
    - **Totals.** The EDI totals checker moves to `edi_map_common` and runs on LLM rows, so a mismatch is the same
      `map.totals` warning (one source of truth); it gains the per-row relation tax = taxable × rate (±0.01).
      Fields in a relation that holds are raised; in one that fails, capped at 0.3. `CompleteInvoice` is never
      called on the LLM path: nothing is computed or filled in.
    - **Text layer** (from the helper): a value found on the page after normalisation is raised, a value not found is
      capped at 0.5 with the info `llm.not_on_page`. A scan has no text layer; its values start lower.
    - **Checks**: IBAN mod 97, VAT id shape and prefix, ISO 4217 and our code lists, issue date not after due date.
    - **Schema**: a value `map.value` rejects is NULL with confidence 0. The reader runs the SQL layer's checks (calendar
      date, year 1900-2999, DECIMAL width) itself, from one core helper both use, so the rating sees every rejection.
    No log-probabilities, no self-reported confidence. The weights are heuristics; the guide quotes measured accuracy
    per bucket, not weights. Below `llm_min_confidence` a field gets `llm.low_confidence` (warning), and a document
    below it one more `llm.low_confidence` without a location, naming its lowest booking field. `document_kind` must
    be `invoice`, `credit_note` or `other`; anything else, missing or empty is `llm.schema`.

11. **Output schema: a versioned core subset.** About 70 leaves listed in `src/edi/llm/invoice_fields_v1.txt`:
    `type_code`, `number`, `issue_date`, `due_date`, `currency`, `buyer_reference`, order and contract references,
    invoicing period; seller and buyer (name, VAT id, tax registration, address, e-mail); payee name; payment (means
    code, IBAN, BIC, reference, terms); document allowances and charges; `vat_breakdown[]`; `totals`; `lines[]` (id,
    item name, quantity, unit, net price, net amount, VAT category and rate); plus `document_kind`. Types and
    descriptions come from the invoice catalogue, which moves from `src/edi_model_catalog.cpp` into the core (it has
    no DuckDB dependency) so the core can build the schema; a test checks every allowlisted path exists in
    `erpl_edi_model()`. As built, the descriptions stay in the core's field table and `scripts/test_llm.py` checks
    every path of the schema snapshot against `erpl_edi_model()` with the same type (decimal fields carry their
    column's width and scale, checked in `core_tests`). Every scalar is a string (amount pattern, `YYYY-MM-DD`); a field not printed must be `null`.
    One snapshot per provider dialect (Gemini `responseSchema`, OpenAI strict `json_schema`) in `core_tests`; the
    dialects' restrictions are checked against the providers' documentation at implementation.

12. **Error rules (kind `llm`).** Bind: `llm.config` (also any `llm_*` argument without `llm := 'fallback'`). Error
    rows: `llm.http`, `llm.auth` (401, 403), `llm.model` (404: no such model), `llm.quota` (no credit, a spending
    limit or cap: never retried), `llm.rate_limit` (429 after retries), `llm.timeout` (the file's deadline),
    `llm.refused`, `llm.truncated`, `llm.schema`, `llm.limit`, `llm.inspect`, `llm.render`. Warning:
    `llm.low_confidence`. Info: `llm.not_on_page`, `llm.no_text`, `llm.missing`, `llm.derived` (2026-12-18: a 0 % invoice without a tax total gets tax 0), `llm.not_an_invoice`, `llm.schema`
    (an unknown key dropped). Totals use `map.totals`.

13. **Prompts are files, versioned, embedded.** `src/edi/llm/prompts/invoice_v2.inc`, compiled in;
    `prompt_version = 'invoice-v2'` on the row. The version covers the instructions and the schema descriptions (its
    hash is taken over the prompt and both schema dialects); a change to either is a new version and new recordings.
    Only the current version is kept in the code; earlier ones are in the history. invoice-v2 (after the OpenAI pilot,
    `docs/dev/llm-pilot-v1.md`): **signs**: amounts as printed (a credit note printed with negative lines keeps them),
    except allowances and charges (the amount without its sign; `is_charge` gives the direction) and `totals.prepaid`
    (the amount already paid, without its sign); the LLM rows' totals check applies these in the direction of the
    document (the sign of the line total, and of the total with tax for the prepayment), XML and EDI keep their signs
    as written. **Other taxes**: the answer says in `other_taxes` (no model field) whether the totals include a tax
    other than VAT (insurance tax, excise); then the total with tax and the amount due are `map.totals_unchecked`.
    A field for such taxes was not added: EN 16931 has none (it would be a model field no XML fills, and the writers
    could not place it), and the relation would only hold when the model also splits every such tax correctly.
    **Units**: Rec 20 is described with C62 (one) and H87 (piece) side by side, no single example code. English instructions with a DE/EN/FR glossary (Rechnungsnummer /
    numéro de facture, USt-IdNr. / n° TVA, Leistungszeitraum, Skonto, Gutschrift → 381) and normalisation rules
    (1.234,56 → 1234.56, ISO dates). Temperature 0 where the provider allows it.

14. **Prompt injection (F6).** The PDF is untrusted. It goes in as a document part or marked data, never into the
    instructions; no tools, functions, URLs or code execution are enabled; the output is only parsed as data against
    the schema. That bounds the damage to wrong values. The checks detect *inconsistency*, not authenticity: totals
    that are wrong but consistent, or a planted IBAN that is also printed in the text layer, pass them. Hence: status
    `extracted` is mandatory, confidence is described as heuristic consistency evidence with residual risk, and guide
    10 says payment details from an LLM row must be verified independently before paying. Hostile-PDF outcomes are
    reported separately from accuracy.

15. **No cache in L1 (F11, PO).** Replay gives repeatability in development. A later cache is off by default, keyed by
    the full origin (scheme, host, port, base path), model, prompt and schema versions and input mode, with exclusive
    no-follow file creation and specified Windows ACLs, and its own test list.

16. **Telemetry: nothing.** L1 keeps the TELEMETRY.md promise.

## Measurement

**Pilot (existing corpora).** 227 PDFs, 207 invoices, **76 invoice groups** (same number, seller, payable; one group
has 23 files). The unit is the group: a group and all its derivatives (stripped, scanned) sit in one split, as a
manifest invariant with a test; per-file results are weighted 1/|group|. Split about 1/4 tuning, 3/4 held back, by
group, stratified by source family, fixed seed; `test/data/llm/split_v1.csv` (file SHA-256, group, derivative, split)
is committed before the first live call. Reported with Wilson 95 % intervals for document-level rates and a bootstrap
over groups for field accuracy. It is labelled a pilot; it informs the owner, it does not accept.

**Acceptance (owner invoices, PO).** Real invoices the owner supplies, stored outside the repository, never recorded,
sent only to the provider the owner approves (whole files, decision 6). Their booking fields are annotated by a person
against the rendered pages and frozen before scoring, with explicit "absent" and "unreadable" states. The owner sets
the target after the pilot report.

**Stripping and scans.** A dev-only binary `rust/erpl-edi-llmtools` (lopdf 0.41, not shipped) removes the invoice
filespecs from `/Names /EmbeddedFiles`, the `/AF` arrays, the filespec and embedded-file objects and the Factur-X XMP
schema; page content stays; `/ID` = SHA-256 of the input, so output is byte-reproducible. Checked independently:
`qpdf --list-attachments` empty, `read_invoice` gives `format = 'none'`, `pdftotext` text unchanged. Synthetic scans:
the helper renders at 150 dpi, then grey, seeded noise and rotation, JPEG quality 60, image-only PDF. FATURA (licence
to verify) has no EN 16931 truth: at most an out-of-distribution sanity run.

**Truth and scoring (F5).** Truth on the pilot: `codegen/golden_terms.py` on the original files, agreeing with
`read_invoice` on the scored paths (disagreements set aside and reported). The scorer is a Python script with
`pdftotext`/`pypdf` and its own normalisation; it shares no code with `src/edi/edi_llm*` or hayro, so the confidence
check is not circular. Normalisation: NFC, trimmed, whitespace collapsed, case-folded names; ids without spaces,
upper-case; decimals and dates compared as values; codes exact. Classes per value: correct; **wrong**;
**hallucination** (truth NULL and not in the scorer's text); **unscored extra** (truth NULL but in the text). Lines:
in order first, then an optimal 1:1 assignment; an unmatched line is wrong; line-count accuracy is its own metric.
Reported per provider, model and input mode: field accuracy per path family, documents with every booking field
correct, accuracy per confidence bucket **with n** (buckets under 30 stay out of the guide), latency, tokens, cost,
429s. Each tuning run is made twice; run-to-run agreement is reported. `golden_terms.py --check-allowlist` (every
allowlisted path has a term binding) runs in `make gate`.

## CI replay (F7, F14, F16, F17)
- **Recordings** `test/data/llm/recordings/<provider>/<key>.json`, made by `make llm-record` with live keys: real
  responses, an allowlisted set of headers (content-type, retry-after, request id), the body bytes. The key is the
  SHA-256 over the request parts; the parts' hashes (PDF, prompt, schema, model, settings) are stored too, so a miss
  says which part changed. `llm-record` refuses inputs outside `test/data/committed` and `test/data/external`; a gate
  check fails on a recording whose PDF hash is in neither `split_v1.csv` nor the fault list; recordings are scanned for
  credential patterns before commit.
- **Faults** `test/data/llm/faults/<provider>/<case>.json`: hand-written ordered response lists with delays and
  connection drops, each citing the provider documentation page whose shape it copies: 429 with `Retry-After`, 500
  then success, 401, refusal, truncation, malformed JSON, schema violation, oversized body, redirect, stall. This is
  fault injection at the network edge; none of our code is mocked.
- **Server** `scripts/llm_replay.py` (uv, stdlib): 127.0.0.1, free port, a counter per key for sequences, a request
  log at `GET /__requests`. It fails any request whose URL contains the key or a `key=` parameter and checks the auth
  header equals the dummy key. Tests assert **zero** requests with `llm` omitted or `'off'` and for every bind error.
- **Interrupt** (`scripts/test_interrupt.py`), with `llm_timeout := 2` and `Retry-After: 1`: a stall; a 429 with
  `Retry-After: 60`; `llm_concurrency := 1` over four stalled files; a slow helper. Each returns within 2 s, with
  DuckDB's interrupt error and no error row.
- **TLS offline**: a loopback HTTPS server with a throw-away CA: `SSL_CERT_FILE` set → success; no CA → `llm.http`
  and the server never sees the auth header; wrong host name → failure; CA found through the injected probe list →
  success. The live smoke call (`full-ci`, repository secret) prints a counted `SKIP llm-live` when it cannot run, and
  the release checklist fails on that line. There is no musl target today; none is claimed.
- **Docs**: `make check_docs` runs guide 10 and `examples/NN_llm*.sql` against the replay server with the port and a
  dummy secret injected, instead of skipping `-- requires: secret` blocks.

## Order of work (F8)
1. HTTPS spike on the four platforms; replay server; one real Gemini recording of a committed stripped PDF; a red SQL
   story (`read_invoice(…, llm := 'fallback')` gives an `extracted` row).
2. Gemini native-PDF vertical slice: secret → endpoint validator → HTTP → schema → core parsing → `InvoiceToValue` →
   the extracted-row contract → pilot measurement on the tuning groups, reported to the owner.
3. Totals checker in common, helper `text`/`pages` kinds, text-layer evidence, confidence, image input, interrupt and
   TLS tests, hostile and ulimit runs.
4. OpenAI (native PDF and images), measured live on the same tuning groups.
5. Held-back pilot run; acceptance run on the owner's invoices; guide 10, docs (below).

## Alternatives considered
- **`llm := 'force'`** (BRD FR-L1): on an inbox it sends every ZUGFeRD file away and returns worse data than the XML it
  ignores; a row holds one invoice. The stripping tool serves comparison.
- **DuckDB `HTTPUtil`**, **Rust `ureq`/`reqwest`**: decision 4.
- **hayro in-process**: no memory, work or cancellation budget; a hang or out-of-memory kills DuckDB (F3).
- **pdfium**: a large native binary per platform; hayro is already compiled in (PO).
- **All 313 fields**: schema limits, tokens, invented values for rarely printed fields; KSeF has no source on a PDF.
- **A cache in L1**, in a DuckDB table or a directory: decision 15.
- **Own `llm.arithmetic` rule, `llm.extracted`/`llm.cached` infos, `extraction.input`, `method = 'xml'`**: they
  repeat `map.totals`, `extraction` and `format` (F12).
- **Log-probabilities or self-reported confidence**: not available everywhere, not calibrated.

## Consequences
- Plain and scanned PDFs land in the same columns with the same value checks, a mandatory `extracted` status and a
  measured, honestly described confidence.
- Whole invoice files go to a third party when the user enables it; the provider's retention rules apply.
- The LLM path is not deterministic (NFR-4); `status = 'extracted'` and `extraction` mark it.
- Every fallback PDF starts a helper process for its text layer: process start-up per file, bounded by the OS limits,
  killable on interrupt. Where the helper cannot run (noexec, policy), nothing is sent: those rows are `llm.inspect`.
- Recordings must be refreshed when the prompt, schema or model changes; that is the intended tripwire.

## Follow-up doc changes (same PRs as the code)
- `docs/dev/CONTRACTS.md` §4: `extracted` in the status order, `DiagKind::Llm`, the `llm` kind; §5 unchanged.
- `docs/guides/03-errors.md`: the status table, the `llm.*` rules; `README.md` and `docs/reference.md`: the arguments,
  `extraction`, `extracted`.
- `docs/guides/10-llm.md`: two keys, TEMPORARY secrets, what is sent (whole file vs images), payment details need
  independent verification, `ignore_errors := true` for long scans, measured accuracy with intervals.
- ADR 0004: `extraction` v1 frozen; ADR 0007: the helper's new request kinds and their limits.

## Open questions for the owner
1. **Who annotates the acceptance invoices** (booking fields against rendered pages), and which provider(s) may
   receive them: Gemini only, or Gemini and OpenAI? Recommendation: one annotator plus a second pass on a 20 % sample;
   both providers if approved, since both count for done.
2. **Helper CPU and wall limits for `text`/`pages`.** The render limits (10 s CPU, 15 s wall) may be too tight for a
   20-page scan. Recommendation: measure on the pilot, set per kind, record the values in ADR 0007.

## Decision log
- 2026-12-24 (move to `datazoo-http`, [design](../design/datazoo-http-move.md)): decisions 4 and 8 revised as marked there.
- 2026-12-17 (PO, after the L1 review crew run 20261217_140717, F1–F17): the pre-send guard fails closed (decision 6,
  new rule `llm.inspect`; `llm.no_text` only for an inspected PDF without a text layer); `document_kind` is validated;
  missing required booking fields count as 0 (`llm.missing`); the reader runs the SQL layer's value checks before
  rating; `llm.model` and `llm.quota` are new rules and, with `llm.auth`, stop the scan after one request; any `llm_*`
  argument without `llm := 'fallback'` is `llm.config`; no retry after an answer started; `llm_timeout` also covers
  parsing and rating.
- 2026-12-17 (PO, after the OpenAI pilot): prompt invoice-v2 (decision 13): one sign convention, `other_taxes`,
  neutral unit codes. The scan confidence without a text layer stays 0.8.
