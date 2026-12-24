# Moving erpl_edi to datazoo-http

Status: accepted with all recommendations of section 8, and built.

The LLM fallback of `read_invoice` and `read_document` has an HTTP client of its own in `src/register_llm.cpp`. It moves to the shared
library `datazoo-http`. The guard against SIGPIPE on this branch goes away; its test stays.

**How facts are marked.** [M]: measured on Linux with the release build of this branch and DuckDB 2.0.1, against a plain-HTTP server on
loopback. Everything else was read in the code. Nothing was measured over TLS, on macOS or Windows, or against a real provider.

## 1. Every place that sends a request

| Place | Request | Part of the move |
|---|---|---|
| `register_llm.cpp:333` `Post`, called by `Send` (`:579`) | POST to Gemini `generateContent` or OpenAI `/v1/responses` | yes, the only one |
| `posthog-telemetry` | telemetry, on its own threads, with DuckDB's httplib | no: a library of its own. It has no guard against SIGPIPE |
| files named by the user (`https://`, `s3://`) | sent by DuckDB's file system (httpfs) | no |
| Rust code, XAdES, KSeF, banner | none | |

There is no token request and no login: the key comes from a `datazoo_ai` secret and does not change.

## 2. What it relies on, and what it uses afterwards

| Subject | Today | Afterwards |
|---|---|---|
| Connection | a new one per attempt | the same: the library never reuses one for a request that must not be sent twice |
| Redirects | never followed, an error | the same |
| Origin | the provider's `https` origin or `http` to a literal loopback address | the same check (`ParseEndpoint`) |
| Key | `x-goog-api-key` or `Authorization: Bearer`; copies are wiped | Gemini: a header of the request; OpenAI: an `Authenticator` bound to the origin. The library does not wipe its copies (question 4) |
| Repeats | `Send`: 3 repeats after 1, 2, 4 s | `Exchange` with a judge, section 3 |
| `Retry-After` | seconds, up to a day, within the deadline | the same, dates too; `longest_retry_after` = 1 day |
| Time limit | one deadline per file (`llm_timeout`), 10 s to connect | `Canceller::deadline`; `connect_timeout` 10 s; `read_timeout` 1 day, so that only the deadline decides. The library's default of 60 s without a byte would end long answers |
| Ctrl-C | a second thread calls httplib's `stop()` every 100 ms | `QueryCanceller`, needs library change 1 |
| Size of an answer | 8 MiB | `max_body_bytes` = 8 MiB (the default is 64 MiB) |
| Compression | `identity` asked for, anything else refused | `identity` asked for; an answer in gzip is unpacked within the 8 MiB |
| Memory | the body exists twice during a request (`req.body = body`) | once: it is moved into the exchange. A PDF of 16 MiB is about 22 MiB of base64 |
| Trust store | `SSL_CERT_FILE`, a list of files; the system's on Windows. macOS: `/etc/ssl/cert.pem` | `SSL_CERT_FILE` is read here and given as `ca_pem`; else the library's search. macOS: the keychain |
| Proxy | DuckDB's `http_proxy` and its login, not for loopback | the same, in `TransportConfig` |
| `Expect: 100-continue` | httplib adds it: 1 s of waiting per request if the server does not react [M] | not sent |
| Parallel requests | up to `llm_concurrency` scan threads; the first request of a scan goes alone; a refused key, model or quota stops the scan | the same gate (`Enter`, `Leave`), plus the governor |
| Fork | nothing shared | the governors are made anew in the child |
| Log | none | DuckDB's HTTP log, one entry per attempt, without headers and bodies |
| `enable_external_access` | ignored | obeyed |
| OpenSSL | static from vcpkg, also for XAdES and telemetry | the same one. zlib is linked already |
| Platforms | DuckDB 2.0.1 only, no WebAssembly | nothing the library lacks |

## 3. What may be sent twice

A request costs money once the provider works on it. The rule afterwards: **a request is repeated only if it never left, or if the
provider answered that it did not do the work.** `Repeat::NOT_PROCESSED_ONLY`, `max_retries` = 3, and this judge:

| Answer | Today | Afterwards |
|---|---|---|
| Connection closed without an answer, after the whole request was read | sent 4 times [M] | an error at once: the provider may have worked on it |
| Connection failed before the request went out | up to 4 times | the same; not after 10 s without a connection, as today |
| 429 | repeated | repeated (`REFUSED`), and the other files of the scan wait, too |
| 429 for quota, 402 | final | final, and not a reason for the governor to pause |
| 500, 502, 503, 504 from Gemini | repeated, 4 requests [M] | the same. Google's billing page says that 4xx and 5xx are not billed |
| 503 from OpenAI | repeated | the same |
| 500, 502, 504 from OpenAI | repeated | an error at once (question 1) |
| No complete answer in time | one request, an error [M] | the same |

**Governor.** One per origin, key and model, as both providers limit by model. Its ceiling is high (256): the limit stays
`llm_concurrency` per scan, and two scans do not wait for each other. After a 429 it lowers the number of requests by itself. A file that would
have to wait past its deadline fails without being sent.

## 4. Design

- `Post`, `Watcher`, `Reply`, `HoldSigpipe`, `Sleep`, `ParseRetryAfter`, `Retryable` and the list of CA files are deleted, about 280 lines.
- `Send` stays as the one product function, about 130 lines: it builds the request, runs the exchange, and turns the outcome into the rules
  `llm.http`, `llm.auth`, `llm.rate_limit` and so on. `ParseErrorBody` and `ParseResponse` do not change.
- `LlmSession` owns the transport of its scan. The governors belong to the process.
- `RequireExternalAccess` is called in `LlmResolve`, that is at every execution: a prepared statement must obey a setting that was changed
  since. No request, no helper process, no error row: the statement fails.
- `QueryCanceller` also replaces `IsInterrupted()` in the gate, the helper's callback and the parsing.
- `Scrub` becomes the library's `Redactor`, which also finds the key in its encoded forms.

**A client for models in the library?** No. What is left here is the providers' JSON, their error codes and our rules. Shared code would be a
function that sends a POST, and that is what `Exchange` is. The part worth sharing is the secret, and `datazoo-ai-secret` is made for that.

**Build.** Submodules `datazoo-http` and `duckdb-compat` (new here); `DATAZOO_HTTP_TRANSPORT=ON`, `DATAZOO_OAUTH2_OLD_CLIENT=OFF`; link
`datazoo_oauth2`, `datazoo_http_transport` and `datazoo_http_duckdb`. httplib is then compiled in a namespace of its own, and `register_llm.cpp` no
longer has to use the same macros as the telemetry. `main` is one commit ahead (e678b3c, IDoc only). It repairs the Windows build, so it is
merged first; it does not touch these files.

**Library changes**

1. **Needed:** a flag on `Request`, for example `leave_when_stopped`. Today `Exchange` lets a stopped query end only a `Repeat::SAFE` request
   (`exchange.cpp`, `sending.stopped = nullptr`). A question to a model must not be sent twice, but nobody needs its answer after Ctrl-C.
   Without the flag, Ctrl-C would wait up to `llm_timeout` (300 s), against 0.1 s today [M]. `SAFE` with a judge, a `give_up` and an empty
   pool would do it too, but then three settings protect the user's money instead of one word.

## 5. Bugs

| # | Bug | Where | Sure? |
|---|---|---|---|
| A | A lost connection sends a paid request up to 4 times | `register_llm.cpp:612-616` | [M] |
| B | `enable_external_access = false` does not stop the PDF from being sent. With `allowed_paths`, it left the machine | `LlmResolve`, `:512` | [M] |
| C | `max_execution_time` is ignored while a request runs: 2 s set, ended after 8 s by `llm_timeout` | `:303`, `:586` | [M] |
| D | Each request waits 1 s for `100 Continue` | httplib 0.53.1 by default | [M] |
| E | Ctrl-C and the deadline wait while the connection is made: `stop()` needs a lock that httplib holds for the name lookup, connection and TLS, 10 s each | `:305`, `:308`, httplib `stop()` | read |
| F | An answer that comes while a large body is still being sent is lost and reported as a failed connection, after 3 repeats. Up to the first second httplib does see it: a 413 to a body of 0.4 MB arrived [M] | httplib `process_request` | read |
| G | A time-out does not say that the request may be billed | `:581` | [M] |
| H | The proxy's own 403 is reported as `llm.auth`, a refused API key, and stops the scan. Found while the tests were written | `FailStatus` | [M] |

Bug F was measured, too: a 413 after 1.3 s, while 27 MB were being sent, cost 4 uploads and 25 s.

**Found and not repaired here:** `llm_concurrency` has no effect on a plain `SELECT` and on `CREATE TABLE AS`: DuckDB
collects rows whose order it keeps on one thread, because `read_invoice` gives them no batch index. With `ORDER BY`, an
aggregate or `preserve_insertion_order = false` it works [M: 6 files, 9.3 s against 4.6 s].

**The 15 known bugs**

| | Here? |
|---|---|
| 1 bind data of `CREATE INDEX`, 3 and 12 clean-up requests, 15 double encoding | not applicable: no catalog, no clean-up, a fixed path |
| 2 `ClientContext` kept too long | not there: the second thread is joined before `Post` returns |
| 4 half-done operations | not there: one request per file. With `ignore_errors := false` one failed file loses the paid answers of the others; guide 10 warns of it |
| 5 sent twice | **there**, bug A |
| 6 limit of 64 MiB | not there, but 8 MiB has to be set |
| 7 governor per login | to be done as in section 3; there are no token requests |
| 8 what arrived is not said | **there**, bug G |
| 9 secrets in redirects, logs, errors | not there: fixed error texts, no redirects, no log |
| 10 refused token in use | not there: 401 and 403 stop the scan (`Leave`, `:879`) |
| 11 pauses without `Retry-After` | not there: 1, 2, 4 s. A date in `Retry-After` is ignored |
| 13 early answer lost | **there**, bug F |
| 14 mutex held during a request | not in our code (`Enter` polls); **there** inside httplib, bug E |

## 6. What a user notices

| Subject | Before | After |
|---|---|---|
| `SET enable_external_access = false` | the PDF is sent | **breaking:** the statement fails: `... enable_external_access is false in this session` |
| Connection lost after the request left | up to 4 requests, about 11 s | one request; `llm.http`, "the provider may have received the request and may bill it" |
| 500, 502, 504 from OpenAI | 4 requests | one request, `llm.http` (question 1) |
| `llm.timeout` after the request left | "no complete answer within ..." | the same, and that it may be billed |
| 429 | each file waits for itself | all files of the same key and model wait; the scan then goes on with fewer at once |
| Speed | 1 s more per request | that second is gone |
| Ctrl-C while connecting | up to about 30 s | at once |
| `max_execution_time` | does not end a request | ends it |
| macOS | trusts `/etc/ssl/cert.pem` | trusts the keychain; `SSL_CERT_FILE` still wins |
| `SSL_CERT_FILE` without a certificate in it | an error row per file | `llm.config`, once, before anything is sent |
| `duckdb_logs` | no entry | one per attempt: URL, status, duration |
| Error texts | | rules and fixed texts stay; the reason after "the request to ... failed:" is worded by the library |

## 7. Order of work

| Package | Contents | Size (lines) |
|---|---|---|
| 1 Pin | merge `main`; tests with a server that counts requests: every row of section 3, proxy, `Retry-After`, 8 MiB, redirect, gate | tests 250 |
| 2 Red | bugs A to G; the test of this branch for broken TLS connections stays | tests 200 |
| 3 Library | change 1, in its own repository | 10, tests 60 |
| 4 Move | submodules, CMake, `Send`, session, governor; delete the old client | +180, -330 |
| 5 Rules | external access, log, `max_execution_time`, "may be billed" | 60 |
| 6 Documents | ADR 0010 (decisions 4 and 8), guides 03 and 10, reference, plugin skill, changelog | 60 |
| 7 Prove | sanitizers, `make gate`; time and peak memory of 4 files of 15 MB at once, old against new; `nm` shows no httplib symbol of ours twice | |

**Later, separately:** asynchronous requests on DuckDB 2.0. A scan thread waits minutes for a model and is lost to other work, and
`llm_concurrency` above the number of threads has no effect. On DuckDB's async pool both would end. The gate and the page renderer have to
move with it, so it is not part of this step.

**Risks.** A provider that often drops connections now gives error rows where a repeat used to hide it. macOS and Windows are only built by CI.
A proxy or router that closes silent connections ends long answers, today as well.

**Tests against real services, with the user's keys:** one PDF each with Gemini and OpenAI, a wrong key, an unknown model; if possible a 429;
on macOS and Windows one request over TLS.

## 8. Questions, decided as recommended

1. **500, 502 and 504 from OpenAI: repeat?** *Recommended:* no. I found no official statement that they are not billed. Gemini's are repeated.
2. **Connection lost without an answer: repeat?** *Recommended:* no, for both. It can be billed, and the user can read the failed files again.
3. **External access: fail the statement or give error rows?** *Recommended:* fail. It is a setting, not a fault of a file.
4. **Wiping the key from memory.** *Recommended:* wipe our copies only. httplib and OpenSSL keep copies of their own that nobody wipes today
   either, so the promise was never complete.
5. **A gzip answer although `identity` was asked for:** *Recommended:* accept it. The library limits the unpacked size.
