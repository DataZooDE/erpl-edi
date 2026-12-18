# /// script
# requires-python = ">=3.10"
# dependencies = ["duckdb==2.0.1"]
# ///
"""Tests of the pilot's acceptance file list (scripts/llm_pilot.py --acceptance, ADR 0010 "Acceptance"); offline,
real files in temporary folders, nothing sent.

    uv run --script scripts/test_llm_acceptance.py
"""
import csv
import hashlib
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import llm_pilot as P  # noqa: E402

failures = []


def check(name, cond, detail=""):
    print(("PASS " if cond else "FAIL ") + name + ("" if cond else f": {detail}"))
    if not cond:
        failures.append(name)


def refused(name, fn, needle):
    try:
        fn()
    except SystemExit as e:
        check(name, needle in str(e), f"refused with {e}")
        return
    check(name, False, "not refused")


def make(adir, files):
    """files: [(name, bytes, group)] written under adir/pdf; files.csv lists them (sha256 of the bytes)."""
    os.makedirs(os.path.join(adir, "pdf"), exist_ok=True)
    rows = []
    for name, data, group in files:
        p = os.path.join(adir, "pdf", name)
        with open(p, "wb") as f:
            f.write(data)
        rows.append({"path": p, "sha256": hashlib.sha256(data).hexdigest(), "group": group})
    with open(os.path.join(adir, "files.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=["path", "sha256", "group"], lineterminator="\n")
        w.writeheader()
        w.writerows(rows)
    return rows


with tempfile.TemporaryDirectory() as adir:
    files = [(f"a{i}.pdf", b"%PDF-1.4 a" + bytes([i]), "seller-a") for i in range(6)] + \
            [("b0.pdf", b"%PDF-1.4 b0", "seller-b")]
    make(adir, files)
    jobs, n_groups, n_files = P.acceptance_jobs(adir, 4)
    check("groups counted", n_groups == 2, n_groups)
    check("all listed files counted", n_files == 7, n_files)
    per = {}
    for j in jobs:
        per[j["group"]] = per.get(j["group"], 0) + 1
    check("at most 4 per group", per == {"seller-a": 4, "seller-b": 1}, per)
    again, _, _ = P.acceptance_jobs(adir, 4)
    check("the choice is seeded, not random", [j["sha256"] for j in again] == [j["sha256"] for j in jobs])
    check("originals as they are, llm_input 'pdf'",
          {(j["derivative"], j["mode"]) for j in jobs} == {("original", "pdf")})
    check("a job names its file by absolute path", all(os.path.isabs(j["derived_path"]) for j in jobs))

with tempfile.TemporaryDirectory() as adir:
    rows = make(adir, [("x.pdf", b"%PDF-1.4 x", "g")])
    with open(rows[0]["path"], "ab") as f:
        f.write(b"changed")
    refused("bytes other than files.csv lists are refused", lambda: P.acceptance_jobs(adir, 4), "SHA-256")

with tempfile.TemporaryDirectory() as adir:
    make(adir, [("y.pdf", b"%PDF-1.4 y", "")])
    refused("a file without a group is refused", lambda: P.acceptance_jobs(adir, 4), "group")

inside = os.path.join(P.ROOT, "build", "acceptance-test-inside")
os.makedirs(inside, exist_ok=True)
try:
    make(inside, [("z.pdf", b"%PDF-1.4 z", "g")])
    refused("a folder inside the repository is refused", lambda: P.acceptance_jobs(inside, 4), "outside")
finally:
    for root, dirs, names in os.walk(inside, topdown=False):
        for n in names:
            os.unlink(os.path.join(root, n))
        os.rmdir(root)

with tempfile.TemporaryDirectory() as adir:
    committed = os.path.join(P.ROOT, "test/data/committed/akretion/pdf/invoice_EN16931.pdf")
    data = open(committed, "rb").read()
    with open(os.path.join(adir, "files.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=["path", "sha256", "group"], lineterminator="\n")
        w.writeheader()
        w.writerow({"path": committed, "sha256": hashlib.sha256(data).hexdigest(), "group": "g"})
    refused("a listed file inside the repository is refused", lambda: P.acceptance_jobs(adir, 4), "outside")

if failures:
    print(f"FAIL test_llm_acceptance: {len(failures)} failed")
    sys.exit(1)
print("ok   test_llm_acceptance")
