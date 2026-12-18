# LLM pilot v2: prompt invoice-v2 against invoice-v1 (OpenAI)

Pilot, not acceptance. Same 21 tuning groups, 16 with truth, 33 files, same scorer
(`scripts/llm_score.py`), model `gpt-6.1-terra`, two runs per mode, 198 requests per prompt
version, all HTTP 200, no 429s. v1 numbers are in [llm-pilot-v1.md](llm-pilot-v1.md).
Gemini is not measured yet (the provider's spending cap refuses every request).

## Accuracy (weighted 1/|group|, bootstrap 95 % over groups)

| Mode | All fields v1 → v2 | Lines v1 → v2 | Booking fields v1 → v2 | Reads with every booking field correct (v2, Wilson 95 %) |
|---|---|---|---|---|
| stripped, `pdf` | 91.9 → **93.0 %** [89.8, 96.1] | 86.6 → 89.2 % | 97.3 → 97.3 % | 52 / 66 = 78.8 % [67.5, 86.9] |
| stripped, `images` | 91.2 → **92.5 %** [89.5, 95.5] | 86.6 → 88.9 % | 98.2 → 97.7 % | 53 / 66 = 80.3 % [69.2, 88.1] |
| scan, `images` | 90.7 → **91.9 %** [88.8, 95.4] | 85.9 → 89.6 % | 97.7 → 98.2 % | 54 / 66 = 81.8 % [70.9, 89.3] |

- **Booking fields are right against the printed page.** As in v1, every booking value scored wrong comes
  from files whose XML differs from what the page prints (for example a seller name with an added
  "SARL", or GLN lines inside the XML name). The "every booking field correct" rate therefore measures
  XML-vs-page drift on this corpus more than the model; the acceptance run on real invoices annotates
  against the page.
- **Lines improved** with the neutral unit description and the sign rules.
- **Allowance amounts** are returned as magnitudes in v2 (`is_charge` carries the direction), and the
  scorer compares them with the signed XML value. Part of the remaining allowance "errors" on credit
  notes are that convention, not a misread.
- **Hallucinations** stay rare: 0.4–0.5 % of extracted values (v1: 0.2–0.3 %).
- **Run-to-run agreement** 98.3–99.8 % of cells; booking fields identical in 32–33 of 33 files.
- **Latency** p50 about 14 s, p95 about 28 s per file. **Tokens** about 9.6 k in and 0.9 k out per read.

## Is confidence informative?

| stripped, `pdf` | v1 | v2 |
|---|---|---|
| Documents at confidence 0.3 (all booking fields correct) | 25 (20) | 2 (2) |
| `llm.low_confidence` on correct values | 5.6 % | 3.0 % |
| `llm.low_confidence` on wrong values | 25.4 % | 5.1 % |
| `llm.not_on_page` on correct / wrong values | 2.1 % / 5.9 % | 2.1 % / 5.1 % |
| Field accuracy at confidence ≥ 0.9 | 95.1 % (n 3299) | 94.7 % (n 3446) |

The sign rules removed almost all false totals failures, so confidence no longer raises false alarms.
It also catches few of the remaining errors: those are plausible values that differ from the XML truth
(longer or shorter reason texts, terms with or without dates), which no text-layer or arithmetic check
can see. Confidence is useful for what it checks (arithmetic, check digits, values absent from the
page) and should be described that way in guide 10; it is not a probability of correctness.

Scans: no text layer, so values sit at 0.8 and only arithmetic lowers them; 92.4 % of the 0.8 values
are correct (v1: 92.4 %).

## Gemini on the same groups (2026-12-18)

`gemini-3.8-flash`, prompt invoice-v2, the same 33 tuning files and three modes, two runs each, 198 requests, all
HTTP 200, no 429. Scored with OpenAI v2 in one report (`uv run --script scripts/llm_score.py --run
build/llm-pilot/openai-v2 --run build/llm-pilot/gemini-v2`).

| Mode | Gemini all fields | OpenAI all fields | Gemini, truth on page | OpenAI, truth on page | Gemini every booking field | OpenAI every booking field |
|---|---|---|---|---|---|---|
| pdf | 93.9 % [91.1, 96.6] | 93.0 % [89.8, 96.1] | 96.3 % | 95.6 % | 52 / 66 | 52 / 66 |
| stripped images | 93.0 % [90.1, 96.0] | 92.5 % [89.5, 95.5] | 95.6 % | 95.1 % | 54 / 66 | 53 / 66 |
| scan images | 93.3 % [90.7, 96.0] | 91.9 % [88.8, 95.4] | 96.0 % | 94.6 % | 51 / 66 | 54 / 66 |

- The providers are equal within the intervals. Gemini misses fewer values (42 to 53 missing cells against 104 to
  114) and has as few hallucinations (0.4 %).
- Gemini is slower at the tail: p50 20 to 25 s, p95 109 to 123 s per file; OpenAI p50 12 to 15 s, p95 21 to 28 s.
  Gemini spends thinking tokens (out about 1,000 per read; in 2,600 to 5,200, against OpenAI's 9,500 to 10,600).
- Confidence works the same way: Gemini fields at 0.9 or more are 98.5 % correct (n = 791, scan), at 0.8 to 0.9
  92.6 %.
- The weakest fields are the same as OpenAI's: allowance sign and reason text, Rec 20 units (H87 against C62),
  `sales_order_reference`, `payment.reference`.

## The target and the default model (owner, 2026-12-18)

Acceptance target for the held-back groups and the owner's invoices: field accuracy where the truth is printed on
the page at least 95 %, fields rated 0.9 or higher at least 97 % correct, at most 1 % hallucinations. Default model:
`gemini-4-hydrogen`, measured the same way (198 requests, all HTTP 200):

| Mode | all fields | truth on page | every booking field | p50 / p95 per file | tokens in / out per read |
|---|---|---|---|---|---|
| pdf | 91.8 % [88.2, 95.8] | 94.4 % | 52 / 66 | 12.6 s / 26.1 s | 8,021 / 866 |
| stripped images | 92.3 % [88.8, 96.1] | 95.0 % | 52 / 66 | 13.0 s / 21.7 s | 9,368 / 840 |
| scan images | 92.5 % [88.8, 96.0] | 95.3 % | 52 / 66 | 13.4 s / 25.9 s | 8,149 / 879 |

Equal to Flash and OpenAI within the intervals; as fast as OpenAI, five times faster than Flash at p95; two to three
times Flash's input tokens. (Scored before the scorer fix below; with it, 95.3 / 95.8 / 96.2 % on the page.)

## Scorer: unsigned fields by magnitude (2026-12-18)

The prompt asks for allowance and charge amounts, their totals and the prepaid amount without their sign
(`edi_llm.cpp`); the truth is the XML, which keeps a correction's minus (-0.10 where the model answers 0.10, as asked).
The scorer counted those answers wrong. `scripts/llm_score.py` now scores these four fields one-sided: the answer
keeps its sign (no answer of the three runs has a minus on them), the truth is read in the document's direction (the
sign of its line total), so the asked 0.10 matches a correction's -0.10, and an XML allowance of -0.10 on a positive
invoice (it adds) matches nothing (tests in `scripts/test_llm_score.py`, which also pin the scorer's and the rater's
list of these fields to the prompt's). Every number below is scored that way; the tables above were scored before and
are about 1 point low for documents with allowances.

## Confidence calibrated (2026-12-18)

Before: fields rated 0.9 or higher on text PDFs were 95.3 to 96.1 % correct (100 % on scans). The largest share of the
confident errors were codes mapped from words and rated 1.0 (units C62 read as H87, means code 30 as 58, type 380 for
a correction 384). Changed in `edi_llm_confidence.cpp`, red/green:

- units, means code and type code are rated 0.8, never looked up (a short code matches any number: "30" stands on the
  akretion page only in "paiement 30 jours net");
- a minus on a value asked for without its sign counts one failed check, for that value only.

Not checked: the amounts behind a stated allowance or charge total are not summed against it (nor does the reader's
totals check); a wrong amount there keeps its rating. A first version also lowered every operand of a totals relation that held only as magnitudes; the crew review showed
that it rated down credit notes answered exactly as the prompt asks (the totals check reads the unsigned fields in the
document's direction), and that the gain it seemed to bring was the scorer's sign mismatch above. It was removed.

Re-scored without new requests (`scripts/llm_pilot.py --rescore RUN`: the run's stored answers read again by the new
build; with the old build all 198 rows come out identical; the values are unchanged in all 594 rows). Fields rated
0.9 or higher, share correct and their number, before and after:

| Model, mode | before | after | n before | n after |
|---|---|---|---|---|
| gemini-4-hydrogen, pdf | 95.8 % | 97.5 % [96.9, 98.0] | 3,471 | 3,225 |
| gemini-4-hydrogen, stripped images | 95.9 % | 97.6 % [97.0, 98.1] | 3,478 | 3,233 |
| gemini-4-hydrogen, scan images | 100 % | 100 % [99.5, 100.0] | 801 | 801 |
| gemini-3.8-flash, pdf | 95.5 % | 97.1 % [96.4, 97.6] | 3,508 | 3,263 |
| gemini-3.8-flash, stripped images | 95.3 % | 96.9 % [96.3, 97.5] | 3,509 | 3,262 |
| gpt-6.1-terra, pdf | 96.1 % | 97.9 % [97.3, 98.3] | 3,446 | 3,200 |
| gpt-6.1-terra, stripped images | 95.8 % | 97.5 % [96.9, 98.0] | 3,443 | 3,197 |

About 245 values per mode (the mapped codes) moved from 0.9 or higher to 0.8; those rated 0.8 to 0.9 on text PDFs
are 73 to 75 % correct, so the rating separates them. The confident errors left are mostly texts cut short or run on
(item names without their article number, discount reasons without their base). These numbers are fitted on the
tuning groups.

`gemini-4-hydrogen` against the owner's target, on the tuning groups: values printed on the page 95.3 % (pdf), 95.8 %
(stripped images), 96.2 % (scans), target 95 %; rated 0.9 or higher 97.5 / 97.6 / 100 %, target 97 %;
hallucinations 0.4 to 0.5 %, target at most 1 %. All three met; the held-back run says whether they hold.

## Held-back run (2026-12-18)

The owner's choice: `gemini-4-hydrogen`, stripped PDFs with `llm_input 'pdf'`, one run. 46 held-back groups with
truth, 104 files (at most 4 per group, seeded as for tuning), the release v2026.12.18 build; truth and stripped files
made for this run only (`llm_truth.py --part held`, `llm_derive.py --part held --kinds stripped`, under `build/`,
never in `split_v1.csv`), sent by `llm_pilot.py --held`. 104 requests, all HTTP 200, every file extracted.

| Measure | held back | tuning (same mode) | target |
|---|---|---|---|
| values printed on the page, correct | 94.8 % (5,521 cells) | 95.3 % | at least 95 % |
| all fields, weighted | 91.6 % [88.2, 94.5] | 92.6 % | |
| fields rated 0.9 or higher, correct | 96.9 % [96.4, 97.4] (n 5,190) | 97.5 % | at least 97 % |
| the same, truth printed on the page | 98.4 % (n 5,087) | 98.3 % | |
| hallucinations | 0.5 % | 0.5 % | at most 1 % |
| every booking field correct | 84 / 104 = 80.8 % [72.2, 87.2] | 52 / 66 | |
| p50 / p95 per file | 12.5 s / 20.4 s | 12.6 s / 26.1 s | |

Two of the three targets are missed narrowly (94.8 against 95, 96.9 against 97), the hallucination target is met.
Of the 159 confident errors, 103 cells have a truth the page does not print, and are 25 % correct: the XML and the
page disagree (37 of them in one sample, `corpus-zf2/correct/PHP_@gpFacturX/sample_inofficial_20190125_atgp_factur-x_v_1_0.pdf`);
where the truth is printed, confident values are 98.4 % correct. The weakest fields are references
(`sales_order_reference` 1 of 19, `payment.reference` 56 %), units (73 %) and payment terms (82 %).

## Acceptance on the owner's invoices (2026-12-18)

ADR 0010, "Acceptance". 24 text PDFs of the owner's mailbox (15 sellers: SaaS, telecom, hotel, hardware, own outgoing
invoices; at most 4 per seller, seeded), none with an embedded invoice. Truth: the seven booking fields, drafted from
the page text (not by the extraction model), checked and approved by the owner, then frozen (SHA-256 kept with it);
ambiguous cells (a brand and a legal seller name, no tax line printed) set aside: 143 cells scored, 16 set aside, 9
absent. Files, truth and results stay outside the repository (`llm_pilot.py --acceptance DIR`,
`llm_score.py --acceptance DIR`); sent to Gemini only, as the owner decided. `gemini-4-hydrogen`, `llm_input 'pdf'`,
one run, release v2026.12.18: 24 requests, all HTTP 200, every file extracted.

| Measure | owner's invoices | target |
|---|---|---|
| booking values printed on the page, correct | 96.4 % (127 cells) | at least 95 % |
| booking values rated 0.9 or higher, correct | 99.2 % (n 120) | at least 97 % |
| hallucinations | 0 of 138 | at most 1 % |
| every booking field correct | 18 / 24 = 75.0 % [55.1, 88.0] | |
| p50 / p95 per file | 11.9 s / 32.5 s | |

The six misses: three tax totals left empty on 0 % reverse-charge invoices (the model gives no tax total where the
page prints none, only a 0 % rate), an invoice number missing where the page prints only an order number, a payable
missing where the page says "amount paid", and a seller name with the account handle printed next to it (rated 1.0,
the one confident miss). The five missing values lower the document confidence (0.5 and 0.0), so those rows are
flagged for a person. Open: a 0 % VAT breakdown without a tax total could be read as tax 0.

**After the 0 % tax rule** (`llm.derived`, the gap above), the stored answers read again offline with the new build
(`llm_pilot.py --acceptance DIR --rescore RUN_ID --run-id NEW_ID --send`, nothing sent): only the three tax totals change, from NULL to 0, all three
right; booking values on the page 97.3 %, every booking field correct 21 / 24, rated 0.9 or higher 99.2 % (n 123),
no hallucinations. The tuning and held-back answers re-read the same way are unchanged (no answer meets the rule).

## Decision

The owner's decision (2026-12-18): with the 0 % tax rule the extraction leaves preview.
