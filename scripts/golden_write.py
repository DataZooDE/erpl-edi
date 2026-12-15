# /// script
# requires-python = ">=3.10"
# dependencies = ["lxml", "pypdf"]
# ///
"""Writers checked by the independent oracle (make oracle, ADR 0005).

The lxml oracle (codegen/golden_terms.py, written from the syntax bindings) reads every business term of a
committed sample and of the file erpl_edi wrote from it. The two sets must be equal. A writer that puts a term where
the binding does not, and a reader that looks for it in the same wrong place, pass the SQL round trip but fail here.

The only differences allowed are the ones ADR 0005 names:
- specification_id is the format's own (checked in test/sql/write_roundtrip.test);
- an exemption code may be added for K, O, AE, G;
- XRechnung and Peppol add their business process;
- the CII reader trims a leading line break of a note.

Decimals compare as numbers. Attachments are left out, as in test/sql/en16931_terms.test.

    uv run --script scripts/golden_write.py MANIFEST.csv   # rows: source,written
"""
import csv
import os
import sys
from decimal import Decimal, InvalidOperation

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "codegen"))
import golden_terms as GT  # noqa: E402

ADDED_OK = {"vat_breakdown[].exemption_code", "business_process"}


def norm(field, value):
    if field.endswith("notes[].text"):
        return value.strip("\n")
    try:
        return format(Decimal(value).normalize(), "f")
    except (InvalidOperation, ValueError):
        return value


def terms(path):
    out = {}
    for r in GT.terms_of(path):
        if r["field"].startswith("attachments") or r["field"] == "specification_id":
            continue
        out[(r["field"], r["idx"] or "")] = norm(r["field"], r["value"])
    return out


def main():
    rows = list(csv.reader(open(sys.argv[1], encoding="utf-8")))
    bad = 0
    for source, written in rows:
        a, b = terms(source), terms(written)
        problems = []
        for k in sorted(set(a) | set(b)):
            if k not in b:
                problems.append(f"lost {k[0]} [{k[1]}] = {a[k][:60]!r}")
            elif k not in a:
                if k[0] not in ADDED_OK:
                    problems.append(f"added {k[0]} [{k[1]}] = {b[k][:60]!r}")
            elif a[k] != b[k]:
                problems.append(f"changed {k[0]} [{k[1]}]: {a[k][:50]!r} -> {b[k][:50]!r}")
        if problems:
            bad += 1
            print(f"  {written} (from {source}):")
            for p in problems[:8]:
                print(f"    {p}")
    print(f"golden terms: {len(rows)} written files, {len(rows) - bad} equal to their source")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
