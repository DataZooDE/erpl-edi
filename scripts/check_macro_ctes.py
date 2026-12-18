#!/usr/bin/env python3
"""scripts/check_macro_ctes.py -- every CTE of a registered erpl_edi macro has the reserved prefix __erpl_edi_.

Usage:
    python3 scripts/check_macro_ctes.py               # the lint, and the generated test is current
    python3 scripts/check_macro_ctes.py --names       # the CTE names without the prefix, one per line
    python3 scripts/check_macro_ctes.py --write-test  # (re)writes test/sql/macro_name_capture.test

Why: the macros read the caller's relations with query(), and DuckDB 2.0.1 binds a query() string in the scope of the
macro body that calls it: every CTE of that body, and of each macro around it, defined before the call. A CTE wins
over a table of the same name. So a user table named like an internal CTE (big, d, f, inv, ...) passed as an argument
silently read the CTE instead (phantom rejections). With the prefix only a name the user may not use can be captured.

The lint reads what is registered, not the sources: the definition of every macro the extension adds
(duckdb_functions() of extension erpl_edi), parsed with json_serialize_sql, every cte_map at any
depth, and the query strings inside them ('(SELECT ... FROM __erpl_edi_r0 ...)') parsed again. A definition that
does not parse is a FAIL too, so nothing escapes the check.

test/sql/macro_name_capture.test is generated from the same names: a user table or view named like every CTE (the
name without the prefix) is passed into each relation argument of the user stories, so a new CTE joins the test.

Needs the built shell and extension (DUCKDB, ERPL_EDI_EXTENSION as for check_doc_snippets.py); no erpl_idoc.
Exit 0 when every CTE is prefixed and the test is current, 1 on any FAIL, 2 when the shell or the extension is missing.
"""
import argparse
import json
import os
import re
import subprocess
import sys

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PREFIX = "__erpl_edi_"
TEST = os.path.join("test", "sql", "macro_name_capture.test")
# a string constant that is a query: what the macros hand to query(), sap_idoc_decode_fields and the plan
QUERY_RE = re.compile(r"^\s*\(\s*(SELECT|WITH|FROM)\b", re.I)


def run(duckdb, sql, ext=None):
    pre = f"LOAD '{ext}';\n" if ext else ""
    r = subprocess.run([duckdb, "-no-agent", "-unsigned", "-json", ":memory:"], input=pre + sql,
                       capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(r.stderr.strip())
    out = r.stdout.strip()
    return json.loads(out) if out else []


def sql_str(s):
    return "'" + s.replace("'", "''") + "'"


def parse(duckdb, texts):
    """json_serialize_sql of each text, in order."""
    if not texts:
        return []
    values = ", ".join(f"({i}, {sql_str(t)})" for i, t in enumerate(texts))
    rows = run(duckdb, f"SELECT i, json_serialize_sql(t) AS j FROM (VALUES {values}) v(i, t) ORDER BY i;")
    return [r["j"] if isinstance(r["j"], dict) else json.loads(r["j"]) for r in rows]


def walk(node, ctes, queries):
    if isinstance(node, dict):
        cm = node.get("cte_map")
        if isinstance(cm, dict):
            for e in cm.get("map", []):
                ctes.append(e["key"])
        if node.get("class") == "CONSTANT":
            lit = node.get("literal") or {}
            if lit.get("kind") in ("STRING", "VARCHAR") and isinstance(lit.get("text"), str) \
                    and QUERY_RE.match(lit["text"]):
                queries.append(lit["text"])
        for v in node.values():
            walk(v, ctes, queries)
    elif isinstance(node, list):
        for v in node:
            walk(v, ctes, queries)


def macro_ctes(duckdb, ext):
    """[(macro, cte)] for every CTE of every erpl_edi macro, and [(macro, problem)] for what does not parse."""
    q = ("SELECT DISTINCT function_name AS name, function_type AS type, macro_definition AS def FROM duckdb_functions() "
         "WHERE extension_name = 'erpl_edi' AND function_type IN ('macro', 'table_macro') AND macro_definition IS NOT NULL "
         "ORDER BY ALL;")
    macros = [(r["name"], r["type"], r["def"]) for r in run(duckdb, q, ext)]
    found, problems = [], []
    todo = [(name, d if typ == "table_macro" else "SELECT " + d) for name, typ, d in macros]
    seen = set()
    while todo:
        trees = parse(duckdb, [t for _, t in todo])
        nxt = []
        for (name, text), tree in zip(todo, trees):
            if tree.get("error"):
                problems.append((name, f"does not parse: {tree.get('error_message', '?')} in {text[:120]!r}"))
                continue
            ctes, queries = [], []
            walk(tree, ctes, queries)
            found += [(name, c) for c in ctes]
            for qt in queries:
                s = qt.strip()
                if s.startswith("(") and s.endswith(")"):
                    s = s[1:-1]
                if (name, s) not in seen:
                    seen.add((name, s))
                    nxt.append((name, s))
        todo = nxt
    return macros, found, problems


def short(c):
    return c[len(PREFIX):] if c.lower().startswith(PREFIX) else c


def short_names(found):
    return sorted({short(c) for _, c in found}, key=str.lower)


def reach(macros, found, root):
    """The short CTE names of root and of every macro its definition calls, transitively: the only CTEs that can be
    in scope where a relation argument of root is read."""
    defs = {}
    for name, _, d in macros:
        defs.setdefault(name, []).append(d)
    seen, todo = set(), [root]
    while todo:
        m = todo.pop()
        if m in seen:
            continue
        seen.add(m)
        for d in defs.get(m, []):
            todo += [n for n in defs if n not in seen and re.search(r"(?<![\w.])" + re.escape(n) + r"\s*\(", d)]
    return sorted({short(c) for m, c in found if m in seen}, key=str.lower)


# --- the generated test ------------------------------------------------------------------------------------------
# Inputs under names no macro uses (t_*), the expected values frozen elsewhere:
# - the records of factur-x-en16931.xml: test/data/golden/invoic02_records (make invoic02_golden_check);
# - the rejections of two files: that directory's INDEX.csv;
# - blueseer read back: the hand-read values of test/sql/invoic02_read.test (samples/blueseer/HAND-READ.md).
OK_FILE = "test/data/committed/akretion/xml/factur-x-en16931.xml"
REJ_FILES = ["test/data/committed/akretion/xml/ubl-21-en16931.xml", "test/data/committed/akretion/xml/zugferd-basic.xml"]
GOLDEN = "test/data/golden/invoic02_records/akretion__xml__factur-x-en16931.xml.records.csv"
BLUESEER = "test/data/committed/idoc/samples/blueseer/ACME_IDOC_INVOIC02out.txt"
DICT = "test/data/committed/idoc/invoic02.dict.csv"
STRUCT = "test/data/committed/idoc/invoic02.structure.csv"
BLUESEER_ROW = "0012345678\t2022-10-28\t380\tUSD\tBLUESEER\t7349.6800\t2"
CONTROL = ("{mandt: '001', sndpor: 'SAPEDI', sndprt: 'LS', sndprn: 'EINVOICE', rcvpor: 'SAPA4H', rcvprt: 'LS', "
           "rcvprn: 'A4HCLNT001', credat: DATE '2026-12-11', cretim: '093005'}")
# the stories of section 2 and their relation arguments: (argument, what the table or view holds, view?)
STORIES = {
    "invoice_to_invoic02": [("invoices", "t_inv", False), ("dict", "t_dict", True), ("structure", "t_struct", False),
                            ("mapping", "t_map", True)],
    "invoic02_fields_to_records": [("fields", "t_fields", False), ("dict", "t_dict", False),
                                   ("structure", "t_struct", True)],
    "invoic02_to_invoice": [("idocs", "t_recs", False), ("dict", "t_dict", True), ("mapping", "t_dmap", True)],
}
# section 3: one argument each, the one of the reported bug (a table of invoices) and of the reverse (records)
SINGLE = {"invoice_to_invoic02_rejections": "t_inv3", "invoic02_to_invoice_fields": "t_recs"}


def records_diff(call):
    return (f"WITH t_out AS MATERIALIZED (SELECT COLUMNS(*)::VARCHAR FROM {call})\n"
            "SELECT count(*) FROM ((FROM t_golden EXCEPT ALL FROM t_out) UNION ALL (FROM t_out EXCEPT ALL FROM t_golden));")


def lit(name):
    return "'" + name.replace("'", "''") + "'"


def ident(name):
    return '"' + name.replace('"', '""') + '"'


def records_call(inv, dct, st, mp):
    return (f"invoice_to_invoic02({lit(inv)}, {lit(dct)}, {lit(st)}, mapping := {lit(mp)}, "
            "control := getvariable('ctl'))")


def f2r_call(fields, dct, st):
    return f"invoic02_fields_to_records({lit(fields)}, {lit(dct)}, {lit(st)}, control := getvariable('ctl'))"


def to_invoice_query(idocs, dct, mp):
    return ("SELECT number, issue_date, type_code, currency, seller.name, totals.tax_inclusive, len(lines) "
            f"FROM invoic02_to_invoice({lit(idocs)}, {lit(dct)}, mapping := {lit(mp)});")


def rejections_query(inv, dct, mp):
    return ("SELECT count(*) FROM ((SELECT file, result FROM t_index) EXCEPT ALL\n"
            "  (SELECT filename, string_agg(DISTINCT code || coalesce(' ' || kind || ':' || source, ''), '; '\n"
            "                             ORDER BY code || coalesce(' ' || kind || ':' || source, ''))\n"
            f"   FROM invoice_to_invoic02_rejections({lit(inv)}, {lit(dct)}, mapping := {lit(mp)}) GROUP BY filename));")


def story(macro, a):
    if macro == "invoice_to_invoic02":
        return f"query I\n{records_diff(records_call(*a))}\n----\n0\n"
    if macro == "invoic02_fields_to_records":
        return f"query I\n{records_diff(f2r_call(*a))}\n----\n0\n"
    if macro == "invoic02_to_invoice":
        return f"query TTTTTTI\n{to_invoice_query(*a)}\n----\n{BLUESEER_ROW}\n"
    if macro == "invoice_to_invoic02_rejections":
        return f"query I\n{rejections_query(a[0], 't_dict', 't_map')}\n----\n0\n"
    return (f"query T\nSELECT DISTINCT value FROM invoic02_to_invoice_fields({lit(a[0])}, 't_dict', mapping := 't_dmap') "
            "WHERE target = 'number';\n----\n0012345678\n")


def generate(names, reaches):
    t_names = {"t_inv", "t_inv3", "t_dict", "t_struct", "t_map", "t_overlay", "t_fields", "t_recs", "t_dmap",
               "t_golden", "t_index", "t_out"}
    clash = t_names & {n.lower() for n in names}
    if clash:
        raise SystemExit(f"a CTE is named like an input of the test: {sorted(clash)}")
    o = []
    o.append(f"""# name: {TEST}
# description: A user relation named like an internal CTE of the macros is read as itself, never as the CTE.
#   GENERATED by scripts/check_macro_ctes.py --write-test from the CTE names of the registered macros (without the
#   {PREFIX} prefix); make check_docs fails when it is not current. Do not edit by hand.
#   DuckDB 2.0.1 binds the query() of a relation argument in the macro body's scope, where a CTE of the same name
#   wins over the user's table: invoice_to_invoic02_rejections('big', ...) read the CTE big (mapping rows) and
#   rejected invoices that do not exist. Every relation argument of the user stories gets, in turn, a table or view
#   named like every CTE, and every result is the frozen one:
#   - the records of {OK_FILE.split('/')[-1]}: {GOLDEN} (make invoic02_golden_check);
#   - the rejections of {', '.join(f.split('/')[-1] for f in REJ_FILES)}: INDEX.csv next to it;
#   - blueseer read back: the hand-read values of test/sql/invoic02_read.test (samples/blueseer/HAND-READ.md).
#   Tables of junk rows named like every CTE, not passed to any macro, change nothing either.
#   Needs an erpl_idoc with R1/R2 (ERPL_EDI_IDOC_R1_EXT_DIR, make/edi.mk).
# group: [erpl_edi]

require erpl_edi

require json

require-env ERPL_EDI_IDOC_R1_EXT_DIR

statement ok
SET extension_directory = '{{ERPL_EDI_IDOC_R1_EXT_DIR}}';

statement ok
LOAD erpl_idoc;

statement ok
SET VARIABLE ctl = {CONTROL};

# the inputs, under names no macro uses; the mapping of the frozen records (scripts/freeze_invoic02_golden.sh)
statement ok
CREATE TABLE t_overlay AS FROM read_csv('test/data/golden/invoic02_records/mapping.csv', all_varchar := true, header := true);

statement ok
CREATE TABLE t_map AS
  SELECT d.kind, d.source, d.target, d.note FROM invoic02_default_mapping() d
  WHERE NOT EXISTS (SELECT 1 FROM t_overlay o WHERE o.kind = d.kind AND o.source = d.source)
  UNION ALL SELECT kind, source, coalesce(target, ''), note FROM t_overlay;

statement ok
CREATE TABLE t_dict AS FROM read_csv('{DICT}');

statement ok
CREATE TABLE t_struct AS FROM read_csv('{STRUCT}');

statement ok
CREATE TABLE t_inv AS FROM read_invoice('{OK_FILE}');

statement ok
CREATE TABLE t_inv3 AS FROM read_invoice({[OK_FILE] + REJ_FILES}, ignore_errors := true);

statement ok
CREATE TABLE t_golden AS FROM read_csv('{GOLDEN}', all_varchar := true);

statement ok
CREATE TABLE t_index AS FROM read_csv('test/data/golden/invoic02_records/INDEX.csv', all_varchar := true)
WHERE file IN ({', '.join(lit(f) for f in REJ_FILES)});

statement ok
CREATE TABLE t_fields AS FROM invoice_to_invoic02_fields('t_inv', mapping := 't_map', structure := 't_struct');

statement ok
CREATE TABLE t_recs AS FROM sap_idoc_read_raw('{BLUESEER}', filename := true);

statement ok
CREATE TABLE t_dmap AS FROM invoic02_default_mapping();

# the frozen values themselves: {len(REJ_FILES)} rejected files, {37} records
query II
SELECT (SELECT count(*) FROM t_index WHERE result <> 'frozen'), (SELECT count(*) FROM t_golden);
----
{len(REJ_FILES)}	37

# ================================================================================================================
# 1. tables of junk rows named like every CTE, not passed to any macro
# ================================================================================================================
""")
    each = "foreach n " + " ".join(names) + "\n"
    o.append(each + "\nstatement ok\nCREATE TABLE \"{n}\" AS SELECT 'junk' AS kind, 'junk' AS source, 'junk' AS target, "
             "0 AS document_key, 'E1EDK01' AS segnam, 'BELNR' AS field_name, 'junk' AS value, 0 AS nr;\n\nendloop\n")
    base = {"invoice_to_invoic02": ["t_inv", "t_dict", "t_struct", "t_map"],
            "invoic02_fields_to_records": ["t_fields", "t_dict", "t_struct"],
            "invoic02_to_invoice": ["t_recs", "t_dict", "t_dmap"],
            "invoice_to_invoic02_rejections": ["t_inv3"], "invoic02_to_invoice_fields": ["t_recs"]}
    for macro, args in base.items():
        o.append(story(macro, args))
    o.append(each + "\nstatement ok\nDROP TABLE \"{n}\";\n\nendloop\n")
    o.append("""# ================================================================================================================
# 2. each relation argument of a story named, in turn, like every CTE that can be in scope where the story reads it:
#    the CTEs of the macro and of the macros it calls. Block k passes name k + r to argument r.
# ================================================================================================================
""")
    for macro, roles in STORIES.items():
        ns = reaches[macro]
        o.append(f"# ---- {macro}: {len(ns)} names\n")
        for k in range(len(ns)):
            picked = [ns[(k + r) % len(ns)] for r in range(len(roles))]
            o.append("statement ok\n" + "\n".join(f"CREATE {'VIEW' if view else 'TABLE'} {ident(n)} AS FROM {src}; -- {arg}"
                                                     for (arg, src, view), n in zip(roles, picked)) + "\n")
            o.append(story(macro, picked))
            o.append("statement ok\n" + "\n".join(f"DROP {'VIEW' if view else 'TABLE'} {ident(n)};"
                                                     for (arg, src, view), n in zip(roles, picked)) + "\n")
    o.append("""# ================================================================================================================
# 3. the stories with one relation argument that section 2 does not run: the invoices of the rejections (the reported
#    bug) and the IDocs of the reverse fields, named like every CTE in their scope
# ================================================================================================================
""")
    for macro, src in SINGLE.items():
        o.append(f"foreach n {' '.join(reaches[macro])}\n")
        o.append(f'statement ok\nCREATE TABLE "{{n}}" AS FROM {src};\n')
        o.append(story(macro, ["{n}"]))
        o.append('statement ok\nDROP TABLE "{n}";\n')
        o.append("endloop\n")
    return "\n".join(o)


def main():
    ap = argparse.ArgumentParser()
    g = ap.add_mutually_exclusive_group()
    g.add_argument("--names", action="store_true")
    g.add_argument("--write-test", action="store_true")
    a = ap.parse_args()
    duckdb = os.environ.get("DUCKDB") or os.path.join(REPO_ROOT, "build", "release", "duckdb")
    ext = os.environ.get("ERPL_EDI_EXTENSION") or os.path.join(REPO_ROOT, "build", "release", "extension",
                                                              "erpl_edi", "erpl_edi.duckdb_extension")
    for p in (duckdb, ext):
        if not os.path.exists(p):
            print(f"missing {p}: build first (GEN=ninja make release)", file=sys.stderr)
            return 2
    macros, found, problems = macro_ctes(duckdb, ext)
    names = short_names(found)
    reaches = {m: reach(macros, found, m) for m in list(STORIES) + list(SINGLE)}
    if a.names:
        print("\n".join(names))
        return 0
    path = os.path.join(REPO_ROOT, TEST)
    if a.write_test:
        with open(path, "w") as f:
            f.write(generate(names, reaches))
        print(f"wrote {TEST}: {len(names)} names")
        return 0
    bad = 0
    for name, msg in problems:
        print(f"FAIL macro {name}: {msg}")
        bad += 1
    for name, cte in sorted(set(found)):
        if not cte.lower().startswith(PREFIX):
            print(f"FAIL macro {name}: CTE {cte} has no {PREFIX} prefix; a user table named {cte} passed as an "
                  "argument would read the CTE instead")
            bad += 1
    current = open(path).read() if os.path.exists(path) else None
    if current != generate(names, reaches):
        print(f"FAIL {TEST} is not current for the CTE names: python3 scripts/check_macro_ctes.py --write-test")
        bad += 1
    if bad:
        return 1
    print(f"macro CTEs: {len(set(found))} CTEs of {len(macros)} macros all {PREFIX}*; {TEST} covers {len(names)} names")
    return 0


if __name__ == "__main__":
    sys.exit(main())
