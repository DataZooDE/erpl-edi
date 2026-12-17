#!/usr/bin/env python3
"""scripts/check_invoic02_contract.py -- ADR 0011's mapping tables against invoic02_field_contract() (decision 4).

Usage:
    python3 scripts/check_invoic02_contract.py [--adr PATH]

The tables of "## INVOIC02 mapping (reverse ...)" in docs/adr/0011-idoc-to-classes.md are hand-written; the
contract is the code. This reads both and prints one FAIL line per disagreement:

- every field a table row names has contract rows, and each of them has a target the row's Model column names
  (a `derived:` target counts as the row's derived rule), a BT the row's BT column names (a BG stands for its BTs),
  and the direction the F column gives (yes -> both/out, no -> in; "yes (012)" or "024 + E1EDK18" restrict the yes
  to the codes, segments and fields named);
- every contract row (a qualifier field too) is named by some table row;
- a row whose Model is "—" (not read, info) has no contract row;
- a partner role's concept in parentheses ("RS (`seller`)") is what the default mapping says the code means.

The tables name qualifiers by their code (012, RS), the contract by concept (issue_date, seller). As the ADR says
("Codes in this section are the default mapping rows' targets"), a code is the target of an `in` or `both` row of
invoic02_default_mapping(). A table row the parser cannot read is a FAIL too, so the tables stay checkable.

Needs the built shell and extension (DUCKDB, ERPL_EDI_EXTENSION as for check_doc_snippets.py); no erpl_idoc.
Exit 0 when the two agree, 1 on any FAIL, 2 when the shell or the extension is missing.
"""
import argparse
import csv
import io
import os
import re
import subprocess
import sys

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SECTION = "## INVOIC02 mapping (reverse"

SEG_RE = re.compile(r"^(E1ED[A-Z0-9]+|EDI_DC40)$")
CODE_RE = re.compile(r"^\d{3}$")
RANGE_RE = re.compile(r"^(\d{3})[–-](\d{3})$")
FIELD_RE = re.compile(r"^[A-Z][A-Z0-9_]+")
ITEM_SPLIT_RE = re.compile(r",|;|\+|/|\belse\b")
BT_RE = re.compile(r"(B[TG])-(\d+)|[-/](\d+)")
MODEL_RE = re.compile(r"^(\[\d*\]|[A-Za-z_]\w*(?:\[\d*\])?(?:\.\w+(?:\[\d*\])?)*(?:\.\*)?)")
# EN 16931 groups named in the BT column, with their terms
BG = {"BG-1": {"BT-21", "BT-22"}, "BG-20": {f"BT-{n}" for n in range(92, 99)},
      "BG-21": {f"BT-{n}" for n in range(99, 106)}}
ROLE_FAMILY = {"seller": 0, "seller_alt": 0, "buyer": 1, "buyer_alt": 1, "delivery": 2}


def strip_parens(s):
    while True:
        t = re.sub(r"\([^()]*\)", "", s)
        if t == s:
            return s
        s = t


def cells(line):
    return [c.strip() for c in line.strip().strip("|").split("|")]


def tables(text):
    """[(title, header, [(lineno, cells)])] of the reverse mapping section."""
    lines = text.splitlines()
    try:
        start = next(i for i, l in enumerate(lines) if l.startswith(SECTION))
    except StopIteration:
        return None
    out, title, cur = [], "", None
    for i in range(start + 1, len(lines)):
        l = lines[i]
        if l.startswith("## "):
            break
        if l.startswith("**"):
            title = l.strip("* ")
        if l.startswith("|"):
            if cur is None:
                cur = (title, cells(l), [])
                out.append(cur)
            elif not re.match(r"^\|[\s|:-]+\|$", l.strip()):
                cur[2].append((i + 1, cells(l)))
        else:
            cur = None
    return out


def bts(cell):
    """BT-118, -119 -> {BT-118, BT-119}; BG-20/21 -> the BTs of both groups."""
    out, prefix = set(), None
    for m in BT_RE.finditer(cell):
        if m.group(1):
            prefix = m.group(1)
            out.add(f"{prefix}-{m.group(2)}")
        elif prefix:
            out.add(f"{prefix}-{m.group(3)}")
    exp = set()
    for b in out:
        exp |= BG.get(b, {b})
    return exp


def models(cell, base=""):
    """The model paths of a Model cell. `x[]`: `a`, `b` puts x[]. before a and b; `price.net`, `base_quantity`
    is price.base_quantity; `address.lines[1]`, `[2]` is address.lines[2]; base goes before a relative path."""
    out, prefix, prev, prev_end = [], None, None, None
    for m in re.finditer(r"`([^`]+)`", cell):
        mm = MODEL_RE.match(m.group(1))
        if not mm:
            prev = None
            continue
        tok = mm.group(1)
        after = cell[m.end():m.end() + 1]
        between = cell[prev_end:m.start()] if prev_end is not None else None
        if after == ":":
            prefix = tok
            prev, prev_end = None, m.end() + 1
            continue
        if prefix:
            path = prefix + ("" if tok.startswith("[") else ".") + tok
        elif tok.startswith("[") and prev:
            path = re.sub(r"\[\d*\]$", tok, prev)
        elif between == ", " and prev and "." in prev and "." not in tok:
            path = prev.rsplit(".", 1)[0] + "." + tok
        else:
            path = tok
        out.append(path)
        prev, prev_end = path, m.end()
    if base:
        out = [p if p.startswith(base.rstrip(".")) else base + p for p in out]
    return out


def triples(cell, negative):
    """(segment, code or None, field or '*') named by an IDoc cell."""
    out, seg, code = [], None, None
    for item in ITEM_SPLIT_RE.split(strip_parens(cell)):
        words = item.replace("…", " ").split()
        prose = any(re.search(r"[a-z]", w) for w in words)
        emitted, item_code, item_seg = False, None, False
        for w in words:
            w = w.strip(".")
            if SEG_RE.match(w):
                seg, code, item_seg = w, None, True
            elif CODE_RE.match(w):
                code = item_code = w
            elif RANGE_RE.match(w):
                a, b = RANGE_RE.match(w).groups()
                for n in range(int(a), int(b) + 1):
                    if not (negative and prose):
                        out.append((seg, f"{n:03d}", "*"))
                emitted = True
            elif FIELD_RE.match(w) and not SEG_RE.match(w):
                if not (negative and prose):
                    out.append((seg, code, FIELD_RE.match(w).group(0)))
                emitted = True
        if negative and prose:
            continue
        if not emitted and item_code:
            out.append((seg, item_code, "*"))
        elif not emitted and item_seg:
            out.append((seg, None, "*"))
    return out


def f_tokens(cell):
    s = strip_parens(cell) if not cell.startswith("yes") else cell
    return {w for w in re.findall(r"[A-Z0-9_]+", s) if SEG_RE.match(w) or CODE_RE.match(w) or len(w) > 3
            and FIELD_RE.fullmatch(w) and w not in ("GTIN",)}


def expect_direction(fcell, seg, code, field):
    """'both', 'in' or None (not checked) for one triple under an F cell."""
    s = fcell.strip()
    if s.startswith("no"):
        return "in"
    if s in ("—", "derived", ""):
        return None
    inner = re.search(r"\(([^)]*)\)", s)
    toks = f_tokens(inner.group(1) if s.startswith("yes") and inner else s)
    if not toks:
        return "both"
    return "both" if toks & {seg, code, field} else "in"


def query(duckdb, ext, sql):
    r = subprocess.run([duckdb, "-unsigned", "-csv", ":memory:"], input=f"LOAD '{ext}';\n{sql}\n",
                       capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(r.stderr.strip())
    return list(csv.DictReader(io.StringIO(r.stdout)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--adr", default=os.path.join(REPO_ROOT, "docs", "adr", "0011-idoc-to-classes.md"))
    a = ap.parse_args()
    duckdb = os.environ.get("DUCKDB") or os.path.join(REPO_ROOT, "build", "release", "duckdb")
    ext = os.environ.get("ERPL_EDI_EXTENSION") or os.path.join(REPO_ROOT, "build", "release", "extension",
                                                              "erpl_edi", "erpl_edi.duckdb_extension")
    for p in (duckdb, ext):
        if not os.path.exists(p):
            print(f"missing {p}: build first (GEN=ninja make release)", file=sys.stderr)
            return 2
    contract = query(duckdb, ext, "SELECT * FROM invoic02_field_contract();")
    mapping = query(duckdb, ext, "SELECT kind, source, target FROM invoic02_default_mapping() "
                                 "WHERE coalesce(direction, 'out') IN ('in', 'both');")
    concept_code = {(m["kind"], m["source"]): m["target"] for m in mapping}
    code_concept = {(m["kind"], m["target"]): m["source"] for m in mapping}
    for c in contract:
        for k in c:
            if c[k] == "NULL":
                c[k] = None
        if c["qualifier_kind"] is None:
            c["code"] = None
        elif c["qualifier_source"] == "*":
            c["code"] = "*"
        else:
            c["code"] = concept_code.get((c["qualifier_kind"], c["qualifier_source"]), "?")

    fails = []
    adr_rel = os.path.relpath(a.adr, REPO_ROOT)

    def fail(line, msg):
        fails.append(f"FAIL\t{adr_rel}:{line}\t{msg}")

    tabs = tables(open(a.adr, encoding="utf-8").read())
    if not tabs:
        print(f"FAIL\t{adr_rel}\tno section '{SECTION}'")
        return 1

    # rules: (line, triple, models, bts or None for '—', direction cell, role family or None)
    positive, negative = [], []
    roles = {}  # code -> (concept, model prefix, forward)
    for title, header, rows in tabs:
        h = header[0]
        if h == "PARVW":
            for line, c in rows:
                if len(c) != 4:
                    fail(line, f"partner row with {len(c)} cells, expected 4")
                    continue
                pairs = re.findall(r"\b([A-Z]{2})\s*\(`(\w+)`\)", c[0])
                if c[1] == "—":
                    for code in re.findall(r"\b[A-Z]{2}\b", c[0].split(",")[0]):
                        negative.append((line, ("E1EDKA1", code, "*")))
                    continue
                if not pairs:
                    fail(line, f"cannot read the partner roles of '{c[0]}'")
                prefix = (models(c[1]) or [""])[0]
                fwd = set(re.findall(r"\b[A-Z]{2}\b", c[3])) if not c[3].startswith("no") else set()
                for code, concept in pairs:
                    want = code_concept.get(("partner_role", code))
                    if want != concept:
                        fail(line, f"PARVW {code}: the ADR says `{concept}`, the default mapping {want!r}")
                    roles[code] = (concept, prefix, code in fwd)
    for title, header, rows in tabs:
        h = header[0]
        if h == "PARVW":
            continue
        for line, c in rows:
            if h == "IDoc":
                if len(c) != 5:
                    fail(line, f"row with {len(c)} cells, expected 5 (IDoc | Model | BT | F | Rule)")
                    continue
                base = "lines[]." if title.startswith("Items") else ""
                neg = c[1] == "—"
                ts = triples(c[0], neg)
                if not ts and not c[0].startswith("(none)"):
                    fail(line, f"cannot read the IDoc cell '{c[0]}'")
                for t in ts:
                    if neg:
                        negative.append((line, t))
                    else:
                        positive.append((line, t, models(c[1], base), None if c[2] == "—" else bts(c[2]),
                                         expect_direction(c[3], *t)))
            elif h == "SUMID":
                if len(c) != 4:
                    fail(line, f"totals row with {len(c)} cells, expected 4")
                    continue
                if c[0] == "—":
                    continue
                neg = c[1] == "—"
                for t in triples("E1EDS01 " + c[0], neg):
                    t = (t[0], t[1], "SUMME" if t[2] == "*" and not neg else t[2])
                    if neg:
                        negative.append((line, t))
                    else:
                        positive.append((line, t, models(c[1]), bts(c[2]), expect_direction(c[3], *t)))
            elif h == "E1EDKA1 field":
                if len(c) != 4:
                    fail(line, f"partner field row with {len(c)} cells, expected 4")
                    continue
                fields = [FIELD_RE.match(f.strip().replace("…", "")).group(0)
                          for f in strip_parens(c[0]).split(",") if FIELD_RE.match(f.strip())]
                if not fields:
                    fail(line, f"cannot read the field cell '{c[0]}'")
                if not roles:
                    fail(line, "no PARVW table before the partner field table")
                groups = [bts(g) for g in c[2].split(" / ")] if c[2] != "—" else []
                for code, (concept, prefix, fwd) in roles.items():
                    fam = ROLE_FAMILY.get(concept, 2)
                    if len(groups) > 1 and fam >= len(groups):
                        continue  # the BT column has no group for this role: the field is not read for it
                    for f in fields:
                        t = ("E1EDKA1", code, f)
                        if c[1] == "—":
                            negative.append((line, t))
                            continue
                        d = expect_direction(c[3], *t)
                        if d == "both" and not fwd:
                            d = "in"
                        g = groups[fam] if len(groups) > 1 else (groups[0] if groups else None)
                        positive.append((line, t, models(c[1], prefix + "."), g, d))
            else:
                fail(line, f"unknown table (first header cell '{h}')")

    def matches(t, c, any_field=False):
        seg, code, field = t
        if seg != c["segnam"]:
            return False
        if code is not None and c["code"] not in (code, "*"):
            return False
        return any_field or field == "*" or field == c["field_name"]

    def target_ok(target, ms):
        if target.startswith("derived:"):
            return True
        for m in ms:
            if target == m or (m.endswith("[]") and target.startswith(m)) or \
                    (m.endswith(".*") and target.startswith(m[:-1])):
                return True
        return False

    covered = set()
    for line, t, ms, bt, d in positive:
        # the qualifier field of a segment the row names (QUALF, IDDAT, KSCHL, TDID) is the row's too
        quals = {i for i, c in enumerate(contract) if matches(t, c, any_field=True)
                 and c["target"] == "derived:qualifier"}
        covered |= quals
        hits = [i for i, c in enumerate(contract) if matches(t, c) and i not in quals]
        name = f"{t[0]} {t[1] or ''} {t[2]}".replace("  ", " ")
        if not hits and not any(contract[i]["field_name"] == t[2] for i in quals):
            fail(line, f"{name}: the ADR maps it to {ms}, the contract has no row")
            continue
        for i in hits:
            c = contract[i]
            covered.add(i)
            key = f"{c['segnam']} {c['qualifier_source'] or ''} {c['field_name']}".replace("  ", " ")
            if not target_ok(c["target"], ms):
                fail(line, f"{key}: target: ADR {ms}, contract {c['target']!r}")
            cbt = set(c["bt"].split("/")) if c["bt"] else set()
            if bt is None and cbt:
                fail(line, f"{key}: BT: ADR —, contract {c['bt']}")
            elif bt is not None and cbt - bt:
                fail(line, f"{key}: BT: ADR {sorted(bt)}, contract {c['bt']}")
            if d and not (c["direction"] == "in" if d == "in" else c["direction"] in ("both", "out")):
                fail(line, f"{key}: direction: ADR F says {'yes' if d == 'both' else 'no'} ({d}), "
                           f"contract {c['direction']!r}")
    for line, t in negative:
        for c in contract:
            if matches(t, c):
                fail(line, f"{t[0]} {t[1] or ''} {t[2]}: the ADR says not read (—), the contract has "
                           f"{c['segnam']} {c['qualifier_source'] or ''} {c['field_name']} -> {c['target']}")
    for i, c in enumerate(contract):
        if i not in covered:
            fails.append(f"FAIL\tinvoic02_field_contract()\t{c['segnam']} {c['qualifier_source'] or ''} "
                         f"{c['field_name']} -> {c['target']} ({c['direction']}) is in no row of the ADR's tables")
    for f in fails:
        print(f)
    print(f"check_invoic02_contract: {len(contract)} contract rows, {len(positive)} ADR field mappings, "
          f"{len(negative)} not-read fields, {len(fails)} FAIL")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
