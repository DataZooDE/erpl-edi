# /// script
# requires-python = ">=3.10"
# dependencies = ["duckdb==2.0.1"]
# ///
"""Differential check of structural validation against libxml2 (local only, needs xmllint):
for every (file, schema) pair of build/xsd_oracle.csv, validate_document(file, schema := ...) must
report no violation exactly when xmllint accepts the file. Prints every disagreement and a count per
schema (ksef-fa3 covers the 13 committed FA(3) samples and the FA(3) mutants and valid variants of
test/data/xsd_mutants/ksef). The same comparison without a DuckDB build: core_tests "[.xsd_diff]".

    python3 scripts/xsd_oracle.py && uv run --script scripts/xsd_diff.py [extension path]
"""
import collections
import csv
import os
import sys

import duckdb

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
EXT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
    ROOT, "build/release/extension/erpl_edi/erpl_edi.duckdb_extension")


def main() -> int:
    os.chdir(ROOT)
    con = duckdb.connect(config={"allow_unsigned_extensions": "true"})
    con.execute(f"LOAD '{EXT}'")
    rows = list(csv.DictReader(open("build/xsd_oracle.csv")))
    bad = 0
    per_schema = collections.Counter(r["schema"] for r in rows)
    per_schema_bad = collections.Counter()
    for r in rows:
        found = con.execute("SELECT rule, location, message FROM validate_document(?, schema := ?)",
                            [r["file"], r["schema"]]).fetchall()
        ours = len(found) == 0
        theirs = r["xmllint_valid"] == "true"
        if ours != theirs:
            bad += 1
            per_schema_bad[r["schema"]] += 1
            detail = found[0] if found else "(no violation)"
            print(f"DIFF {r['file']} [{r['schema']}]: xmllint={'valid' if theirs else 'invalid'}, ours={detail}")
    for schema in sorted(per_schema):
        print(f"xsd_diff: {schema}: {per_schema[schema]} checks, {per_schema_bad[schema]} disagreements")
    if "ksef-fa3" not in per_schema:
        print("xsd_diff: no FA(3) checks in build/xsd_oracle.csv (run scripts/xsd_oracle.py)")
        bad += 1
    print(f"xsd_diff: {len(rows)} checks, {bad} disagreements with libxml2")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
