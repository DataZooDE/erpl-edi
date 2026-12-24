# 10 Invoices from PDFs without XML: LLM extraction

Many suppliers still send a plain PDF, or a scan, instead of an e-invoice. `read_invoice` and `read_document` can
send such a PDF to an LLM provider and read the answer into the same invoice columns as XML. Measured with
`gemini-4-hydrogen` on text PDFs ([llm-pilot-v2.md](../dev/llm-pilot-v2.md)): on 24 real mailbox invoices 96.4 % of
the booking values were right (97.3 % after the 0 % tax rule, which three of these invoices prompted) and 99 % of
those rated 0.9 or higher, none invented; on 104 held-back sample invoices 94.8 % of the values printed on the page
were right. OpenAI and scanned PDFs were measured on the tuning invoices only (section 5). An `extracted` row is still a reading, not a document: look at the
rows below the threshold (section 5), and verify payment details before paying.

Nothing leaves your machine unless the query says `llm := 'fallback'` **and** a secret for a provider exists. A PDF
that carries an e-invoice (ZUGFeRD, Factur-X, XRechnung) is never sent: its XML is read as always.

## 1. Set up a provider

Two providers are available. Create a `TEMPORARY` secret (it lives only in this session, so the key is not stored on
disk) of the shared type `datazoo_ai`; its `SERVICE` names the provider. `PROVIDER env` reads the key from the
environment variable once, at `CREATE`:

| `SERVICE` | Provider, API | Default model (`llm_model` overrides) | Key from the environment (`PROVIDER env`) |
|---|---|---|---|
| `'gemini'` | Google Gemini, `generateContent` at `https://generativelanguage.googleapis.com` | `gemini-4-hydrogen` | `GEMINI_API_KEY` |
| `'openai'` | OpenAI, Responses API (`/v1/responses`, strict structured output, `store: false`) at `https://api.openai.com` | `gpt-6.1-terra` | `OPENAI_API_KEY` |

```sql
-- requires: secret
CREATE TEMPORARY SECRET gemini (TYPE datazoo_ai, PROVIDER env, SERVICE 'gemini');
SELECT filename, status, number, totals.payable, extraction.confidence
FROM read_invoice('inbox/*.pdf', llm := 'fallback', ignore_errors := true);
```

```sql
-- requires: secret
CREATE TEMPORARY SECRET gpt (TYPE datazoo_ai, PROVIDER env, SERVICE 'openai');
SELECT filename, status, number, totals.payable, extraction.confidence
FROM read_invoice('inbox/*.pdf', llm := 'fallback', llm_secret := 'gpt', ignore_errors := true);
```

`API_KEY '…'` instead of `PROVIDER env` works too, but DuckDB's query log keeps statement text: prefer the
environment. With secrets of both services, `llm_secret := '…'` must name the one to use; which provider receives your
files is never guessed. The secret's `SCOPE` is the endpoint, by default the provider's own `https://` origin; nothing
else is accepted except `http://` to a literal loopback address (a local test server).

**Always read with `ignore_errors := true`.** With the default `false`, the first file that fails (a timeout, a
refused answer) aborts the whole query, and the extractions of the files before it, already paid for, are lost.

## 2. What you get

| Column | For an extracted PDF |
|---|---|
| `status` | `extracted`, always, also without warnings: the values come from a model, not from XML. `WHERE status = 'ok'` never returns one |
| `format`, `container` | `none`, `pdf` (no e-invoice in the file); `syntax`, `version`, `profile` are NULL |
| invoice columns | what the model read, with the same value checks as XML: a value that does not fit its column is NULL with `map.value`, totals that do not add up give `map.totals` |
| `extraction` | `STRUCT(method, provider, model, prompt_version, confidence, field_confidence)`: `method` is `'llm'`; `confidence` the document's; `field_confidence` a `MAP` with one entry per value the model returned, keyed by its column path (`totals.payable`, `lines[3].net_amount`, 1-based) |

The `extraction` column exists only in a query with `llm := 'fallback'` (it is NULL on rows read from XML). A table
you stored with `CREATE TABLE … AS SELECT * FROM read_invoice(…, llm := 'fallback')` has it; one stored without
does not, so `INSERT INTO … SELECT *` between the two fails: name the columns, or `INSERT INTO … BY NAME`.

**Signs.** Amounts keep the sign printed on the page: a credit note printed with negative lines has negative lines
and totals. Two exceptions, so that the totals can be checked: an allowance or charge is the amount without its sign
(`is_charge` says whether it is subtracted or added, in the direction of the document), and `totals.prepaid` is the
amount already paid, without its sign, also when the page prints "-500,00". XML and EDI rows keep their signs as the
file writes them.

**Taxes other than VAT** (insurance tax, excise) have no column (EN 16931 has none). When the model reports such a tax,
the total with tax and the amount due are not checked (`map.totals_unchecked`) instead of failing.

A PDF the model reads as no invoice (a delivery note, a reminder) stays `unrecognised` with the info
`llm.not_an_invoice`.

## 3. What is sent, and when

The guarded helper process (the one that renders ZUGFeRD PDFs, with its own memory and time limits) inspects every
PDF **before** anything is sent: its size (at most 64 MiB), its page count (at most `llm_max_pages`, default 20) and
its text layer. A PDF it cannot inspect (no helper directory, a directory that does not allow programs to run, a
damaged PDF, a crash) is the error row `llm.inspect`, and a PDF over a limit `llm.limit`: neither is sent.

| `llm_input` | Sent to the provider |
|---|---|
| `'pdf'` (default) | **the whole PDF file**: also its other attachments, metadata, hidden text and layers |
| `'images'` | one PNG per page (at most 2000 px on the long edge) plus the text layer as marked data; nothing else of the file |

Use `'images'` when the PDF may carry content you do not want to hand over. The instructions to the model are fixed
and versioned (`extraction.prompt_version`); the PDF's content is passed as data, never as instructions.

**Privacy.** Whatever you send is processed by the provider under its terms and retention rules (OpenAI requests
carry `store: false`). Send only documents you may hand to that provider. `SET enable_external_access = false` makes
a query with `llm := 'fallback'` fail before anything is sent, also a prepared one.

**What was sent.** `CALL enable_logging('HTTP')` writes one entry per request to `duckdb_logs`: the address, the status
and the duration, never the key, the PDF or the answer.

## 4. Cost and limits

Every PDF without an e-invoice is one request, billed by the provider (pages and output tokens). There is **no cache**:
reading the same file again pays again. Store the results (section 6).

| Argument | Default | Means |
|---|---|---|
| `llm` | `'off'` | `'fallback'`: send a PDF without an e-invoice to the provider. Any other `llm_*` argument without it is an error |
| `llm_secret` | the only `datazoo_ai` secret of `SERVICE` `'gemini'` or `'openai'` | the secret to use, by name; its `SERVICE` picks the provider |
| `llm_model` | the release's model of the provider | the provider's model id |
| `llm_input` | `'pdf'` | `'pdf'` or `'images'` (section 3) |
| `llm_concurrency` | 4 | files read with the provider at the same time, 1 to 32 |
| `llm_timeout` | 300 | seconds per file, more than 0 and at most 86400: the inspection, the page images, every attempt and wait, reading the answer and rating it |
| `llm_max_pages` | 20 | 1 to 1000: a PDF with more pages, or with none, is `llm.limit` and is not sent |
| `llm_min_confidence` | 0.8 | 0 to 1: a value, or the document, rated below it gets `llm.low_confidence` |

A configuration problem stops a scan after one request: the first file goes alone, and when the provider refuses the
key (`llm.auth`), does not know the model (`llm.model`) or has no credit left (`llm.quota`), every other file of the
query is an error row with the same rule, "(not sent: an earlier file got …)", and is not sent. A rate limit
(`llm.rate_limit`) is retried up to three times; `llm.quota` never is. A request that may already be billed is never
sent again by itself: a lost connection or a time-out is an error row that says so. All rules: [guide 03](03-errors.md#llm-extraction).

## 5. Review the rows below the threshold

`extraction.confidence` is the lowest confidence of the booking fields: number, issue date, seller name, currency and
amount due (each counts as 0 when the model returned none, with the info `llm.missing`), and the seller's VAT id and
the tax total when present. A 0 % invoice (reverse charge, zero-rated supply) often prints no tax line: when every VAT
rate in the answer is 0 and the totals without and with tax are equal, the tax total is set to 0 (`llm.derived`),
rated by those two totals; it then counts in `extraction.confidence` like a tax total the model gave. A confidence is **consistency evidence, not a probability**: a value found in the PDF's
text layer and in totals that add up is rated high; a value not on the page (`llm.not_on_page`), failing a check (IBAN,
BIC, VAT id, code lists, issue date before due date, a minus on an allowance, charge or prepaid amount, which are
read without their sign) or in totals that do not add up is rated lower. Units, the payment means code and the type
code are mapped from words, not printed: they are rated 0.8, so at the default `llm_min_confidence` of 0.8 they do not
warn, and above it every line's unit warns. A scan has no text layer (`llm.no_text`): its values start lower. In the
pilot ([llm-pilot-v2.md](../dev/llm-pilot-v2.md), tuning invoices) 2 to 3 % of values rated 0.9 or higher on text
PDFs were still wrong (2.5 % with `gemini-4-hydrogen`, none on scans); on 104 held-back invoices the tuning never saw,
3.1 % (`gemini-4-hydrogen`, text PDFs), and 94.8 % of the values printed on the page were read right; on 24 real
mailbox invoices (booking fields only) 96.4 % were right (97.3 % with the 0 % tax rule) and 0.8 % of those rated 0.9
or higher were wrong. About a quarter
of the values rated 0.8 to 0.9 were wrong: the wrong values left at 0.9 are
mostly texts cut short or run on (an item name without its article number, a discount reason without its base),
which no check can see. Allowance and charge amounts are not summed against a stated allowance or charge total. A low rating is a reason to look; a high one is not proof. Values a forger printed consistently pass every check: **verify
the payment details of an extracted row independently before paying.**

The rows and values to look at:

```sql
-- requires: secret
SELECT filename, number, totals.payable, extraction.confidence,
       [w.location || ': ' || w.message FOR w IN warnings IF w.rule = 'llm.low_confidence'] AS check_these
FROM read_invoice('inbox/*.pdf', llm := 'fallback', ignore_errors := true)
WHERE status = 'extracted' AND extraction.confidence < 0.8
ORDER BY extraction.confidence;
```

A `llm.low_confidence` warning with a NULL location is about the whole document and names its lowest booking field.

## 6. Store the results, read only new files

Because there is no cache, keep what was extracted and read each file once. The anti-join reads only the files that
are not in the table yet (`read_invoice` takes a list of paths, so the new ones are passed as a list):

```sql
-- requires: secret
CREATE TABLE IF NOT EXISTS llm_invoices AS
SELECT * FROM read_invoice('inbox/*.pdf', llm := 'fallback', ignore_errors := true) LIMIT 0;

SET VARIABLE new_files = (
    SELECT coalesce(list(f.file), [])
    FROM glob('inbox/*.pdf') f
    ANTI JOIN llm_invoices i ON i.filename = f.file);

INSERT INTO llm_invoices BY NAME
SELECT * FROM read_invoice(getvariable('new_files'), llm := 'fallback', ignore_errors := true, allow_empty := true);
```

Rows with `status = 'error'` are stored too, so a file that failed is not sent again by the next run. To retry the
ones that can succeed later, delete them first: `DELETE FROM llm_invoices WHERE status = 'error' AND error.rule IN
('llm.timeout', 'llm.rate_limit', 'llm.http')`. After an `llm.quota`, add credit first.

[Example 15](../../examples/15_llm_fallback.sql) runs this end to end (it prints `SKIP` without a secret).
