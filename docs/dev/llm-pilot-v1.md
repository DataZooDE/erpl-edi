# LLM extraction: pilot measurement v1 (ADR 0010)

**This is a pilot.** It informs the owner; it does not accept anything (ADR 0010, "Measurement"). It ran on the
*tuning* quarter of the existing test corpora, whose invoices are generator samples (Mustang, intarsys, symtrax,
FNFE, akretion), not real inbound mail. The held-back groups were not touched: no derivative was made of them and
nothing of them was sent. The acceptance run on the owner's invoices is still to come.

Run `openai-v1`, 2026-12-17: provider **OpenAI**, model **gpt-6.1-terra** (the extension's default; every answer
reports that model), extension binary SHA-256 `0ece51c1c08edbce…` (build of 13:57, copied to
`build/llm-pilot/` before the run). Gemini was not called; the same scripts run it with `--provider gemini`.

## Set-up

| Step | Script | Output |
|---|---|---|
| Split | `scripts/llm_split.py` (invariants: `scripts/test_llm_split.py`, in `make process_tests`) | `test/data/llm/split_v1.csv` |
| Derivatives, tuning groups only | `scripts/llm_derive.py` | `build/llm-pilot/derived/{stripped,scan}/` |
| Truth | `scripts/llm_truth.py` (`codegen/golden_terms.py` × `read_invoice` on the originals) | `build/llm-pilot/truth/` |
| Live reads | `scripts/llm_pilot.py --send` | `build/llm-pilot/openai-v1/` |
| Scoring | `scripts/llm_score.py` (unit tests: `scripts/test_llm_score.py`, in `make process_tests`) | this report |

**Corpus and split.** There are 219 PDFs under `test/data/committed` and `test/data/external`: 218 originals plus
the committed stripped fixture. ADR 0010 says 227 PDFs; 8 of them cannot be found (see "Differences from the
ADR"). The other counts match the ADR exactly. `read_invoice` reads **207** PDFs as invoices (11 are plain PDFs,
mostly attachments of the Mustang samples). They form **76 groups**, keyed by (number, seller name, amount
payable). The largest group has 23 files. The split was stratified by source family (the family most of a group's
files come from), seed 20261217, a quarter rounded half up per family:

| Family | Groups | Tuning |
|---|---|---|
| akretion | 1 | 1 (forced, see below) |
| corpus (committed) | 2 | 1 |
| corpus-zf1 | 14 | 4 |
| corpus-zf2 | 31 | 8 |
| mustang-zf252 | 28 | 7 |
| **total** | **76** | **21** (55 held back) |

The tuning groups hold 64 original files. Each original has a stripped derivative and a scan derivative, so the
split has 64 + 64 + 64 tuning rows and 143 held-back originals (335 rows). All 64 strips passed three checks: no
e-invoice attachment is left, `read_invoice` gives `format = 'none'`, and the `pdftotext` text is unchanged. All 64
scans passed theirs: `format = 'none'`, no text, and the same page count as the original. A second run of
`llm_derive.py` gives the same bytes, so the hashes in `split_v1.csv` are stable.

**Truth.** Of the 64 tuning originals, 54 have truth (2,922 scored cells). Ten have none:
- six ZUGFeRD 1.0 files: `golden_terms.py` refuses the `CrossIndustryDocument` root;
- three EXTENDED *Rechnungskorrektur* files: `golden_terms.py` stops at "invoiced_object.id has 2 values";
- `wrongFilename.pdf`: its attachment name is not one that `golden_terms` recognises.

This leaves 5 of the 21 tuning groups without any truth (the ZF1-only groups); 16 groups can be scored.
`golden_terms` and `read_invoice` disagree on exactly one cell, which is set aside: `despatch_advice_reference` of
`X16_02_Rechnung_für_Storno_Gutschrift__fx.pdf` (golden_terms NULL, read_invoice `8133430695`).

**What was sent.** At most 4 originals per group (seeded choice), to keep within the budget, so **33 files in
16 groups**. Each file was sent as:
- stripped, `llm_input 'pdf'`;
- stripped, `llm_input 'images'`;
- scan, `llm_input 'images'`.

Each combination ran twice, so **198 requests** went to OpenAI: 66 per mode, 33 files per mode and run. All 198
answered HTTP 200; there were no retries, no 429s and no error rows. The budget file
(`build/llm-pilot/budget.json`) reads 198 of 400. Each file was read by its own `read_invoice` call, with four
calls at once (`llm_concurrency := 4`). The provider therefore saw at most 4 requests in flight, and every request,
its latency and its token count belong to exactly one file.

**Weights.** Each read counts 1 / (files of its group in the configuration × 2 runs), so each group counts once.
The intervals are a bootstrap over groups (2,000 resamples) for rates and Wilson 95 % for document counts. With
16 groups the intervals are wide.

## Headline (per input mode)

| Mode | Field accuracy, all scored paths [bootstrap 95 %] | …where the truth value is printed on the page | Booking-field accuracy | Reads with every booking field correct [Wilson 95 %] | Hallucination rate | Latency p50 / p95 per file | Tokens in / out per read | Run-to-run agreement (cells) |
|---|---|---|---|---|---|---|---|---|
| stripped, `pdf` | 91.9 % [88.9, 94.7] | 94.7 % | 97.3 % | 52 / 66 = 78.8 % [67.5, 86.9] | 0.2 % (8 / 3,712) | 15.9 s / 22.9 s | 9,243 / 870 | 99.1 %, booking identical 33 / 33 |
| stripped, `images` | 91.2 % [88.3, 94.3] | 93.9 % | 98.2 % | 54 / 66 = 81.8 % [70.9, 89.3] | 0.2 % (9 / 3,710) | 13.1 s / 22.6 s | 10,330 / 837 | 99.0 %, booking identical 33 / 33 |
| scan, `images` | 90.7 % [87.7, 93.8] | 93.5 % | 97.7 % | 53 / 66 = 80.3 % [69.2, 88.1] | 0.3 % (12 / 3,700) | 15.5 s / 28.5 s | 9,354 / 920 | 98.9 %, booking identical 32 / 33 |

Tokens over the whole run: 1,909,230 input, 173,376 output (26,918 of them reasoning), 2,082,606 total. The cost is
not computed: the repository has no price list for gpt-6.1-terra. Price these token counts by hand.

**The booking-field misses are truth artefacts, not misreads.** All 13 to 14 booking cells counted wrong per mode
come from 7 files. Each was checked by hand against the page text, and in every case the model's value is what the
page prints, while the XML differs:
- `seller.name`: the XML says `Au bon moulin`, the page prints `Au bon moulin SARL` (4 FNFE files);
- `seller.name`: the XML says `GLN 4333741000005\nLief-Nr: 549910\nMUSTERLIEFERANT GMBH`, the page prints
  `MUSTERLIEFERANT GMBH` (2 intarsys/symtrax BASIC *Rechnungskorrektur*);
- `number`: the XML says `210111 mit LV`, the page prints "Nr. 210111 mit LV vom 30.05.2026" (Mustang X03).

Measured against the page rather than the XML, every booking field of every read was right in all three modes. The
pilot cannot claim this as a rate, because the truth is the XML. The acceptance set, annotated against the
rendered pages, will settle it.

## Is the confidence informative?

At field level it is, but only weakly. At document level it is not, on this corpus.

- **Field confidence buckets** (stripped, `pdf`):
  - [0.9, 1.0]: 95.1 % correct (n = 3,299);
  - [0.5, 0.8): 76.6 % (n = 111);
  - [0.3, 0.5): 79.7 % (n = 128).

  Stripped `images` looks the same. For scans, almost everything sits in [0.8, 0.9) at 92.4 % (n = 2,692), and
  [0.9, 1.0] is 100 % (n = 681, totals relations that hold). No bucket below 0.3 was populated in any mode.
- **`llm.low_confidence`** (stripped, `pdf`) fired on:
  - 25 % of the wrong values (52 / 205);
  - 5.6 % of the correct ones (187 / 3,325).

  Three wrong values in four are not flagged, and four of five flags are on correct values. On scans it fired on
  17 % of wrong values and 3.6 % of correct ones.
- **`llm.not_on_page`** fired on 5.9 % of wrong values and 2.1 % of correct ones (`pdf`). It never fires on scans,
  which have no text layer.
- **Document confidence** is bimodal: 1.0 or 0.3. In the 0.3 bucket, 20 of 25 reads (`pdf`) had every booking
  field correct; in the ≥ 0.9 bucket, 32 of 41. The 0.3 comes from failed totals relations, and on this corpus
  those failures come from sign conventions and an unmodelled tax, not from misreads (see the next section). A low
  document confidence therefore does not predict a wrong booking field here. Every document bucket has n < 30.

## Problems found in our extraction and confidence code

Line numbers are at HEAD `3ec7165`.

1. **Sign conventions break the totals check on credit notes and prepayments.**
   - `src/edi/edi_llm.cpp:667` tells the model allowance amounts are "always positive". The model obeys: on the
     *Rechnungskorrektur* samples (negative lines and totals) it returns `0.10`, where the XML has `-0.10`. Then
     `CheckTotals` (`src/edi/edi_map_common.cpp:571-585`) computes `base - allowances + …` = −9.25 against the
     printed −8.79 and reports `map.totals`. Every value in the relation is capped at 0.3
     (`src/edi/edi_llm_confidence.cpp:563-564`).
   - `totals.prepaid` ("Amount already paid", `edi_llm.cpp:690`) does not say which sign. The model returns the
     printed `-1059.74` / `-500.00`, so the payable relation (`edi_map_common.cpp:599-605`) fails on correct
     invoices (*negativePaymentDue*, *Fremdwaehrung*).

   Each run has 12 reads at document confidence 0.3. Eight of them fail only through these signs (6
   *Rechnungskorrektur*, 2 *negativePaymentDue*). Three *Fremdwaehrung* reads fail the with-tax relation, for a
   reason not analysed here; two of them also fail the payable relation through the prepaid sign. The twelfth is item 2. The
   two sign rules also cause most of the allowances and prepaid misses in the worst-field lists. Fix: state the
   sign rule for credit notes and prepayments in the schema descriptions, or normalise signs before the check.
2. **An unmodelled tax fails the payable relation.** `E14_01_Kraftfahrversicherung` carries insurance tax
   (Versicherungssteuer). Payable 440.00 against total with tax 220.00 fails, although both values are read right.
   There is no output field for a non-VAT tax, so the relation cannot hold. Consider marking the relation
   unchecked when the text names another tax.
3. **The unit description biases the model.** `lines[].unit` (`edi_llm.cpp:697`) offers "H87 piece" as the
   example. The model maps "Stück"/"pcs" to `H87`, but the samples' XML uses `C62` ("one"). That gives 54 % on 132
   cells, and the inferred `H87`/`LTR` are also most of the "hallucinations" below. Either list `C62` beside `H87`,
   or score units by equivalence class; this is a judgement call for the owner.
4. **Scans are never flagged as low confidence.** For a value without a text layer, `kEvidenceNoText = 0.8`
   (`src/edi/edi_llm_confidence.hpp:41`) equals the default `llm_min_confidence` of 0.8. The test `c <
   min_confidence` (`edi_llm_confidence.cpp:579`) is then false for every unverified scan value; only failed
   checks or totals flag one. On scans, 2,692 of 3,531 judged values sit at exactly 0.8, with 7.6 % of them wrong.
   Fix: either a no-text evidence below the default threshold, or a threshold above 0.8.
5. **Document confidence ignores booking fields that were not extracted.** `out.document` is the minimum over the
   booking fields that are present (`edi_llm_confidence.cpp:585-594`). A read that misses `seller.vat_id` or
   `totals.tax` entirely keeps confidence 1.0. This happened on no booking field in this run (no booking value was
   missing), but the rule does not match ADR 0010 decision 9's "minimum over the booking fields".

Hallucinations were rare: 8 to 12 values per mode (0.2–0.3 %). Most are codes the model inferred that are not
printed literally: `lines[].unit` `LTR`/`H87`, `payment.means_code` `58`. The scorer cannot tell those from
invented values, because codes are compared exactly with the page text. The rest are e-mail addresses with scan
or OCR damage (`contact@megustaoIive.es`, `max.must er@…`), and one address the XML lacks
(`max.muster@musterlieferant.de`).

## Differences from the ADR, and what could not be followed

- **227 PDFs.** The repository holds 219 PDFs under committed + external (218 originals + 1 stripped fixture). Even
  with `test/data/debris` (3) the total is 222. The ADR's 207 invoices and 76 groups are reproduced exactly, so the
  8 extra PDFs never reached the invoice count. They may have been counted in another checkout or under another
  directory; `scripts/llm_split.py` prints its own count.
- **Group key.** The key (number, seller, payable) comes from `read_invoice` on the originals, because
  `golden_terms.py` cannot read the ZF1 files. The grouping therefore rests on our XML reader, not on the
  independent oracle. It only groups; it scores nothing.
- **A held-back group was impossible for akretion.** Its stripped file is committed, and the CI recordings already
  sent it to OpenAI (pdf and images). `llm_split.py` therefore always puts a group with a committed derivative in
  the tuning split, and the invariant test enforces this.
- **`qpdf --list-attachments` empty** is not achievable with `erpl-edi-llmtools strip`, which removes only the
  invoice attachment (by design). The akretion strip keeps `Bon_de_livraison.pdf`, which is sent with
  `llm_input 'pdf'`. The check was relaxed to "no e-invoice attachment left", and other attachments are listed.
- **Not every file was sent.** At most 4 files per group were sent (the 23-file group alone would have taken 138
  of the 400 requests). The weights (1 / files sent of the group) keep the ADR's one-vote-per-group rule.
- **Truth is the XML, not the page.** 6.7 % of truth cells (244 of 3,646 per mode) are not found in the page text,
  for example address line 2 or invoice-level notes. The "printed" column restricts accuracy to cells whose truth
  value the scorer finds on the page.
- **Cost** needs a price list the repository does not have (see above).
- **Not covered:** the FATURA out-of-distribution run, and the hostile-PDF outcomes (reported separately per
  decision 14).

## Reproduce

```
uv run --script scripts/llm_split.py            # writes test/data/llm/split_v1.csv; --check compares
python3 -I scripts/test_llm_split.py
uv run --script scripts/llm_derive.py           # tuning derivatives into build/llm-pilot/derived
uv run --script scripts/llm_split.py            # adds their rows (same bytes as committed)
uv run --script scripts/llm_truth.py
uv run --script scripts/llm_pilot.py --plan     # then: --send [--provider gemini]
uv run --script scripts/llm_score.py --run build/llm-pilot/<run-id> --md OUT.md --json OUT.json
```

## Detail per configuration

Generated by `scripts/llm_score.py` from `build/llm-pilot/openai-v1/results.jsonl`. Each worst field lists up to
3 examples: file, truth (from the XML), and extracted value.

### openai / gpt-6.1-terra / scan / llm_input 'images'

33 files in 16 groups, runs 1, 2: 66 reads, 66 HTTP requests (status {'200': 66}), 429s: 0; error rows: none.

| Path family | Field accuracy, weighted [95 % bootstrap over groups] | cells | correct | wrong | missing | accuracy, truth printed on the page (cells) |
|---|---|---|---|---|---|---|
| header | 93.6 % [89.3, 97.7] | 448 | 427 | 5 | 16 | 97.6 % (402) |
| parties | 94.4 % [89.5, 98.5] | 824 | 785 | 35 | 4 | 95.2 % (818) |
| payment | 86.7 % [76.8, 95.3] | 126 | 103 | 17 | 6 | 90.8 % (114) |
| allowances | 87.6 % [67.9, 98.5] | 320 | 254 | 66 | 0 | 89.5 % (306) |
| vat | 97.0 % [93.9, 100.0] | 410 | 404 | 6 | 0 | 97.0 % (410) |
| totals | 91.0 % [83.7, 96.6] | 462 | 419 | 26 | 17 | 92.6 % (458) |
| lines | 85.9 % [80.3, 91.7] | 1056 | 895 | 77 | 84 | 90.8 % (894) |
| booking | 97.7 % [94.6, 100.0] | 460 | 447 | 13 | 0 | 98.2 % (450) |
| all | 90.7 % [87.7, 93.8] | 3646 | 3287 | 232 | 127 | 93.5 % (3402) |

- Every booking field correct: 53 / 66 reads = 80.3 % [69.2, 88.1] (Wilson 95 %); group-weighted 84.4 % [62.5, 100.0] (bootstrap).
- Line count right: 60 / 66 = 90.9 % [81.6, 95.8].
- Hallucinations: 12 of 3700 extracted values = 0.3 %; unscored extras (truth NULL, value in the text): 169.
- Latency per file: p50 15.5 s, p95 28.5 s; per HTTP request p50 15.2 s, p95 28.2 s.
- Tokens per read: 9354 in, 920 out (total 617386 in, 60742 out).
- Run-to-run agreement: 98.9 % of 1853 extracted cells equal in both runs; booking fields identical in 32 / 33 files.

| Field confidence | n | accuracy [Wilson 95 %] |
|---|---|---|
| [0.0, 0.3) | 0 (n < 30) | n/a |
| [0.3, 0.5) | 158 | 74.7 % [67.4, 80.8] |
| [0.5, 0.8) | 0 (n < 30) | n/a |
| [0.8, 0.9) | 2692 | 92.4 % [91.4, 93.4] |
| [0.9, 1.0] | 681 | 100.0 % [99.4, 100.0] |

| Document confidence | n | every booking field correct |
|---|---|---|
| [0.0, 0.3) | 0 (n < 30) | 0 |
| [0.3, 0.5) | 27 (n < 30) | 20 |
| [0.5, 0.8) | 0 (n < 30) | 0 |
| [0.8, 0.9) | 39 | 33 |
| [0.9, 1.0] | 0 (n < 30) | 0 |

| Rule fired on | correct | wrong | hallucination |
|---|---|---|---|
| `llm.not_on_page` | 0 / 3287 (0.0 %) | 0 / 232 (0.0 %) | 0 / 12 (0.0 %) |
| `llm.low_confidence` | 118 / 3287 (3.6 %) | 40 / 232 (17.2 %) | 0 / 12 (0.0 %) |

Worst fields (at least 5 truth cells):

- `sales_order_reference`: 20.0 % (2 / 10 cells)
  - `test/data/external/mustang-zf252/4. EXTENDED/X16_Stornogutschrift_zur_Rechnung/X16_01_Stornogutschrift_zu_RE_fx.pdf`: truth '0717975543', extracted None
  - `test/data/external/mustang-zf252/4. EXTENDED/X16_Stornogutschrift_zur_Rechnung/X16_02_Rechnung_für_Storno_Gutschrift__fx.pdf`: truth '2251401884', extracted None
  - `test/data/external/mustang-zf252/4. EXTENDED/X01_Dauermietrechnung_u_Nebenkostenabrechnung/X01_01_600700800900_Dauermietrechnung_unbefristet__fx.pdf`: truth '2159999999', extracted None
- `buyer.contact.email`: 44.4 % (2 / 6 cells)
  - `test/data/external/corpus-zf2/fail/FNFE-factur-x-examples/Facture_UE_EN16931.pdf`: truth 'pedro@megustaolive.es', extracted 'contact@megustaolive.es'
  - `test/data/committed/akretion/pdf/invoice_EN16931.pdf`: truth 'buyer@buyer.com', extracted 'me@buyer.com'
- `lines[].unit`: 54.0 % (72 / 132 cells)
  - `test/data/external/corpus-zf2/correct/intarsys/EN16931/zugferd_2p0_EN16931_Innergemeinschaftliche_Lieferungen.pdf` [1]: truth 'C62', extracted 'H87'
  - `test/data/external/corpus-zf2/correct/symtrax/Beispiele/EXTENDED/zugferd_2p1_EXTENDED_InnergemeinschLieferungMehrereBestellungen.pdf` [1]: truth 'C62', extracted 'H87'
  - `test/data/external/corpus-zf2/correct/symtrax/Beispiele/EN16931/zugferd_2p1_EN16931_Einfach_negativePaymentDue.pdf` [1]: truth 'C62', extracted 'H87'
- `vat_breakdown[].exemption_reason`: 61.3 % (20 / 26 cells)
  - `test/data/external/mustang-zf252/3. EN16931/E14_Kraftfahrversicherung/E14_01_Kraftfahrversicherung_fx.pdf` [1]: truth 'Umsatzsteuerbefreit nach $4 Nr. 10a UStG', extracted 'Umsatzsteuerbefreit nach §4 Nr. 10a UStG'
  - `test/data/external/corpus-zf2/correct/intarsys/EN16931/zugferd_2p0_EN16931_Haftpflichtversicherung_Versicherungssteuer.pdf` [1]: truth 'Umsatzsteuerbefreit nach $4 Nr. 10a UStG', extracted 'Umsatzsteuerbefreit nach §4 Nr. 10a UStG'
  - `test/data/committed/akretion/pdf/invoice_EN16931.pdf` [2]: truth 'DEBOURS', extracted 'VATEX-EU-79-C DEBOURS'
- `allowances_charges[].amount`: 64.5 % (28 / 64 cells)
  - `test/data/external/corpus-zf2/correct/symtrax/Beispiele/EN16931/zugferd_2p1_EN16931_Rechnungskorrektur.pdf` [1]: truth '-0.10', extracted '0.1000'
  - `test/data/external/mustang-zf252/2. BASIC/B02_Rechnungskorrektur/B02_01_Rechnungskorrektur_fx.pdf` [1]: truth '-0.15', extracted '0.1500'
  - `test/data/external/mustang-zf252/3. EN16931/E20_Rechnungskorrektur/E20_01_Rechnungskorrektur_fx.pdf` [1]: truth '-0.10', extracted '0.1000'
- `totals.allowances`: 69.2 % (28 / 48 cells)
  - `test/data/external/corpus-zf2/correct/symtrax/Beispiele/EN16931/zugferd_2p1_EN16931_Rechnungskorrektur.pdf`: truth '-0.23', extracted '0.2300'
  - `test/data/external/mustang-zf252/2. BASIC/B02_Rechnungskorrektur/B02_01_Rechnungskorrektur_fx.pdf`: truth '-0.23', extracted '0.2300'
  - `test/data/external/mustang-zf252/3. EN16931/E20_Rechnungskorrektur/E20_01_Rechnungskorrektur_fx.pdf`: truth '-0.23', extracted '0.2300'
- `payment.terms`: 69.2 % (18 / 28 cells)
  - `test/data/external/corpus-zf2/correct/intarsys/EXTENDED/zugferd_2p0_EXTENDED_Fremdwaehrung.pdf`: truth 'Zahlbar ohne Abschlag bis\nZahlbar mit 2% Skonto bis', extracted 'Zahlbar ohne Abschlag bis 20.11.2018; Zahlbar mit 2% Skonto bis 14.11.2018'
  - `test/data/external/corpus-zf2/correct/symtrax/Beispiele/EXTENDED/zugferd_2p1_EXTENDED_Fremdwaehrung.pdf`: truth 'Zahlbar ohne Abschlag bis\nZahlbar mit 2% Skonto bis', extracted 'Zahlbar ohne Abschlag bis 20.11.2018; Zahlbar mit 2% Skonto bis 14.11.2018'
  - `test/data/external/mustang-zf252/4. EXTENDED/X07_Fremdwaehrung/X07_01_Fremdwaehrung_fx.pdf`: truth 'Zahlbar ohne Abschlag bis\nZahlbar mit 2% Skonto bis', extracted 'Zahlbar ohne Abschlag bis 31.12.2025; Zahlbar mit 2% Skonto bis 14.12.2025'
- `seller.contact.email`: 72.4 % (12 / 16 cells)
  - `test/data/committed/akretion/pdf/invoice_EN16931.pdf`: truth 'seller@seller.com', extracted 'moi@seller.com'
  - `test/data/external/mustang-zf252/4. EXTENDED/X03_Abschlagsrechnung_SubInvoiceLine_u_LV_Nr/X03_01_Abschlagsrechnung_SubInvoiceLine_u_LV_Nr_fx.pdf`: truth 'absender@musterberieb.de', extracted 'absender@musterbetrieb.de'
- `contract_reference`: 73.3 % (10 / 12 cells)
  - `test/data/external/mustang-zf252/4. EXTENDED/X01_Dauermietrechnung_u_Nebenkostenabrechnung/X01_01_600700800900_Dauermietrechnung_unbefristet__fx.pdf`: truth 'Vertragsnr. 0815-123456789', extracted '0815-123456789'
- `allowances_charges[].reason`: 73.7 % (34 / 64 cells)
  - `test/data/external/corpus-zf2/correct/symtrax/Beispiele/EN16931/zugferd_2p1_EN16931_Rechnungskorrektur.pdf` [1]: truth 'Rechnungsrabatt 1 -2,00% Basisbetrag: -5,00, MwSt. % 19,0', extracted 'Rechnungsrabatt 1'
  - `test/data/external/mustang-zf252/3. EN16931/E20_Rechnungskorrektur/E20_01_Rechnungskorrektur_fx.pdf` [1]: truth 'Rechnungsrabatt 1 -2,00% Basisbetrag: -5,00, MwSt. % 19,0', extracted 'Rechnungsrabatt 1'
  - `test/data/external/corpus-zf2/correct/intarsys/EN16931/zugferd_2p0_EN16931_Rechnungskorrektur.pdf` [1]: truth 'Rechnungsrabatt 1 -2,00% Basisbetrag: -5,00, MwSt. % 19,0', extracted 'Rechnungsrabatt 1 - 2,00%'

### openai / gpt-6.1-terra / stripped / llm_input 'images'

33 files in 16 groups, runs 1, 2: 66 reads, 66 HTTP requests (status {'200': 66}), 429s: 0; error rows: none.

| Path family | Field accuracy, weighted [95 % bootstrap over groups] | cells | correct | wrong | missing | accuracy, truth printed on the page (cells) |
|---|---|---|---|---|---|---|
| header | 93.6 % [89.5, 97.4] | 448 | 427 | 5 | 16 | 97.6 % (402) |
| parties | 96.1 % [92.3, 99.1] | 824 | 792 | 28 | 4 | 97.0 % (818) |
| payment | 92.0 % [82.5, 100.0] | 126 | 108 | 12 | 6 | 93.8 % (114) |
| allowances | 82.8 % [69.1, 89.3] | 320 | 248 | 72 | 0 | 84.4 % (306) |
| vat | 98.0 % [94.6, 100.0] | 410 | 406 | 4 | 0 | 98.0 % (410) |
| totals | 91.1 % [83.8, 96.8] | 462 | 420 | 26 | 16 | 92.7 % (458) |
| lines | 86.6 % [81.2, 92.3] | 1056 | 902 | 78 | 76 | 91.6 % (894) |
| booking | 98.2 % [95.5, 100.0] | 460 | 448 | 12 | 0 | 98.6 % (450) |
| all | 91.2 % [88.3, 94.3] | 3646 | 3303 | 225 | 118 | 93.9 % (3402) |

- Every booking field correct: 54 / 66 reads = 81.8 % [70.9, 89.3] (Wilson 95 %); group-weighted 87.5 % [68.8, 100.0] (bootstrap).
- Line count right: 60 / 66 = 90.9 % [81.6, 95.8].
- Hallucinations: 9 of 3710 extracted values = 0.2 %; unscored extras (truth NULL, value in the text): 173.
- Latency per file: p50 13.1 s, p95 22.6 s; per HTTP request p50 12.8 s, p95 22.3 s.
- Tokens per read: 10330 in, 837 out (total 681802 in, 55223 out).
- Run-to-run agreement: 99.0 % of 1859 extracted cells equal in both runs; booking fields identical in 33 / 33 files.

| Field confidence | n | accuracy [Wilson 95 %] |
|---|---|---|
| [0.0, 0.3) | 0 (n < 30) | n/a |
| [0.3, 0.5) | 126 | 79.4 % [71.5, 85.5] |
| [0.5, 0.8) | 108 | 70.4 % [61.2, 78.2] |
| [0.8, 0.9) | 0 (n < 30) | n/a |
| [0.9, 1.0] | 3303 | 94.7 % [93.9, 95.4] |

| Document confidence | n | every booking field correct |
|---|---|---|
| [0.0, 0.3) | 0 (n < 30) | 0 |
| [0.3, 0.5) | 24 (n < 30) | 20 |
| [0.5, 0.8) | 0 (n < 30) | 0 |
| [0.8, 0.9) | 0 (n < 30) | 0 |
| [0.9, 1.0] | 42 | 34 |

| Rule fired on | correct | wrong | hallucination |
|---|---|---|---|
| `llm.not_on_page` | 62 / 3303 (1.9 %) | 16 / 225 (7.1 %) | 0 / 9 (0.0 %) |
| `llm.low_confidence` | 176 / 3303 (5.3 %) | 58 / 225 (25.8 %) | 0 / 9 (0.0 %) |

Worst fields (at least 5 truth cells):

- `sales_order_reference`: 20.0 % (2 / 10 cells)
  - `test/data/external/mustang-zf252/4. EXTENDED/X16_Stornogutschrift_zur_Rechnung/X16_01_Stornogutschrift_zu_RE_fx.pdf`: truth '0717975543', extracted None
  - `test/data/external/mustang-zf252/4. EXTENDED/X16_Stornogutschrift_zur_Rechnung/X16_02_Rechnung_für_Storno_Gutschrift__fx.pdf`: truth '2251401884', extracted None
  - `test/data/external/mustang-zf252/4. EXTENDED/X01_Dauermietrechnung_u_Nebenkostenabrechnung/X01_01_600700800900_Dauermietrechnung_unbefristet__fx.pdf`: truth '2159999999', extracted None
- `allowances_charges[].reason`: 49.5 % (28 / 64 cells)
  - `test/data/external/corpus-zf2/correct/symtrax/Beispiele/EN16931/zugferd_2p1_EN16931_Rechnungskorrektur.pdf` [1]: truth 'Rechnungsrabatt 1 -2,00% Basisbetrag: -5,00, MwSt. % 19,0', extracted 'Rechnungsrabatt 1'
  - `test/data/external/mustang-zf252/3. EN16931/E20_Rechnungskorrektur/E20_01_Rechnungskorrektur_fx.pdf` [1]: truth 'Rechnungsrabatt 1 -2,00% Basisbetrag: -5,00, MwSt. % 19,0', extracted 'Rechnungsrabatt 1'
  - `test/data/external/corpus-zf2/correct/intarsys/EN16931/zugferd_2p0_EN16931_Rechnungskorrektur.pdf` [1]: truth 'Rechnungsrabatt 1 -2,00% Basisbetrag: -5,00, MwSt. % 19,0', extracted 'Rechnungsrabatt 1 - 2,00% Basisbetrag: -5,00, MwSt. % 19,0'
- `lines[].unit`: 54.0 % (72 / 132 cells)
  - `test/data/external/corpus-zf2/correct/intarsys/EN16931/zugferd_2p0_EN16931_Innergemeinschaftliche_Lieferungen.pdf` [1]: truth 'C62', extracted 'H87'
  - `test/data/external/corpus-zf2/correct/symtrax/Beispiele/EXTENDED/zugferd_2p1_EXTENDED_InnergemeinschLieferungMehrereBestellungen.pdf` [1]: truth 'C62', extracted 'H87'
  - `test/data/external/corpus-zf2/correct/symtrax/Beispiele/EN16931/zugferd_2p1_EN16931_Einfach_negativePaymentDue.pdf` [1]: truth 'C62', extracted 'H87'
- `allowances_charges[].amount`: 64.5 % (28 / 64 cells)
  - `test/data/external/mustang-zf252/2. BASIC/B02_Rechnungskorrektur/B02_01_Rechnungskorrektur_fx.pdf` [1]: truth '-0.15', extracted '0.1500'
  - `test/data/external/corpus-zf2/correct/symtrax/Beispiele/EN16931/zugferd_2p1_EN16931_Rechnungskorrektur.pdf` [1]: truth '-0.10', extracted '0.1000'
  - `test/data/external/mustang-zf252/3. EN16931/E20_Rechnungskorrektur/E20_01_Rechnungskorrektur_fx.pdf` [1]: truth '-0.10', extracted '0.1000'
- `totals.allowances`: 69.2 % (28 / 48 cells)
  - `test/data/external/mustang-zf252/2. BASIC/B02_Rechnungskorrektur/B02_01_Rechnungskorrektur_fx.pdf`: truth '-0.23', extracted '0.2300'
  - `test/data/external/corpus-zf2/correct/symtrax/Beispiele/EN16931/zugferd_2p1_EN16931_Rechnungskorrektur.pdf`: truth '-0.23', extracted '0.2300'
  - `test/data/external/mustang-zf252/3. EN16931/E20_Rechnungskorrektur/E20_01_Rechnungskorrektur_fx.pdf`: truth '-0.23', extracted '0.2300'
- `contract_reference`: 73.3 % (10 / 12 cells)
  - `test/data/external/mustang-zf252/4. EXTENDED/X01_Dauermietrechnung_u_Nebenkostenabrechnung/X01_01_600700800900_Dauermietrechnung_unbefristet__fx.pdf`: truth 'Vertragsnr. 0815-123456789', extracted '0815-123456789'
- `vat_breakdown[].exemption_reason`: 74.2 % (22 / 26 cells)
  - `test/data/external/mustang-zf252/3. EN16931/E14_Kraftfahrversicherung/E14_01_Kraftfahrversicherung_fx.pdf` [1]: truth 'Umsatzsteuerbefreit nach $4 Nr. 10a UStG', extracted 'Umsatzsteuerbefreit nach §4 Nr. 10a UStG'
  - `test/data/external/corpus-zf2/correct/intarsys/EN16931/zugferd_2p0_EN16931_Haftpflichtversicherung_Versicherungssteuer.pdf` [1]: truth 'Umsatzsteuerbefreit nach $4 Nr. 10a UStG', extracted 'Umsatzsteuerbefreit nach §4 Nr. 10a UStG'
- `totals.prepaid`: 75.4 % (32 / 42 cells)
  - `test/data/committed/corpus/FX/EN16931_Einfach_negativePaymentDue.pdf`: truth '1059.74', extracted '-1059.7400'
  - `test/data/external/corpus-zf2/correct/symtrax/Beispiele/EN16931/zugferd_2p1_EN16931_Einfach_negativePaymentDue.pdf`: truth '1059.74', extracted '-1059.7400'
  - `test/data/external/corpus-zf2/correct/intarsys/EXTENDED/zugferd_2p0_EXTENDED_Fremdwaehrung.pdf`: truth '500', extracted '-500.0000'
- `payment.terms`: 79.5 % (20 / 28 cells)
  - `test/data/external/corpus-zf2/correct/intarsys/EXTENDED/zugferd_2p0_EXTENDED_Fremdwaehrung.pdf`: truth 'Zahlbar ohne Abschlag bis\nZahlbar mit 2% Skonto bis', extracted 'Zahlbar ohne Abschlag bis 20.11.2018; Zahlbar mit 2% Skonto bis 14.11.2018'
  - `test/data/external/corpus-zf2/correct/symtrax/Beispiele/EXTENDED/zugferd_2p1_EXTENDED_Fremdwaehrung.pdf`: truth 'Zahlbar ohne Abschlag bis\nZahlbar mit 2% Skonto bis', extracted 'Zahlbar ohne Abschlag bis 20.11.2018; Zahlbar mit 2% Skonto bis 14.11.2018'
  - `test/data/external/mustang-zf252/4. EXTENDED/X07_Fremdwaehrung/X07_01_Fremdwaehrung_fx.pdf`: truth 'Zahlbar ohne Abschlag bis\nZahlbar mit 2% Skonto bis', extracted 'Zahlbar ohne Abschlag bis 31.12.2025; Zahlbar mit 2% Skonto bis 14.12.2025'
- `lines[].item.name`: 81.7 % (112 / 132 cells)
  - `test/data/external/mustang-zf252/2. BASIC/B02_Rechnungskorrektur/B02_01_Rechnungskorrektur_fx.pdf` [1]: truth 'Art-Nr-Lieferant ZS9997\nZitronensäure 100ml\nVerpackung: Flasche\nVKE/Geb: 1', extracted 'Zitronensäure 100ml'
  - `test/data/external/corpus-zf2/correct/intarsys/BASIC/zugferd_2p0_BASIC_Rechnungskorrektur.pdf` [1]: truth 'GTIN 4123456000014\nArt-Nr-Lieferant ZS9997\nZitronensäure 100ml\nVerpackung: Flasche\nVKE/Geb: 1', extracted 'Zitronensäure 100ml'
  - `test/data/external/corpus-zf2/correct/symtrax/Beispiele/BASIC/zugferd_2p1_BASIC_Rechnungskorrektur.pdf` [1]: truth 'GTIN 4123456000014\nArt-Nr-Lieferant ZS9997\nZitronensäure 100ml\nVerpackung: Flasche\nVKE/Geb: 1', extracted 'Zitronensäure 100ml'

### openai / gpt-6.1-terra / stripped / llm_input 'pdf'

33 files in 16 groups, runs 1, 2: 66 reads, 66 HTTP requests (status {'200': 66}), 429s: 0; error rows: none.

| Path family | Field accuracy, weighted [95 % bootstrap over groups] | cells | correct | wrong | missing | accuracy, truth printed on the page (cells) |
|---|---|---|---|---|---|---|
| header | 92.7 % [87.9, 97.4] | 448 | 425 | 7 | 16 | 96.7 % (402) |
| parties | 96.6 % [93.4, 99.0] | 824 | 793 | 29 | 2 | 97.4 % (818) |
| payment | 90.7 % [81.7, 97.9] | 126 | 107 | 13 | 6 | 93.8 % (114) |
| allowances | 90.1 % [74.5, 98.7] | 320 | 268 | 52 | 0 | 91.9 % (306) |
| vat | 99.0 % [97.5, 100.0] | 410 | 408 | 2 | 0 | 99.0 % (410) |
| totals | 91.0 % [83.7, 96.6] | 462 | 419 | 26 | 17 | 92.6 % (458) |
| lines | 86.6 % [81.2, 92.3] | 1056 | 905 | 76 | 75 | 91.6 % (894) |
| booking | 97.3 % [93.8, 100.0] | 460 | 446 | 14 | 0 | 97.7 % (450) |
| all | 91.9 % [88.9, 94.7] | 3646 | 3325 | 205 | 116 | 94.7 % (3402) |

- Every booking field correct: 52 / 66 reads = 78.8 % [67.5, 86.9] (Wilson 95 %); group-weighted 81.2 % [56.2, 100.0] (bootstrap).
- Line count right: 60 / 66 = 90.9 % [81.6, 95.8].
- Hallucinations: 8 of 3712 extracted values = 0.2 %; unscored extras (truth NULL, value in the text): 174.
- Latency per file: p50 15.9 s, p95 22.9 s; per HTTP request p50 15.8 s, p95 22.8 s.
- Tokens per read: 9243 in, 870 out (total 610042 in, 57411 out).
- Run-to-run agreement: 99.1 % of 1860 extracted cells equal in both runs; booking fields identical in 33 / 33 files.

| Field confidence | n | accuracy [Wilson 95 %] |
|---|---|---|
| [0.0, 0.3) | 0 (n < 30) | n/a |
| [0.3, 0.5) | 128 | 79.7 % [71.9, 85.7] |
| [0.5, 0.8) | 111 | 76.6 % [67.9, 83.5] |
| [0.8, 0.9) | 0 (n < 30) | n/a |
| [0.9, 1.0] | 3299 | 95.1 % [94.3, 95.8] |

| Document confidence | n | every booking field correct |
|---|---|---|
| [0.0, 0.3) | 0 (n < 30) | 0 |
| [0.3, 0.5) | 25 (n < 30) | 20 |
| [0.5, 0.8) | 0 (n < 30) | 0 |
| [0.8, 0.9) | 0 (n < 30) | 0 |
| [0.9, 1.0] | 41 | 32 |

| Rule fired on | correct | wrong | hallucination |
|---|---|---|---|
| `llm.not_on_page` | 71 / 3325 (2.1 %) | 12 / 205 (5.9 %) | 0 / 8 (0.0 %) |
| `llm.low_confidence` | 187 / 3325 (5.6 %) | 52 / 205 (25.4 %) | 0 / 8 (0.0 %) |

Worst fields (at least 5 truth cells):

- `sales_order_reference`: 20.0 % (2 / 10 cells)
  - `test/data/external/mustang-zf252/4. EXTENDED/X16_Stornogutschrift_zur_Rechnung/X16_01_Stornogutschrift_zu_RE_fx.pdf`: truth '0717975543', extracted None
  - `test/data/external/mustang-zf252/4. EXTENDED/X16_Stornogutschrift_zur_Rechnung/X16_02_Rechnung_für_Storno_Gutschrift__fx.pdf`: truth '2251401884', extracted None
  - `test/data/external/mustang-zf252/4. EXTENDED/X01_Dauermietrechnung_u_Nebenkostenabrechnung/X01_01_600700800900_Dauermietrechnung_unbefristet__fx.pdf`: truth '2159999999', extracted None
- `lines[].unit`: 54.0 % (72 / 132 cells)
  - `test/data/external/corpus-zf2/correct/intarsys/EN16931/zugferd_2p0_EN16931_Innergemeinschaftliche_Lieferungen.pdf` [1]: truth 'C62', extracted 'H87'
  - `test/data/external/corpus-zf2/correct/symtrax/Beispiele/EXTENDED/zugferd_2p1_EXTENDED_InnergemeinschLieferungMehrereBestellungen.pdf` [1]: truth 'C62', extracted 'H87'
  - `test/data/external/corpus-zf2/correct/symtrax/Beispiele/EN16931/zugferd_2p1_EN16931_Einfach_negativePaymentDue.pdf` [1]: truth 'C62', extracted 'H87'
- `allowances_charges[].amount`: 64.5 % (28 / 64 cells)
  - `test/data/external/mustang-zf252/2. BASIC/B02_Rechnungskorrektur/B02_01_Rechnungskorrektur_fx.pdf` [1]: truth '-0.15', extracted '0.1500'
  - `test/data/external/corpus-zf2/correct/symtrax/Beispiele/EN16931/zugferd_2p1_EN16931_Rechnungskorrektur.pdf` [1]: truth '-0.10', extracted '0.1000'
  - `test/data/external/mustang-zf252/3. EN16931/E20_Rechnungskorrektur/E20_01_Rechnungskorrektur_fx.pdf` [1]: truth '-0.10', extracted '0.1000'
- `totals.allowances`: 69.2 % (28 / 48 cells)
  - `test/data/external/mustang-zf252/2. BASIC/B02_Rechnungskorrektur/B02_01_Rechnungskorrektur_fx.pdf`: truth '-0.23', extracted '0.2300'
  - `test/data/external/corpus-zf2/correct/symtrax/Beispiele/EN16931/zugferd_2p1_EN16931_Rechnungskorrektur.pdf`: truth '-0.23', extracted '0.2300'
  - `test/data/external/mustang-zf252/3. EN16931/E20_Rechnungskorrektur/E20_01_Rechnungskorrektur_fx.pdf`: truth '-0.23', extracted '0.2300'
- `contract_reference`: 73.3 % (10 / 12 cells)
  - `test/data/external/mustang-zf252/4. EXTENDED/X01_Dauermietrechnung_u_Nebenkostenabrechnung/X01_01_600700800900_Dauermietrechnung_unbefristet__fx.pdf`: truth 'Vertragsnr. 0815-123456789', extracted '0815-123456789'
- `totals.prepaid`: 74.1 % (31 / 42 cells)
  - `test/data/committed/corpus/FX/EN16931_Einfach_negativePaymentDue.pdf`: truth '1059.74', extracted '-1059.7400'
  - `test/data/external/corpus-zf2/correct/symtrax/Beispiele/EN16931/zugferd_2p1_EN16931_Einfach_negativePaymentDue.pdf`: truth '1059.74', extracted '-1059.7400'
  - `test/data/external/corpus-zf2/correct/intarsys/EXTENDED/zugferd_2p0_EXTENDED_Fremdwaehrung.pdf`: truth '500', extracted '-500.0000'
- `payment.terms`: 74.4 % (19 / 28 cells)
  - `test/data/external/corpus-zf2/correct/intarsys/EXTENDED/zugferd_2p0_EXTENDED_Fremdwaehrung.pdf`: truth 'Zahlbar ohne Abschlag bis\nZahlbar mit 2% Skonto bis', extracted 'Zahlbar ohne Abschlag bis 20.11.2018. Zahlbar mit 2% Skonto bis 14.11.2018.'
  - `test/data/external/mustang-zf252/4. EXTENDED/X07_Fremdwaehrung/X07_01_Fremdwaehrung_fx.pdf`: truth 'Zahlbar ohne Abschlag bis\nZahlbar mit 2% Skonto bis', extracted 'Zahlbar ohne Abschlag bis 31.12.2025; Zahlbar mit 2% Skonto bis 14.12.2025'
  - `test/data/external/corpus-zf2/correct/symtrax/Beispiele/EXTENDED/zugferd_2p1_EXTENDED_Fremdwaehrung.pdf`: truth 'Zahlbar ohne Abschlag bis\nZahlbar mit 2% Skonto bis', extracted 'Zahlbar ohne Abschlag bis 20.11.2018\nZahlbar mit 2% Skonto bis 14.11.2018'
- `buyer.name`: 81.2 % (58 / 66 cells)
  - `test/data/external/corpus-zf2/correct/intarsys/BASIC/zugferd_2p0_BASIC_Rechnungskorrektur.pdf`: truth 'GLN 4304171000002 \nKunden-Nr. : 009420\nMUSTER-KUNDE GMBH', extracted 'MUSTER-KUNDE GMBH'
  - `test/data/external/corpus-zf2/correct/symtrax/Beispiele/BASIC/zugferd_2p1_BASIC_Rechnungskorrektur.pdf`: truth 'GLN 4304171000002 \nKunden-Nr. : 009420\nMUSTER-KUNDE GMBH', extracted 'MUSTER-KUNDE GMBH'
  - `test/data/external/mustang-zf252/3. EN16931/E14_Kraftfahrversicherung/E14_01_Kraftfahrversicherung_fx.pdf`: truth 'Herrn\nMax Mustermann', extracted 'Max Mustermann'
- `lines[].item.name`: 81.7 % (112 / 132 cells)
  - `test/data/external/mustang-zf252/2. BASIC/B02_Rechnungskorrektur/B02_01_Rechnungskorrektur_fx.pdf` [1]: truth 'Art-Nr-Lieferant ZS9997\nZitronensäure 100ml\nVerpackung: Flasche\nVKE/Geb: 1', extracted 'Zitronensäure 100ml'
  - `test/data/external/corpus-zf2/correct/intarsys/BASIC/zugferd_2p0_BASIC_Rechnungskorrektur.pdf` [1]: truth 'GTIN 4123456000014\nArt-Nr-Lieferant ZS9997\nZitronensäure 100ml\nVerpackung: Flasche\nVKE/Geb: 1', extracted 'Zitronensäure 100ml'
  - `test/data/external/corpus-zf2/correct/symtrax/Beispiele/BASIC/zugferd_2p1_BASIC_Rechnungskorrektur.pdf` [1]: truth 'GTIN 4123456000014\nArt-Nr-Lieferant ZS9997\nZitronensäure 100ml\nVerpackung: Flasche\nVKE/Geb: 1', extracted 'Zitronensäure 100ml'
- `purchase_order_reference`: 83.3 % (16 / 24 cells)
  - `test/data/external/corpus-zf2/fail/FNFE-factur-x-examples/Facture_UE_EN16931.pdf`: truth 'COMPRA0832', extracted None
  - `test/data/external/corpus-zf2/correct/FNFE-factur-x-examples/Facture_UE_MINIMUM.pdf`: truth 'COMPRA0832', extracted None
  - `test/data/external/corpus-zf2/correct/FNFE-factur-x-examples/Facture_UE_BASICWL.pdf`: truth 'COMPRA0832', extracted None

