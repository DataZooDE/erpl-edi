#!/usr/bin/env python3
"""The IDoc oracle against hand-read values and SAP's documentation (ADR 0011, order of work step 1).

1. codegen/golden_idoc.py gives every value of the hand-read tables (HAND-READ.md next to each sample).
2. One offset comes from SAP's documentation, not from the dictionary CSV the slicer uses: the WE60 export of
   segment definition E2EDK01005 lists BELNR as "Position in Segment : 010, Offset : 0146. external length :
   000035", counted from the start of the data record (its first field ACTION is at "Offset : 0063").
   Source: Braun EDI, "Structure of extension ZINVOIC1" (basic type INVOIC01, segment E1EDK01 at definition
   E2EDK01005), https://www.cs.hs-rm.de/~werntges/lv/edi/specs_EN/SAPdoc/zinvoic1_d.htm (fetched 2026-12-17).
   The raw characters 146..180 of each sample's E1EDK01 record must hold the hand-read BELNR, the dictionary
   must agree (63 + offset 83 = 146, length 35), and the slicer must give the same value.
3. The synthetic sample is exactly as wide as the dictionary says (control 524, data 63 + SDATA length) and
   equals what scripts/gen_invoic02_de_sample.py writes.
Standard library only: python3 scripts/test_golden_idoc.py
"""
import csv
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "codegen"))
import golden_idoc  # noqa: E402

IDOC = os.path.join(ROOT, "test/data/committed/idoc")
DICT = os.path.join(IDOC, "invoic02.dict.csv")
SAMPLES = {
    "blueseer": ("samples/blueseer/ACME_IDOC_INVOIC02out.txt", "0012345678"),
    "synthetic": ("samples/synthetic/invoic02_de_sd_billing.idoc", "0090012345"),
}
WE60_BELNR_OFFSET, WE60_BELNR_LENGTH, WE60_SDATA_AT = 146, 35, 63  # SAP WE60, see the docstring

failures = []


def check(cond, msg):
    if not cond:
        failures.append(msg)


def hand_rows(md_path):
    """Rows of every 4-column table: (segnum, segnam, field, value); the value is the text in backticks."""
    rows = []
    with open(md_path, encoding="utf-8") as f:
        for line in f:
            m = re.fullmatch(r"\| ([^|]+) \| ([^|]+) \| ([^|]+) \| `([^`]*)` \|\n?", line)
            if m:
                rows.append(tuple(g.strip() if i < 3 else g for i, g in enumerate(m.groups())))
    return rows


def check_hand_table(name, path):
    records = golden_idoc.read_idoc(path, DICT)
    rows = hand_rows(os.path.join(os.path.dirname(path), "HAND-READ.md"))
    check(len(rows) > 40, f"{name}: only {len(rows)} hand-read rows found")
    for segnum, segnam, field, value in rows:
        where = f"{name}: {segnum} {segnam} {field}"
        if segnum == "*":
            n = sum(1 for h, _ in records if segnam == "*" or h["SEGNAM"] == segnam)
            check(str(n) == value, f"{where}: {n} records, hand-read {value}")
            continue
        hits = [v for h, v in records if h["SEGNUM"] == segnum and h["SEGNAM"] == segnam]
        if len(hits) != 1:
            check(False, f"{where}: {len(hits)} records with that SEGNUM and type")
            continue
        check(field in hits[0], f"{where}: the slicer has no such field")
        got = hits[0].get(field)
        check(got == value, f"{where}: slicer {got!r}, hand-read {value!r}")
    return len(rows)


def check_literal_offset(name, path, belnr):
    with open(path, encoding="utf-8", newline="") as f:
        line = next(ln for ln in f.read().split("\n") if ln[:30].strip() in ("E1EDK01", "E2EDK01005"))
    raw = line[WE60_BELNR_OFFSET:WE60_BELNR_OFFSET + WE60_BELNR_LENGTH]
    check(raw.rstrip(" ") == belnr, f"{name}: characters 146..180 hold {raw!r}, hand-read BELNR {belnr!r}")
    with open(DICT, newline="", encoding="utf-8") as f:
        row = next(r for r in csv.DictReader(f) if r["segnam"] == "E1EDK01" and r["field_name"] == "BELNR")
    check(WE60_SDATA_AT + int(row["offset"]) == WE60_BELNR_OFFSET and int(row["length"]) == WE60_BELNR_LENGTH,
          f"dictionary E1EDK01 BELNR offset {row['offset']} length {row['length']}, SAP WE60 says 0146 - 63, 35")
    got = [v["BELNR"] for h, v in golden_idoc.read_idoc(path, DICT) if h["SEGNAM"] == "E1EDK01"]
    check(got == [belnr], f"{name}: slicer E1EDK01 BELNR {got}, at SAP's offset {belnr!r}")


def check_synthetic_widths(path):
    sizes = {}
    with open(DICT, newline="", encoding="utf-8") as f:
        for r in csv.DictReader(f):
            sizes[r["segdef"]] = max(sizes.get(r["segdef"], 0), int(r["offset"]) + int(r["length"]))
    with open(path, "rb") as f:
        data = f.read()
    check(data.isascii() and b"\r" not in data and data.endswith(b"\n"), "synthetic: not ASCII with LF endings")
    for i, line in enumerate(data.decode("ascii").split("\n")[:-1], start=1):
        want = 524 if line.startswith("EDI_DC40") else 63 + sizes.get(line[:30].strip(), -1)
        check(len(line) == want, f"synthetic line {i} ({line[:30].strip()}): {len(line)} characters, want {want}")
    gen = subprocess.run([sys.executable, os.path.join(ROOT, "scripts/gen_invoic02_de_sample.py"), "--check"],
                         capture_output=True, text=True)
    check(gen.returncode == 0, f"synthetic: {gen.stdout}{gen.stderr}".strip())


def main():
    for name, (rel, belnr) in SAMPLES.items():
        path = os.path.join(IDOC, rel)
        n = check_hand_table(name, path)
        check_literal_offset(name, path, belnr)
        print(f"{name}: {n} hand-read values, E1EDK01 BELNR at SAP's offset 0146")
    check_synthetic_widths(os.path.join(IDOC, SAMPLES["synthetic"][0]))
    for msg in failures:
        print("FAIL", msg)
    if failures:
        return 1
    print("PASS golden_idoc: hand-read tables, SAP offset and synthetic widths")
    return 0


if __name__ == "__main__":
    sys.exit(main())
