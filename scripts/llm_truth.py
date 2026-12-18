# /// script
# requires-python = ">=3.10"
# dependencies = ["duckdb==2.0.1", "lxml", "pypdf", "scipy"]
# ///
"""Truth for the pilot's originals of one part, tuning or held back (ADR 0010, "Truth and scoring").

    uv run --script scripts/llm_truth.py [--part tuning|held] [--split test/data/llm/split_v1.csv] [--out DIR]

--out defaults to build/llm-pilot/truth (tuning) or build/llm-pilot/truth-held (held). For every original of the part: the scored paths (scripts/llm_score.py SCORED, the v1 allowlist) from
codegen/golden_terms.py (lxml over the embedded XML: independent of the C++ mappers), cross-checked with read_invoice
on the same original (the XML path, not the LLM path). A cell (path, index) where the two disagree after the
scorer's normalisation is set aside: never scored, listed in disagreements.csv. A file golden_terms cannot read
(e.g. a ZUGFeRD 1.0 root) has no truth and is listed in no_truth.csv. Also writes, per file, the scorer's own text of
the original (pdftotext, else pypdf) to text/<sha256>.txt: the hallucination check and "truth printed on the page".

Outputs under --out: truth.csv (sha256, path, field, idx, value), disagreements.csv, no_truth.csv, text/.
"""
import argparse
import csv
import json
import os
import sys

import duckdb

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
sys.path.insert(0, os.path.join(ROOT, "codegen"))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
import golden_terms  # noqa: E402
import llm_score as S  # noqa: E402

EXT = os.path.join(ROOT, "build/release/extension/erpl_edi/erpl_edi.duckdb_extension")


def golden_cells(path):
    """{(field, idx): value} over the scored paths; dotted (two-level) indexes are left out."""
    cells = {}
    for r in golden_terms.terms_of(path):
        f = r["field"]
        if f not in S.SCORED or "." in r["idx"]:
            continue
        cells[(f, r["idx"])] = r["value"]
    return cells


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--split", default="test/data/llm/split_v1.csv")
    ap.add_argument("--part", choices=("tuning", "held"), default="tuning")
    ap.add_argument("--out")
    a = ap.parse_args()
    a.out = a.out or ("build/llm-pilot/truth" if a.part == "tuning" else "build/llm-pilot/truth-held")
    out = os.path.join(ROOT, a.out)
    os.makedirs(os.path.join(out, "text"), exist_ok=True)
    with open(os.path.join(ROOT, a.split), newline="", encoding="utf-8") as f:
        rows = [r for r in csv.DictReader(f) if r["split"] == a.part and r["derivative"] == "original"]
    con = duckdb.connect(config={"allow_unsigned_extensions": "true"})
    con.execute(f"LOAD '{EXT}'")
    truth, disagree, no_truth = [], [], []
    for r in rows:
        path = os.path.join(ROOT, r["path"])
        with open(os.path.join(out, "text", r["sha256"] + ".txt"), "w", encoding="utf-8") as f:
            f.write(S.pdf_text(path))
        try:
            gold = golden_cells(path)
        except BaseException as e:  # noqa: BLE001 - golden_terms raises SystemExit / ParseRefused per file
            no_truth.append({"sha256": r["sha256"], "path": r["path"], "reason": str(e)[:200]})
            continue
        if not gold:
            no_truth.append({"sha256": r["sha256"], "path": r["path"],
                             "reason": "golden_terms finds no e-invoice attachment (by its file name)"})
            continue
        cur = con.execute("SELECT * FROM read_invoice(?)", [path])
        names = [d[0] for d in cur.description]
        row = json.loads(json.dumps(dict(zip(names, cur.fetchone())), default=str))
        ours = S.flatten(row)
        for key in sorted(set(gold) | set(ours)):
            g, o = gold.get(key), ours.get(key)
            ng, no = S.norm(key[0], g), S.norm(key[0], o)
            if ng == no:
                if ng is not None:
                    truth.append({"sha256": r["sha256"], "path": r["path"], "field": key[0], "idx": key[1], "value": g})
            else:
                disagree.append({"sha256": r["sha256"], "path": r["path"], "field": key[0], "idx": key[1],
                                 "golden_terms": "" if g is None else g, "read_invoice": "" if o is None else o})
    for name, data, fields in (("truth.csv", truth, ["sha256", "path", "field", "idx", "value"]),
                               ("disagreements.csv", disagree,
                                ["sha256", "path", "field", "idx", "golden_terms", "read_invoice"]),
                               ("no_truth.csv", no_truth, ["sha256", "path", "reason"])):
        with open(os.path.join(out, name), "w", newline="", encoding="utf-8") as f:
            w = csv.DictWriter(f, fieldnames=fields, lineterminator="\n")
            w.writeheader()
            w.writerows(data)
    files = len(rows) - len(no_truth)
    print(f"{a.part} originals {len(rows)}: truth for {files} ({len(truth)} cells), no truth {len(no_truth)}, "
          f"disagreements {len(disagree)} cells (set aside)")
    for n in no_truth:
        print(f"  no truth: {n['path']}: {n['reason']}")
    for d in disagree:
        print(f"  disagree: {d['path']} {d['field']}[{d['idx']}]: golden {d['golden_terms']!r} "
              f"read_invoice {d['read_invoice']!r}")


if __name__ == "__main__":
    main()
