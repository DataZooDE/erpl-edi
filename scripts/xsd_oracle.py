#!/usr/bin/env python3
"""Differential oracle for structural validation (local only, needs xmllint): validates every XML file
of the fixture corpus (committed, fetched, and the generated mutants and valid variants) against each
schema set's XSD (the SCHEMA_SETS of codegen/xsd_codegen.py) with libxml2, and writes
build/xsd_oracle.csv:

    file,schema,xmllint_valid

`make xsd_diff` compares it with validate_document per schema (scripts/xsd_diff.py).

    python3 scripts/xsd_oracle.py [-j N]
"""
import csv
import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
XSD = os.path.join(ROOT, "test/data/external/mustang-xsd")
sys.path.insert(0, os.path.join(ROOT, "codegen"))
from xsd_codegen import SCHEMA_SETS  # noqa: E402  (one list: a new schema set is compared automatically)

SCHEMAS = dict(SCHEMA_SETS)
CORPUS = ["test/data/committed", "test/data/external", "test/data/xsd_mutants"]


def root_ns(path):
    with open(path, "rb") as f:
        head = f.read(4096)
    if b"CrossIndustryInvoice" in head:
        return "cii"
    if b"ubl:schema:xsd:Invoice-2" in head:
        return "ubl-invoice"
    if b"ubl:schema:xsd:CreditNote-2" in head:
        return "ubl-creditnote"
    return None


def check(job):
    path, schema = job
    r = subprocess.run(["xmllint", "--noout", "--nonet", "--schema", os.path.join(XSD, SCHEMAS[schema]), path],
                       capture_output=True, text=True)
    if "failed to compile" in r.stderr or "Failed to locate" in r.stderr:
        raise SystemExit(f"xsd_oracle: schema {schema} does not load: {r.stderr.splitlines()[0]}")
    return os.path.relpath(path, ROOT), schema, "true" if r.returncode == 0 else "false"


def main():
    jobs = []
    for top in CORPUS:
        for d, _, fs in os.walk(os.path.join(ROOT, top)):
            if "mustang-xsd" in d:
                continue
            for f in sorted(fs):
                if not f.endswith(".xml"):
                    continue
                p = os.path.join(d, f)
                kind = root_ns(p)
                if kind == "cii":
                    jobs += [(p, s) for s in SCHEMAS if s.startswith("cii-")]
                elif kind:
                    jobs.append((p, kind))
    n = int(sys.argv[sys.argv.index("-j") + 1]) if "-j" in sys.argv else os.cpu_count() or 4
    with ThreadPoolExecutor(n) as ex:
        rows = sorted(ex.map(check, jobs))
    os.makedirs(os.path.join(ROOT, "build"), exist_ok=True)
    out = os.path.join(ROOT, "build/xsd_oracle.csv")
    with open(out, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["file", "schema", "xmllint_valid"])
        w.writerows(rows)
    print(f"xsd_oracle: {len(rows)} checks over {len({r[0] for r in rows})} files -> {out}")


if __name__ == "__main__":
    main()
