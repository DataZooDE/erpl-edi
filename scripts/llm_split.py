# /// script
# requires-python = ">=3.10"
# dependencies = ["duckdb==2.0.1"]
# ///
"""The pilot split of ADR 0010 ("Measurement"): test/data/llm/split_v1.csv.

    uv run --script scripts/llm_split.py [--extension EXT] [--out test/data/llm/split_v1.csv] [--check]

Corpus: every PDF (by its %PDF- header) under test/data/committed and test/data/external (`make fixtures`). A file is
an invoice when read_invoice reads it as one (status not 'error' / 'unrecognised'). Invoices are grouped by
(number, seller name, amount payable): the same invoice in several syntaxes, profiles or versions is one group.
The unit of the split is the group. Per source family (the directory under committed/ or external/), the groups are
shuffled with a fixed seed and the first n / 4 (half rounded up) go to `tuning`, the rest to `held`. A group's family is the
family most of its files come from (ties: the alphabetically first). A group with a committed derivative (already
sent to the providers by the CI recordings) is always tuning and counts towards its family's share.

Derivatives (stripped, scan) take their group's split. Two kinds are known:
- test/data/committed/llm/*-stripped.pdf, made by `erpl-edi-llmtools strip` from a committed original
  (test/data/committed/llm/README.md names the source by SHA-256);
- the files listed in build/llm-pilot/derived/derived.csv (scripts/llm_derive.py: tuning groups only; not
  committed, so their rows are carried over from the existing split file: a fresh clone regenerates the same file).

Rows (sorted by split, group, derivative, path): sha256, group, derivative (original | stripped | scan), split
(tuning | held), family, source_sha256 (the original a derivative was made from; empty for an original), path.
Deterministic: the same corpus and derivatives give the same bytes. --check compares with the committed file instead
of writing it.
"""
import argparse
import collections
import csv
import hashlib
import io
import os
import random
import re
import sys

import duckdb

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
EXT = os.path.join(ROOT, "build/release/extension/erpl_edi/erpl_edi.duckdb_extension")
CORPORA = ["test/data/committed", "test/data/external"]
DERIVED_DIR = "test/data/committed/llm"          # committed derivatives (not originals)
DERIVED_CSV = "build/llm-pilot/derived/derived.csv"
OUT = "test/data/llm/split_v1.csv"
SEED = 20261217
TUNING_SHARE = 0.25
FIELDS = ["sha256", "group", "derivative", "split", "family", "source_sha256", "path"]


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def pdfs():
    out = []
    for base in CORPORA:
        for dp, dn, fn in os.walk(os.path.join(ROOT, base), followlinks=True):
            dn.sort()
            for f in sorted(fn):
                p = os.path.join(dp, f)
                with open(p, "rb") as h:
                    if h.read(1024).find(b"%PDF-") >= 0:
                        out.append(os.path.relpath(p, ROOT))
    return sorted(out)


def family(rel):
    return rel.split("/")[3]


def group_id(number, seller, payable):
    key = "\x1f".join([number or "", seller or "", payable or ""])
    return "g" + hashlib.sha256(key.encode("utf-8")).hexdigest()[:10]


def committed_derivatives(files):
    """test/data/committed/llm/*.pdf -> (source sha256, derivative) from the README beside them."""
    readme = os.path.join(ROOT, DERIVED_DIR, "README.md")
    text = open(readme, encoding="utf-8").read() if os.path.exists(readme) else ""
    out = {}
    for rel in files:
        if not rel.startswith(DERIVED_DIR + "/"):
            continue
        sha = sha256(os.path.join(ROOT, rel))
        m = re.search(sha + r"`?\s*\(source\s+`?([0-9a-f]{64})", text)
        if not m:
            raise SystemExit(f"FAIL {rel}: {readme} does not name its source SHA-256")
        kind = "stripped" if "-stripped" in rel else "scan" if "-scan" in rel else None
        if kind is None:
            raise SystemExit(f"FAIL {rel}: unknown derivative kind (expected -stripped or -scan in the name)")
        out[rel] = (m.group(1), kind)
    return out


def build(ext):
    files = pdfs()
    committed_der = committed_derivatives(files)
    originals = [f for f in files if f not in committed_der]
    con = duckdb.connect(config={"allow_unsigned_extensions": "true"})
    con.execute(f"LOAD '{ext}'")
    rows = con.execute(
        "SELECT filename, status, number, seller.name, totals.payable::VARCHAR "
        "FROM read_invoice(?, ignore_errors := true) ORDER BY filename",
        [[os.path.join(ROOT, f) for f in originals]]).fetchall()
    by_file = {os.path.relpath(r[0], ROOT): r for r in rows}
    if set(by_file) != set(originals):
        raise SystemExit(f"FAIL read_invoice returned {len(by_file)} files for {len(originals)} PDFs")
    invoices = {f: r for f, r in by_file.items() if r[1] not in ("error", "unrecognised")}
    not_invoices = sorted(set(originals) - set(invoices))
    groups = collections.defaultdict(list)
    for f, r in invoices.items():
        groups[group_id(r[2], r[3], r[4])].append(f)
    # one family per group, then the split per family
    gfam = {}
    for g, fs in groups.items():
        c = collections.Counter(family(f) for f in fs)
        gfam[g] = sorted(c.items(), key=lambda kv: (-kv[1], kv[0]))[0][0]
    # A group with a committed derivative has already been sent to the providers (CI recordings are made from
    # test/data/committed/llm): it cannot be held back, so it is tuning and counts towards its family's share.
    src_shas = {src for src, _ in committed_der.values()}
    forced = {g for g, fs in groups.items() if any(sha256(os.path.join(ROOT, f)) in src_shas for f in fs)}
    split = {g: "tuning" for g in forced}
    rng = random.Random(SEED)
    for fam in sorted(set(gfam.values())):
        n = sum(1 for g in groups if gfam[g] == fam)
        gs = sorted(g for g in groups if gfam[g] == fam and g not in forced)
        rng.shuffle(gs)
        k = max(0, int(n * TUNING_SHARE + 0.5) - (n - len(gs)))  # half rounds up: a family of 2 gives 1
        for i, g in enumerate(gs):
            split[g] = "tuning" if i < k else "held"
    out, sha_of = [], {}
    for f in sorted(invoices):
        g = group_id(*invoices[f][2:5])
        s = sha256(os.path.join(ROOT, f))
        sha_of[f] = s
        out.append({"sha256": s, "group": g, "derivative": "original", "split": split[g], "family": family(f),
                    "source_sha256": "", "path": f})
    by_sha = {r["sha256"]: r for r in out}
    # (path, source, kind, sha): committed derivatives (hashed here), the rows of the existing split file (local
    # derivatives are not committed, so a fresh clone keeps them from the file), and build/llm-pilot/derived/derived.csv.
    derived = [(rel, src, kind, sha256(os.path.join(ROOT, rel))) for rel, (src, kind) in sorted(committed_der.items())]
    for path, sha_col in ((os.path.join(ROOT, OUT), "sha256"), (os.path.join(ROOT, DERIVED_CSV), "sha256")):
        if os.path.exists(path):
            with open(path, newline="", encoding="utf-8") as f:
                derived += [(r["path"], r["source_sha256"], r["derivative"], r[sha_col]) for r in csv.DictReader(f)
                            if r["derivative"] != "original" and not r["path"].startswith(DERIVED_DIR + "/")]
    seen = {r["sha256"] for r in out}
    for rel, src, kind, s in derived:
        if s in seen:  # listed twice, or a local strip of a committed derivative's source (same bytes)
            continue
        if src not in by_sha:
            raise SystemExit(f"FAIL derivative {rel}: its source {src[:12]}… is not an invoice of the corpus")
        o = by_sha[src]
        seen.add(s)
        out.append({"sha256": s, "group": o["group"], "derivative": kind,
                    "split": o["split"], "family": o["family"], "source_sha256": src, "path": rel})
    order = {"tuning": 0, "held": 1}
    dorder = {"original": 0, "stripped": 1, "scan": 2}
    out.sort(key=lambda r: (order[r["split"]], r["group"], dorder[r["derivative"]], r["path"]))
    stats = {"pdfs": len(files), "original_pdfs": len(originals), "committed_derivatives": len(committed_der),
             "invoices": len(invoices), "not_invoices": not_invoices, "groups": len(groups),
             "largest_group": max(len(v) for v in groups.values()),
             "tuning_groups": sum(1 for v in split.values() if v == "tuning"),
             "held_groups": sum(1 for v in split.values() if v == "held"),
             "families": {fam: (sum(1 for g in gfam if gfam[g] == fam),
                                sum(1 for g in gfam if gfam[g] == fam and split[g] == "tuning"))
                          for fam in sorted(set(gfam.values()))}}
    return out, stats


def render(rows):
    buf = io.StringIO()
    w = csv.DictWriter(buf, fieldnames=FIELDS, lineterminator="\n")
    w.writeheader()
    w.writerows(rows)
    return buf.getvalue()


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--extension", default=EXT)
    ap.add_argument("--out", default=OUT)
    ap.add_argument("--check", action="store_true", help="compare with --out instead of writing it")
    a = ap.parse_args()
    rows, st = build(a.extension)
    print(f"PDFs {st['pdfs']} ({st['original_pdfs']} originals + {st['committed_derivatives']} committed "
          f"derivatives); invoices {st['invoices']}; groups {st['groups']} (largest {st['largest_group']} files); "
          f"tuning {st['tuning_groups']}, held {st['held_groups']}", file=sys.stderr)
    for fam, (n, t) in st["families"].items():
        print(f"  family {fam}: {n} groups, {t} tuning", file=sys.stderr)
    print(f"  not invoices ({len(st['not_invoices'])}): " + ", ".join(st["not_invoices"]), file=sys.stderr)
    text = render(rows)
    path = os.path.join(ROOT, a.out)
    if a.check:
        old = open(path, encoding="utf-8").read() if os.path.exists(path) else ""
        if old != text:
            raise SystemExit(f"FAIL {a.out} is not what scripts/llm_split.py makes from this corpus")
        print(f"ok   {a.out} is current", file=sys.stderr)
        return
    with open(path, "w", encoding="utf-8", newline="") as f:
        f.write(text)
    print(f"wrote {len(rows)} rows to {a.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
