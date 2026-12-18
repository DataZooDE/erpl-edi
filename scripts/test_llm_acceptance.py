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
    refused("a folder inside the repository is refused", lambda: P.acceptance_jobs(inside, 4), "git work tree")
finally:
    __import__("shutil").rmtree(inside)

with tempfile.TemporaryDirectory() as adir:
    committed = os.path.join(P.ROOT, "test/data/committed/akretion/pdf/invoice_EN16931.pdf")
    data = open(committed, "rb").read()
    with open(os.path.join(adir, "files.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=["path", "sha256", "group"], lineterminator="\n")
        w.writeheader()
        w.writerow({"path": committed, "sha256": hashlib.sha256(data).hexdigest(), "group": "g"})
    refused("a listed file inside the repository is refused", lambda: P.acceptance_jobs(adir, 4), "git work tree")

# ---- crew review 2026-12-18 (F1, F5-F8, F10) ----
import shutil  # noqa: E402
import subprocess  # noqa: E402
from types import SimpleNamespace  # noqa: E402


def seeded_set(rows, n):
    """Independent of the pilot: the n rows with the smallest sha256(SEED:sha256)."""
    key = {r["sha256"]: hashlib.sha256(f"{P.SEED}:{r['sha256']}".encode()).hexdigest() for r in rows}
    return set(sorted(key, key=key.get)[:n])


with tempfile.TemporaryDirectory() as adir:
    rows = make(adir, [(f"s{i}.pdf", b"%PDF-1.4 s" + bytes([i]), "g") for i in range(7)])
    want = seeded_set(rows, 4)
    got = {j["sha256"] for j in P.acceptance_jobs(adir, 4)[0]}
    with open(os.path.join(adir, "files.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=["path", "sha256", "group"], lineterminator="\n")
        w.writeheader()
        w.writerows(reversed(rows))
    got_rev = {j["sha256"] for j in P.acceptance_jobs(adir, 4)[0]}
    check("seeded pick: the four smallest seeded hashes, whatever the row order", got == want == got_rev,
          f"{got} / {got_rev} / {want}")
    refused("max_per_group below 1 is refused", lambda: P.acceptance_jobs(adir, 0), "max-per-group")

with tempfile.TemporaryDirectory() as adir:
    rows = make(adir, [("d.pdf", b"%PDF-1.4 d", "g")])
    with open(os.path.join(adir, "files.csv"), "a", encoding="utf-8") as f:
        f.write(f"{rows[0]['path']},{rows[0]['sha256']},other\n")
    refused("a file listed twice is refused", lambda: P.acceptance_jobs(adir, 4), "twice")

with tempfile.TemporaryDirectory() as adir:
    refused("a folder without files.csv is refused", lambda: P.acceptance_jobs(adir, 4), "files.csv")
    with open(os.path.join(adir, "files.csv"), "w", encoding="utf-8") as f:
        f.write("file,hash\nx.pdf,00\n")
    refused("files.csv without the columns path, sha256, group is refused", lambda: P.acceptance_jobs(adir, 4),
            "columns")

with tempfile.TemporaryDirectory() as adir, tempfile.TemporaryDirectory() as elsewhere:
    data = b"%PDF-1.4 rel"
    os.makedirs(os.path.join(adir, "pdf"))
    with open(os.path.join(adir, "pdf", "r.pdf"), "wb") as f:
        f.write(data)
    with open(os.path.join(adir, "files.csv"), "w", newline="", encoding="utf-8") as f:
        f.write(f"path,sha256,group\npdf/r.pdf,{hashlib.sha256(data).hexdigest()},g\n")
    cwd = os.getcwd()
    os.chdir(elsewhere)
    try:
        jobs = P.acceptance_jobs(adir, 4)[0]
    finally:
        os.chdir(cwd)
    check("a relative path in files.csv is read against the acceptance folder, not the working directory",
          [j["path"] for j in jobs] == [os.path.realpath(os.path.join(adir, "pdf", "r.pdf"))], jobs)

with tempfile.TemporaryDirectory() as outer:
    link = os.path.join(outer, "link-to-repo")
    os.symlink(os.path.join(P.ROOT, "build"), link)
    refused("an acceptance folder that is a symlink into the repository is refused",
            lambda: P.acceptance_jobs(link, 4), "git work tree")
    adir = os.path.join(outer, "acc")
    os.makedirs(adir)
    committed = os.path.join(P.ROOT, "test/data/committed/akretion/pdf/invoice_EN16931.pdf")
    os.symlink(committed, os.path.join(adir, "l.pdf"))
    with open(os.path.join(adir, "files.csv"), "w", newline="", encoding="utf-8") as f:
        f.write(f"path,sha256,group\nl.pdf,{P.sha256_file(committed)},g\n")
    refused("a listed file that is a symlink into the repository is refused", lambda: P.acceptance_jobs(adir, 4),
            "git work tree")

with tempfile.TemporaryDirectory() as outer:
    subprocess.run(["git", "init", "-q", outer], check=True)
    adir = os.path.join(outer, "acc")
    os.makedirs(adir)
    make(adir, [("w.pdf", b"%PDF-1.4 w", "g")])
    refused("an acceptance folder in any git work tree (another checkout too) is refused",
            lambda: P.acceptance_jobs(adir, 4), "git work tree")

with tempfile.TemporaryDirectory() as adir:
    a = SimpleNamespace(acceptance=adir, run_id="acc-1")
    check("run dir: DIR/runs/RUN_ID", P.run_dir(a.acceptance, a.run_id) == os.path.join(os.path.realpath(adir), "runs", "acc-1"),
          P.run_dir(a.acceptance, a.run_id))
    for bad in ("/tmp/elsewhere", "../escape", "a/b", "", ".", ".."):
        refused(f"run id {bad!r} is refused", lambda bad=bad: P.run_dir(adir, bad),
                "run id")
    os.symlink(os.path.join(P.ROOT, "build"), os.path.join(adir, "runs"))
    refused("a runs folder that is a symlink into the repository is refused", lambda: P.run_dir(a.acceptance, a.run_id), "git work tree")
check("run dir without --acceptance: build/llm-pilot/RUN_ID",
      P.run_dir(None, "t1") == os.path.join(P.ROOT, "build/llm-pilot", "t1"))

out = subprocess.run([sys.executable, os.path.join(P.ROOT, "scripts/llm_pilot.py"), "--provider", "gemini", "--plan",
                      "--rescore", "same-id", "--run-id", "same-id"], capture_output=True, text=True,
                     env={k: v for k, v in os.environ.items() if not k.endswith("_API_KEY")})
check("--rescore into its own run id is refused (it would overwrite the stored answers)",
      out.returncode != 0 and "overwrite" in out.stdout + out.stderr, (out.stdout + out.stderr)[-300:])

if failures:
    print(f"FAIL test_llm_acceptance: {len(failures)} failed")
    sys.exit(1)
print("ok   test_llm_acceptance")
