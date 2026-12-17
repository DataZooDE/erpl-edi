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

## What is next

1. Gemini on the same tuning groups once its spending cap allows (`scripts/llm_pilot.py --provider gemini`).
2. The owner sets the acceptance target after that (decision recorded 2026-12-17).
3. Held-back groups and the acceptance run on the owner's invoices only after that.
