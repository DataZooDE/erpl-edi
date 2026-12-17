# LLM replay data (ADR 0010, "CI replay")

CI never calls Gemini or OpenAI. Tests point the `llm` secret's `ENDPOINT` at `scripts/llm_replay.py`,
a stdlib-only loopback server that answers from the files in this directory:

```
python3 -I scripts/llm_replay.py --dir test/data/llm [--expect-key DUMMY] [--port 0]
```

It binds 127.0.0.1, prints one line `LLM_REPLAY_PORT=<port>` on stdout and serves until killed.
Its self-test is `python3 -I scripts/test_llm_replay.py` (part of `make process_tests`).

## Routes and request keys

| Provider | Route | Key header |
|---|---|---|
| `gemini` | `POST /v1beta/models/<model>:generateContent` | `x-goog-api-key: <key>` |
| `openai` | `POST /v1/chat/completions`, `POST /v1/responses` | `Authorization: Bearer <key>` |

`GET /__requests` returns the request log (`{"count", "requests": [{seq, time, method, path, provider,
key, parts, model, status, outcome, guard?, differs?}]}`); `POST /__reset` clears the log and the fault
counters. There are no other routes (404); redirects are never followed.

Each request is split into **parts**, each with a SHA-256:

- `model` (Gemini: from the path; OpenAI: the `model` field), `endpoint`, `query` (if any);
- Gemini: `contents[i].parts[j].inline_data` / `.file_data` / `.text`, `system_instruction`,
  `response_schema`, `generation_config` (without the schema);
- OpenAI chat: `messages[i].text` or `messages[i].content[j].<type>` (`file`, `text`, `image_url`);
  responses: `instructions`, `input[i].content[j].<type>` (`input_file`, `input_text`, `input_image`);
  `response_schema` (`response_format` resp. `text.format`);
- `settings`: any other top-level field; `envelope`: the canonical JSON (sorted keys, no whitespace)
  with every part above cut out, so roles, mime types and file names are covered too.

A document or image part is hashed over its **decoded bytes**: its hash is `sha256sum` of the file sent.
A text part is hashed over its UTF-8 text. The **request key** is the SHA-256 of the canonical JSON
`{"provider": …, "parts": {name: hash}}`; key order and whitespace of the request do not matter.

Replay answers, in this order: a matching fault file, the recording `recordings/<provider>/<key>.json`,
else **HTTP 599** `{"error": "llm_replay.miss", key, request_parts, request_meta, nearest, differs,
only_in_request, only_in_recording}`. `nearest` is the recording sharing the most part hashes;
`differs` names the parts whose hash changed (change only the prompt and it names the text part, not the
PDF). 599 is not a status the extension retries, so a miss fails the test. A broken fault or recording
file is a 599 with `llm_replay.bad_fault`.

## Key guards

The key may only arrive in the provider's own header, exactly once, with no other provider's auth header.
In replay mode it must equal `--expect-key`. A URL with a `key=` parameter or containing the key, a key
in the request body, a missing or wrong auth header, or a body that is not JSON is **400**
`llm_replay.guard`, and the log entry carries `guard` (`key_in_url`, `key_in_body`, `auth_header`,
`auth_mismatch`, `bad_json`, `wrong_provider`). Paths in the log are redacted.

## `recordings/<provider>/<key>.json`

Real responses, written only by record mode (`make llm-record` with a live key):

```json
{
  "provider": "gemini",
  "key": "<64 hex, also the file name>",
  "request_parts": {"contents[0].parts[0].inline_data": "<sha256 of the PDF>", "…": "…"},
  "request_meta": {"model": "gemini-…", "endpoint": "generateContent"},
  "status": 200,
  "headers": {"content-type": "application/json; charset=UTF-8"},
  "body_text": "<the response body, exact>"
}
```

`body_b64` replaces `body_text` when the body is not UTF-8. Only the response headers `content-type` and
`retry-after` are kept (and replayed); everything else is dropped, in particular request ids (`x-request-id`),
OpenAI's `openai-organization` and `openai-project`, rate-limit counters and cookies: nothing in a recording names
the account. The body is kept as the provider sent it (for OpenAI: the response id, model, output and `usage`; the
request carries `store: false`). The recorder replaces every occurrence of the key in the body
and headers by `***`; the request itself is never stored, only its part hashes. Refresh a recording
when the prompt, schema or model changes: the miss diagnostic says which part did.

Record mode:

```
LLM_RECORD_ALLOW=1 python3 -I scripts/llm_replay.py --dir test/data/llm --record --upstream gemini|openai
```

Normally through `make llm-record PROVIDER=gemini|openai LLM_INPUT=pdf|images` (scripts/llm_record.py): the key
from `GEMINI_API_KEY` resp. `OPENAI_API_KEY`, one `read_invoice` per file with the release's default model, the token
usage of each new recording printed, any non-200 answer deleted and the run failed. Before committing, check the
new files for the key and for credential patterns (`sk-`, `AIza`).

Only a `200` answer is stored: any other status (a spending-cap `429`, a `5xx`, a redirect) is passed back to the
caller, logged on stderr as `REFUSED recording …` and never written (an older file under the same key is deleted);
`scripts/llm_record.py` then fails. It refuses to start without `LLM_RECORD_ALLOW=1`, forwards each request unchanged over HTTPS (system CA
store, `Accept-Encoding: identity`, no redirects followed) to the fixed provider origin with the key
taken from the incoming header, stores and returns the response. It never logs or stores the key.

## `faults/<provider>/<case>.json`

Hand-written fault injection at the network edge (none of our code is mocked):

```json
{
  "cites": "https://ai.google.dev/gemini-api/docs/troubleshooting",
  "match": {"document_sha256": "<sha256 of the input PDF>"},
  "responses": [
    {"status": 500, "headers": {"content-type": "application/json"},
     "body": {"error": {"code": 500, "message": "An internal error has occurred.", "status": "INTERNAL"}}},
    {"status": 200, "headers": {"content-type": "application/json"}, "body_text": "{…}"}
  ]
}
```

- `cites` (required, https): the provider documentation page whose shape the responses copy.
- `match` (required): one or more of `document_sha256` (any document/image part), `key`, `model`,
  `endpoint`; all must hold. Two fault files matching one request is an error.
- `responses`: served in order, one per request, counted per case and request key; after the last one
  the last repeats. `POST /__reset` restarts the counters.
- Per response: `status`, `headers` (any, e.g. `retry-after`, `location`), one of `body` (JSON,
  serialised compactly), `body_text` or `body_b64`, `delay_ms` (wait before answering: stalls),
  `drop_connection: true` (close with a TCP reset, no response).

Faults win over recordings. Use them for 429 with `Retry-After`, 500 then success, 401, refusal,
truncation, malformed JSON, schema violation, oversized body, redirect and stall.

### The committed fault files (`faults/gemini/`)

Each is selected by `llm_model`, for any document, so a test picks its case in SQL and the cases never
overlap:

| `llm_model` | File | Used by |
|---|---|---|
| `erpl-edi-replay-valid` | `valid_answer.json`: a complete answer for `committed/llm/invoice_EN16931-stripped.pdf`, written by hand from the values printed on its page (not a recording) | `scripts/test_llm.py` stories 6-9 (confidence, images), `scripts/test_hostile_ulimit.sh`, `scripts/test_llm_tls.py` |
| `erpl-edi-replay-stall` | `stall.json`: the answer after 60 s | `scripts/test_interrupt.py` |
| `erpl-edi-replay-429-wait60` | `rate_limit_retry_after_60.json`: 429 `RESOURCE_EXHAUSTED`, `Retry-After: 60`, every time | `scripts/test_interrupt.py` |
| `erpl-edi-replay-429-wait1` | `rate_limit_retry_after_1.json`: the same with `Retry-After: 1` | `scripts/test_interrupt.py` |
| `erpl-edi-replay-no-such-model` | `model_not_found.json`: 404 `NOT_FOUND` (an unknown model, copied from the Gemini API troubleshooting page) | `scripts/test_llm.py` story 18 (`llm.model`, one request per scan) |
| `erpl-edi-replay-spend-cap` | `spending_cap.json`: 429 `RESOURCE_EXHAUSTED`, "Your project has exceeded its monthly spending cap.", `Retry-After: 60` (troubleshooting page) | `scripts/test_llm.py` stories 19, 21 (`llm.quota`, never retried) |
| `erpl-edi-replay-empty` | `empty_answer.json`: 200 with the answer text `{}` (no `document_kind`) | `scripts/test_llm.py` story 22 (`llm.schema`) |

### The committed fault files (`faults/openai/`)

Selected by `llm_model` on the OpenAI route (`POST /v1/responses`), for any document; used by
`scripts/test_llm.py` stories 12-15:

| `llm_model` | File | Copies |
|---|---|---|
| `erpl-edi-replay-openai-401` | `auth_invalid_key.json`: 401 `invalid_api_key` | guides/error-codes |
| `erpl-edi-replay-openai-quota` | `insufficient_quota.json`: 429 `insufficient_quota` (`llm.quota`, never retried; stories 13, 20) | guides/error-codes |
| `erpl-edi-replay-openai-refusal` | `refusal.json`: 200 with a `refusal` content item | guides/structured-outputs |
| `erpl-edi-replay-openai-incomplete` | `incomplete.json`: 200, status `incomplete`, reason `max_output_tokens` | guides/structured-outputs |

`--tls-cert CERT --tls-key KEY` serves replay over HTTPS (the offline TLS test, `scripts/test_llm_tls.py`, which
makes a throw-away CA at test time).
