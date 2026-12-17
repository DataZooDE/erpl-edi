"""Manifest invariants of test/data/llm/split_v1.csv (ADR 0010, "Measurement"); stdlib only, offline.

    python3 -I scripts/test_llm_split.py [split.csv]

- the header is exactly sha256, group, derivative, split, family, source_sha256, path; every SHA-256 is 64 hex and
  unique; split is tuning | held, derivative original | stripped | scan;
- group integrity: every row of a group has the same split; a derivative's source is an original of the same group
  (so it sits in the same split) and its own SHA-256 differs from the source's;
- held-back groups have no derivative except the committed ones (test/data/committed/llm), and a group with a
  committed derivative is tuning (it was already sent to the providers by the CI recordings);
- the tuning share is about a quarter of the groups, and every source family with two or more groups has a tuning
  group;
- every recording's document part (test/data/llm/recordings) is a file of the split (the gate check of "CI replay");
- committed files listed in the split exist and have the listed SHA-256; so do external ones when fetched.
"""
import collections
import csv
import glob
import hashlib
import json
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
SPLIT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "test/data/llm/split_v1.csv")
HEADER = ["sha256", "group", "derivative", "split", "family", "source_sha256", "path"]
HEX = re.compile(r"^[0-9a-f]{64}$")
COMMITTED_DERIVED = "test/data/committed/llm/"

failures = []


def check(name, cond, detail=""):
    print(("PASS " if cond else "FAIL ") + name + ("" if cond else f": {detail}"))
    if not cond:
        failures.append(name)


def sha256(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def invariants(rows, header):
    """The checks over the rows; returns the list of problems (empty: all hold). Used by the self-test below too."""
    bad = []
    if header != HEADER:
        bad.append(f"header {header}")
    shas = collections.Counter(r["sha256"] for r in rows)
    bad += [f"sha256 {s[:12]}… listed {n} times" for s, n in shas.items() if n > 1]
    for r in rows:
        if not HEX.match(r["sha256"]):
            bad.append(f"{r['path']}: sha256 {r['sha256']!r}")
        if r["split"] not in ("tuning", "held"):
            bad.append(f"{r['path']}: split {r['split']!r}")
        if r["derivative"] not in ("original", "stripped", "scan"):
            bad.append(f"{r['path']}: derivative {r['derivative']!r}")
        if (r["derivative"] == "original") != (r["source_sha256"] == ""):
            bad.append(f"{r['path']}: source_sha256 must be set exactly for derivatives")
    groups = collections.defaultdict(list)
    for r in rows:
        groups[r["group"]].append(r)
    originals = {r["sha256"]: r for r in rows if r["derivative"] == "original"}
    for g, rs in groups.items():
        splits = {r["split"] for r in rs}
        if len(splits) != 1:
            bad.append(f"group {g} is in {sorted(splits)}")
        if not any(r["derivative"] == "original" for r in rs):
            bad.append(f"group {g} has no original")
        has_committed = any(r["path"].startswith(COMMITTED_DERIVED) for r in rs)
        if has_committed and splits != {"tuning"}:
            bad.append(f"group {g} has a committed derivative (already sent) but is not tuning")
    for r in rows:
        if r["derivative"] == "original":
            continue
        src = originals.get(r["source_sha256"])
        if src is None:
            bad.append(f"{r['path']}: source {r['source_sha256'][:12]}… is not an original of the split")
            continue
        if src["group"] != r["group"] or src["split"] != r["split"]:
            bad.append(f"{r['path']}: in {r['group']}/{r['split']}, its source in {src['group']}/{src['split']}")
        if r["split"] == "held" and not r["path"].startswith(COMMITTED_DERIVED):
            bad.append(f"{r['path']}: a derivative of a held-back group")
    gsplit = {g: rs[0]["split"] for g, rs in groups.items()}
    n, t = len(gsplit), sum(1 for s in gsplit.values() if s == "tuning")
    if n and not (0.2 <= t / n <= 0.35):
        bad.append(f"{t} of {n} groups are tuning, not about a quarter")
    fam = collections.defaultdict(set)
    for r in rows:
        if r["derivative"] == "original":
            fam[r["family"]].add(r["group"])
    for f, gs in fam.items():
        if len(gs) >= 2 and not any(gsplit[g] == "tuning" for g in gs):
            bad.append(f"family {f}: {len(gs)} groups, none tuning")
    return bad


def self_test():
    """The invariants catch broken manifests (hand-made rows)."""
    a, b, c = "a" * 64, "b" * 64, "c" * 64
    good = [
        {"sha256": a, "group": "g1", "derivative": "original", "split": "tuning", "family": "x", "source_sha256": "",
         "path": "test/data/external/x/1.pdf"},
        {"sha256": b, "group": "g1", "derivative": "stripped", "split": "tuning", "family": "x", "source_sha256": a,
         "path": "build/llm-pilot/derived/stripped/1.pdf"},
        {"sha256": c, "group": "g2", "derivative": "original", "split": "held", "family": "x", "source_sha256": "",
         "path": "test/data/external/x/2.pdf"},
    ]
    # 1 of 2 groups is tuning: outside the quarter band, so only check the structural rules here
    structural = lambda rs: [p for p in invariants(rs, HEADER) if "not about a quarter" not in p]  # noqa: E731
    check("self-test: a sound manifest passes", structural(good) == [], structural(good))
    split_group = [dict(r) for r in good]
    split_group[1]["split"] = "held"
    check("self-test: a group in two splits fails", any("is in" in p for p in structural(split_group)))
    orphan = [dict(r) for r in good]
    orphan[1]["source_sha256"] = "d" * 64
    check("self-test: a derivative without its original fails", any("not an original" in p for p in structural(orphan)))
    cross = [dict(r) for r in good]
    cross[1]["group"] = "g2"
    cross[1]["split"] = "held"
    check("self-test: a derivative in another group fails", any("its source in" in p for p in structural(cross)))
    dup = good + [dict(good[0])]
    check("self-test: a duplicate SHA-256 fails", any("listed 2 times" in p for p in structural(dup)))
    held_der = [dict(r) for r in good] + [
        {"sha256": "e" * 64, "group": "g2", "derivative": "scan", "split": "held", "family": "x", "source_sha256": c,
         "path": "build/llm-pilot/derived/scan/2.pdf"}]
    check("self-test: a derivative of a held-back group fails",
          any("held-back group" in p for p in structural(held_der)))


def main():
    self_test()
    with open(SPLIT, newline="", encoding="utf-8") as f:
        reader = csv.DictReader(f)
        rows = list(reader)
        header = reader.fieldnames
    problems = invariants(rows, header)
    for p in problems:
        print("  " + p)
    groups = {r["group"] for r in rows}
    tuning = {r["group"] for r in rows if r["split"] == "tuning"}
    check(f"split_v1.csv: {len(rows)} rows, {len(groups)} groups ({len(tuning)} tuning) keep the invariants",
          not problems, f"{len(problems)} problem(s)")
    listed = {r["sha256"] for r in rows}
    missing = []
    for rec in sorted(glob.glob(os.path.join(ROOT, "test/data/llm/recordings/*/*.json"))):
        with open(rec, encoding="utf-8") as f:
            parts = json.load(f).get("request_parts", {})
        for name, h in parts.items():
            if name.endswith(("inline_data", "file_data", "input_file", ".file")) and h not in listed:
                missing.append(f"{os.path.relpath(rec, ROOT)}: {name} {h[:12]}…")
    check("every recorded document is a file of the split", not missing, missing)
    wrong, absent_external = [], 0
    for r in rows:
        p = os.path.join(ROOT, r["path"])
        if r["path"].startswith("test/data/committed/"):
            if not os.path.isfile(p) or sha256(p) != r["sha256"]:
                wrong.append(r["path"])
        elif r["path"].startswith("test/data/external/"):
            if os.path.isfile(p):
                if sha256(p) != r["sha256"]:
                    wrong.append(r["path"])
            else:
                absent_external += 1
    check("listed corpus files have their SHA-256", not wrong, wrong[:5])
    if absent_external:
        print(f"SKIP {absent_external} external files not fetched (make fixtures)")
    if failures:
        raise SystemExit(f"FAIL test_llm_split: {len(failures)} check(s)")


if __name__ == "__main__":
    main()
