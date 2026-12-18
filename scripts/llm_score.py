# /// script
# requires-python = ">=3.10"
# dependencies = ["pypdf", "scipy"]
# ///
"""Scorer of the LLM pilot (ADR 0010, "Truth and scoring").

    uv run --script scripts/llm_score.py --truth build/llm-pilot/truth --run build/llm-pilot/<run-id> \
        [--md OUT.md] [--json OUT.json]

Independent of the extension's LLM code: it shares nothing with src/edi/edi_llm* or hayro. Its own list of scored
paths (the v1 allowlist of ADR 0010 decision 11, written out here), its own normalisation, its own text of the
original PDF (pdftotext, else pypdf; written by scripts/llm_truth.py).

Normalisation: text NFC, trimmed, whitespace collapsed, names case-folded; ids without whitespace, upper-case;
decimals and dates compared as values; codes exact.
Classes per value: correct; wrong (a different value); missing (truth set, nothing extracted: counted as wrong);
hallucination (truth NULL and the value is not in the scorer's text of the original); unscored extra (truth NULL but
the value is in that text). Lists (lines, VAT rows, allowances and charges, accounts) are aligned in order first,
then by an optimal 1:1 assignment (most equal fields; ties keep the printed order); an unmatched truth item is
missing, an unmatched extracted item is hallucination / extra per value. Line-count accuracy is its own metric.
Weights: each file 1 / (files of its group in the configuration x runs), so every group counts once.
"""
import argparse
import collections
import csv
import glob
import json
import math
import os
import random
import re
import subprocess
import sys
import unicodedata
from decimal import Decimal, InvalidOperation

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from llm_private import refuse_in_git_work_tree  # noqa: E402

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))

# ---- the scored paths ----------------------------------------------------------------------------------------------

DATE, DECIMAL, CODE, ID, NAME, FLAG = "date", "decimal", "code", "id", "name", "flag"
_KINDS = {
    "type_code": CODE, "number": ID, "issue_date": DATE, "due_date": DATE, "currency": CODE,
    "buyer_reference": ID, "purchase_order_reference": ID, "sales_order_reference": ID, "contract_reference": ID,
    "despatch_advice_reference": ID, "period_start": DATE, "period_end": DATE, "delivery.date": DATE,
    "payee.name": NAME,
    "payment.means_code": CODE, "payment.reference": ID, "payment.terms": NAME,
    "payment.accounts[].iban": ID, "payment.accounts[].bic": ID,
    "allowances_charges[].is_charge": FLAG, "allowances_charges[].amount": DECIMAL,
    "allowances_charges[].reason": NAME, "allowances_charges[].vat_category": CODE,
    "allowances_charges[].vat_rate": DECIMAL,
    "vat_breakdown[].category": CODE, "vat_breakdown[].rate": DECIMAL, "vat_breakdown[].taxable": DECIMAL,
    "vat_breakdown[].tax": DECIMAL, "vat_breakdown[].exemption_reason": NAME,
    "totals.line_net": DECIMAL, "totals.allowances": DECIMAL, "totals.charges": DECIMAL,
    "totals.tax_exclusive": DECIMAL, "totals.tax": DECIMAL, "totals.tax_inclusive": DECIMAL,
    "totals.prepaid": DECIMAL, "totals.rounding": DECIMAL, "totals.payable": DECIMAL,
    "lines[].id": ID, "lines[].item.name": NAME, "lines[].quantity": DECIMAL, "lines[].unit": CODE,
    "lines[].price.net": DECIMAL, "lines[].net_amount": DECIMAL, "lines[].vat.category": CODE,
    "lines[].vat.rate": DECIMAL,
}
for _p in ("seller", "buyer"):
    _KINDS.update({f"{_p}.name": NAME, f"{_p}.vat_id": ID, f"{_p}.tax_number": ID, f"{_p}.address.lines": NAME,
                   f"{_p}.address.city": NAME, f"{_p}.address.postcode": ID, f"{_p}.address.country": CODE,
                   f"{_p}.contact.email": NAME})
SCORED = dict(sorted(_KINDS.items()))
TEXT_LISTS = {"seller.address.lines", "buyer.address.lines"}  # a list of strings, compared in order
BOOKING = ["number", "issue_date", "seller.name", "seller.vat_id", "currency", "totals.tax", "totals.payable"]
FAMILIES = ["header", "parties", "payment", "allowances", "vat", "totals", "lines"]


def family(path):
    head = path.split(".")[0].split("[")[0]
    return {"seller": "parties", "buyer": "parties", "payee": "parties", "payment": "payment",
            "allowances_charges": "allowances", "vat_breakdown": "vat", "totals": "totals",
            "lines": "lines"}.get(head, "header")


def list_root(path):
    return path.split("[]")[0] + "[]" if "[]" in path else None


LIST_ROOTS = sorted({list_root(p) for p in SCORED if list_root(p)})

# ---- normalisation -------------------------------------------------------------------------------------------------

_WS = re.compile(r"\s+")


def _text(v):
    return _WS.sub(" ", unicodedata.normalize("NFC", str(v))).strip()


def _decimal(v):
    s = str(v).strip().replace(" ", "")
    try:
        d = Decimal(s)
    except InvalidOperation:
        return None
    if not d.is_finite():
        return None
    d = d.normalize()
    return "0" if d == 0 else format(d, "f")


def _date(v):
    s = str(v).strip()
    m = re.match(r"^(\d{4})-(\d{2})-(\d{2})", s)
    if m:
        return "-".join(m.groups())
    m = re.match(r"^(\d{1,2})\.(\d{1,2})\.(\d{4})$", s)
    if m:
        return f"{m.group(3)}-{int(m.group(2)):02d}-{int(m.group(1)):02d}"
    m = re.match(r"^(\d{4})(\d{2})(\d{2})$", s)
    return "-".join(m.groups()) if m else s


#: Asked for without their sign (prompt invoice-v2, edi_llm.cpp); the truth keeps a correction's minus. They align
#: and agree by magnitude (norm); scoring is one-sided (classify).
UNSIGNED = {"allowances_charges[].amount", "totals.allowances", "totals.charges", "totals.prepaid"}


def norm(path, v):
    """The comparable form of a value of a scored path; None for NULL / empty."""
    if v is None:
        return None
    if isinstance(v, bool):
        v = "true" if v else "false"
    if str(v).strip() == "":
        return None
    kind = SCORED.get(path, NAME)
    if kind == DATE:
        return _date(v)
    if kind == DECIMAL:
        d = _decimal(v)
        return d.lstrip("-") if d and path in UNSIGNED else d
    if kind == FLAG:
        return "true" if str(v).strip().lower() in ("true", "1") else "false"
    if kind == CODE:
        return str(v).strip()
    if kind == ID:
        return _WS.sub("", unicodedata.normalize("NFC", str(v))).upper()
    return _text(v).casefold()


# ---- flattening a row ----------------------------------------------------------------------------------------------

def _get(obj, keys):
    for k in keys:
        if not isinstance(obj, dict):
            return None
        obj = obj.get(k)
    return obj


def flatten(row):
    """{(path, idx): raw value} for the scored paths of a row (invoice columns as a dict); idx is the 1-based list
    position as text ("" for a scalar)."""
    out = {}
    for path in SCORED:
        if "[]" in path:
            root, rest = path.split("[]", 1)
            items = _get(row, root.split(".")) or []
            for i, item in enumerate(items, 1):
                v = _get(item, rest.lstrip(".").split("."))
                if v is not None and str(v) != "":
                    out[(path, str(i))] = v
        elif path in TEXT_LISTS:
            for i, v in enumerate(_get(row, path.split(".")) or [], 1):
                if v is not None and str(v) != "":
                    out[(path, str(i))] = v
        else:
            v = _get(row, path.split("."))
            if v is not None and str(v) != "":
                out[(path, "")] = v
    return out


# ---- the scorer's own text -----------------------------------------------------------------------------------------

def pdf_text(path):
    """pdftotext (poppler), else pypdf."""
    try:
        p = subprocess.run(["pdftotext", "-q", "-enc", "UTF-8", path, "-"], capture_output=True, timeout=60)
        if p.returncode == 0:
            return p.stdout.decode("utf-8", errors="replace")
    except (OSError, subprocess.TimeoutExpired):
        pass
    from pypdf import PdfReader
    return "\n".join((pg.extract_text() or "") for pg in PdfReader(path).pages)


_MONTHS = [
    ("january", "januar", "janvier", "jan"), ("february", "februar", "février", "feb", "fév"),
    ("march", "märz", "mars", "mar", "mär"), ("april", "avril", "apr", "avr"), ("may", "mai"),
    ("june", "juni", "juin", "jun"), ("july", "juli", "juillet", "jul"), ("august", "août", "aug"),
    ("september", "septembre", "sep", "sept"), ("october", "oktober", "octobre", "oct", "okt"),
    ("november", "novembre", "nov"), ("december", "dezember", "décembre", "dec", "dez", "déc"),
]
_MONTH_NO = {name: i + 1 for i, names in enumerate(_MONTHS) for name in names}
_NUM = re.compile(r"(?<![\d])[-−]?\d[\d.,'   ]*\d|(?<![\d])\d")


class TextIndex:
    """What the scorer can find in a document's text: normalised text, a compact (no whitespace, upper-case) form,
    every number (both decimal conventions) and every date."""

    def __init__(self, text):
        t = unicodedata.normalize("NFC", text or "")
        self.text = _WS.sub(" ", t).casefold()
        self.compact = _WS.sub("", t).upper()
        self.numbers = set()
        for tok in _NUM.findall(t):
            tok = tok.replace("−", "-").strip()
            for cand in {tok.replace(" ", "").replace(" ", "").replace(" ", "").replace("'", "")}:
                for s in (cand.replace(".", "").replace(",", "."), cand.replace(",", ""), cand):
                    d = _decimal(s)
                    if d is not None:
                        self.numbers.add(d.lstrip("-"))
        self.dates = set()
        for d, m, y in re.findall(r"(?<!\d)(\d{1,2})[./-](\d{1,2})[./-](\d{4}|\d{2})(?!\d)", t):
            yy = int(y) + (2000 if len(y) == 2 else 0)
            for dd, mm in ((int(d), int(m)), (int(m), int(d))):
                if 1 <= mm <= 12 and 1 <= dd <= 31:
                    self.dates.add(f"{yy:04d}-{mm:02d}-{dd:02d}")
        for y, m, d in re.findall(r"(?<!\d)(\d{4})[-/.](\d{1,2})[-/.](\d{1,2})(?!\d)", t):
            self.dates.add(f"{int(y):04d}-{int(m):02d}-{int(d):02d}")
        for y, m, d in re.findall(r"(?<!\d)(20\d{2})(\d{2})(\d{2})(?!\d)", t):
            if 1 <= int(m) <= 12 and 1 <= int(d) <= 31:
                self.dates.add(f"{y}-{m}-{d}")
        low = self.text
        for d, mon, y in re.findall(r"(\d{1,2})(?:er|\.)?\s+([a-zäéû]+)\.?\s+(\d{4})", low):
            if mon in _MONTH_NO:
                self.dates.add(f"{int(y):04d}-{_MONTH_NO[mon]:02d}-{int(d):02d}")
        for mon, d, y in re.findall(r"([a-zäéû]+)\.?\s+(\d{1,2}),?\s+(\d{4})", low):
            if mon in _MONTH_NO:
                self.dates.add(f"{int(y):04d}-{_MONTH_NO[mon]:02d}-{int(d):02d}")

    def has(self, path, value):
        if value is None:
            return False
        kind = SCORED.get(path, NAME)
        n = norm(path, value)
        if n is None:
            return False
        if kind == DECIMAL:
            return n.lstrip("-") in self.numbers
        if kind == DATE:
            return n in self.dates
        if kind == FLAG:
            return True  # never printed as such; an extracted flag is never a hallucination on its own
        if kind in (ID, CODE):
            return _WS.sub("", unicodedata.normalize("NFC", str(value))).upper() in self.compact
        return n in self.text


# ---- scoring one document ------------------------------------------------------------------------------------------

def direction(truth):
    """-1 for a document printed with negative amounts (its truth's line total, else total with tax, else amount due
    is negative), else 1."""
    for p in ("totals.line_net", "totals.tax_inclusive", "totals.payable"):
        d = _decimal(truth.get((p, ""))) if truth.get((p, "")) is not None else None
        if d is not None:
            return -1 if d.startswith("-") else 1
    return 1


def classify(path, truth, value, text, sign=1):
    """`sign`: the document's direction. An unsigned field (UNSIGNED) is scored one-sided: the answer keeps its sign,
    the truth is read in the document's direction, so the asked 0.10 matches a correction's -0.10 and nothing else."""
    t, v = norm(path, truth), norm(path, value)
    if path in UNSIGNED and t is not None:
        ts, vs = _decimal(truth), _decimal(value) if value is not None else None
        if ts is not None:
            t = ts if sign > 0 else (ts[1:] if ts.startswith("-") else ("-" + ts if ts != "0" else ts))
            v = vs
    if t is not None:
        return "correct" if v == t else ("missing" if v is None else "wrong")
    if v is None:
        return None
    return "extra" if text.has(path, value) else "hallucination"


def _items(cells, root):
    """{idx: {path: raw}} of one list root."""
    out = collections.defaultdict(dict)
    for (p, i), v in cells.items():
        if p.startswith(root + ".") or p == root:
            out[int(i)][p] = v
    return out


def align(t_items, e_items, fields):
    """Pairs (truth idx, extracted idx): in order first, then an optimal 1:1 assignment on equal fields."""
    ti, ei = sorted(t_items), sorted(e_items)
    if not ti or not ei:
        return []
    m = [[sum(1 for f in fields if norm(f, t_items[a].get(f)) is not None
              and norm(f, t_items[a].get(f)) == norm(f, e_items[b].get(f))) for b in ei] for a in ti]
    from scipy.optimize import linear_sum_assignment
    cost = [[-m[r][c] + (0.001 if r != c else 0.0) for c in range(len(ei))] for r in range(len(ti))]
    rows, cols = linear_sum_assignment(cost)
    return [(ti[r], ei[c]) for r, c in zip(rows, cols)]


def score_doc(truth, ext, aside, text, only=None):
    """Cells of one document: [{path, t_idx, e_idx, truth, value, cls}] (cls None cells are dropped).
    truth / ext: {(path, idx): raw}; aside: {(path, idx)} of truth cells set aside; only: the paths to score (the
    acceptance run annotates the booking fields only), default every scored path."""
    cells = []
    sign = direction(truth)

    def add(path, ti, ei, tv, ev):
        if (path, ti or "") in aside:
            return
        cls = classify(path, tv, ev, text, sign)
        if cls:
            cells.append({"path": path, "t_idx": ti or "", "e_idx": ei or "", "truth": tv, "value": ev, "cls": cls})

    for path in SCORED:
        if "[]" in path:
            continue
        if path in TEXT_LISTS:
            idxs = sorted({int(i) for (p, i) in list(truth) + list(ext) if p == path})
            for i in idxs:
                add(path, str(i), str(i), truth.get((path, str(i))), ext.get((path, str(i))))
            continue
        add(path, "", "", truth.get((path, "")), ext.get((path, "")))
    for root in LIST_ROOTS:
        fields = [p for p in SCORED if p.startswith(root)]
        t_items, e_items = _items(truth, root), _items(ext, root)
        # truth items that exist only through set-aside cells still occupy an index
        for (p, i) in aside:
            if p.startswith(root):
                t_items.setdefault(int(i), {})
        pairs = align(t_items, e_items, fields)
        t_done, e_done = {a for a, _ in pairs}, {b for _, b in pairs}
        for a, b in pairs:
            for f in fields:
                add(f, str(a), str(b), t_items[a].get(f), e_items[b].get(f))
        for a in sorted(set(t_items) - t_done):
            for f in fields:
                add(f, str(a), "", t_items[a].get(f), None)
        for b in sorted(set(e_items) - e_done):
            for f in fields:
                if (f, "") not in aside:
                    cls = classify(f, None, e_items[b].get(f), text)
                    if cls:
                        cells.append({"path": f, "t_idx": "", "e_idx": str(b), "truth": None,
                                      "value": e_items[b].get(f), "cls": cls})
    return cells if only is None else [c for c in cells if c["path"] in only]


def location(path, e_idx):
    """The map.value location of an extracted cell (1-based): lines[3].net_amount, seller.address.lines[2]."""
    if "[]" in path:
        return path.replace("[]", f"[{e_idx}]", 1)
    if path in TEXT_LISTS:
        return f"{path}[{e_idx}]"
    return path


# ---- statistics ----------------------------------------------------------------------------------------------------

def wilson(k, n, z=1.96):
    if n == 0:
        return (float("nan"), float("nan"))
    p = k / n
    den = 1 + z * z / n
    c = (p + z * z / (2 * n)) / den
    h = z * math.sqrt(p * (1 - p) / n + z * z / (4 * n * n)) / den
    return (max(0.0, c - h), min(1.0, c + h))


def weighted_rate(items):
    """items: [(group, weight, hits, total)] -> sum w*hits / sum w*total."""
    num = sum(w * h for _, w, h, _ in items)
    den = sum(w * t for _, w, _, t in items)
    return num / den if den else float("nan")


def bootstrap(items, reps=2000, seed=20261217):
    """95 % percentile interval of weighted_rate, resampling groups with replacement."""
    by = collections.defaultdict(list)
    for it in items:
        by[it[0]].append(it)
    groups = sorted(by)
    if not groups:
        return (float("nan"), float("nan"))
    rng = random.Random(seed)
    vals = []
    for _ in range(reps):
        sample = [it for g in (rng.choice(groups) for _ in groups) for it in by[g]]
        v = weighted_rate(sample)
        if not math.isnan(v):
            vals.append(v)
    vals.sort()
    if not vals:
        return (float("nan"), float("nan"))
    return (vals[int(0.025 * (len(vals) - 1))], vals[int(0.975 * (len(vals) - 1))])


def pct(values, q):
    v = sorted(values)
    if not v:
        return float("nan")
    k = (len(v) - 1) * q
    lo, hi = math.floor(k), math.ceil(k)
    return v[lo] + (v[hi] - v[lo]) * (k - lo)


BUCKETS = [(0.0, 0.3), (0.3, 0.5), (0.5, 0.8), (0.8, 0.9), (0.9, 1.0001)]

# ---- loading -------------------------------------------------------------------------------------------------------


def load_truth(tdir):
    truth, aside, texts = collections.defaultdict(dict), collections.defaultdict(set), {}
    with open(os.path.join(tdir, "truth.csv"), newline="", encoding="utf-8") as f:
        for r in csv.DictReader(f):
            truth[r["sha256"]][(r["field"], r["idx"])] = r["value"]
    with open(os.path.join(tdir, "disagreements.csv"), newline="", encoding="utf-8") as f:
        for r in csv.DictReader(f):
            aside[r["sha256"]].add((r["field"], r["idx"]))
    for p in glob.glob(os.path.join(tdir, "text", "*.txt")):
        with open(p, encoding="utf-8") as f:
            texts[os.path.basename(p)[:-4]] = f.read()
    no_truth = set()
    with open(os.path.join(tdir, "no_truth.csv"), newline="", encoding="utf-8") as f:
        no_truth = {r["sha256"] for r in csv.DictReader(f)}
    return truth, aside, texts, no_truth


def load_results(rdirs):
    out = []
    for d in rdirs:
        with open(os.path.join(d, "results.jsonl"), encoding="utf-8") as f:
            out += [json.loads(line) for line in f if line.strip()]
    return out


# ---- the report ----------------------------------------------------------------------------------------------------


def analyse(results, truth, aside, texts, only=None):
    idx_cache = {}

    def text_of(sha):
        if sha not in idx_cache:
            idx_cache[sha] = TextIndex(texts.get(sha, ""))
        return idx_cache[sha]

    configs = collections.defaultdict(list)
    for r in results:
        configs[(r["provider"], r["model"], r["derivative"], r["mode"])].append(r)
    report = {}
    for cfg, recs in sorted(configs.items()):
        runs = sorted({r["run"] for r in recs})
        files_per_group = collections.defaultdict(set)
        for r in recs:
            files_per_group[r["group"]].add(r["source_sha256"])
        docs = []
        for r in recs:
            src = r["source_sha256"]
            w = 1.0 / (len(files_per_group[r["group"]]) * len(runs))
            ok = r.get("status") == "extracted" and r.get("invoice") is not None
            ext = flatten(r["invoice"]) if ok else {}
            cells = score_doc(truth.get(src, {}), ext, aside.get(src, set()), text_of(src), only)
            fc = (r.get("extraction") or {}).get("field_confidence") or {}
            warn = collections.defaultdict(set)
            for wv in r.get("warnings") or []:
                warn[wv.get("location") or ""].add(wv.get("rule"))
            for c in cells:
                c["printed"] = c["truth"] is not None and text_of(src).has(c["path"], c["truth"])
                if c["value"] is not None:
                    loc = location(c["path"], c["e_idx"])
                    c["conf"] = fc.get(loc)
                    c["rules"] = sorted(warn.get(loc, ()))
            t_lines = {i for (p, i) in list(truth.get(src, {})) + list(aside.get(src, set())) if p.startswith("lines[]")}
            e_lines = {i for (p, i) in ext if p.startswith("lines[]")}
            booking = [c for c in cells if c["path"] in BOOKING]
            docs.append({"rec": r, "w": w, "ok": ok, "cells": cells, "lines_ok": len(t_lines) == len(e_lines),
                         "booking_ok": ok and all(c["cls"] in ("correct", "extra") for c in booking),
                         "ext": ext})
        report[cfg] = summarise(cfg, docs, runs)
        if only is not None:  # no line items annotated: no line-count measure, only the families scored
            report[cfg]["line_count"] = None
            report[cfg]["only"] = True
    return report


def without_truth(results, truth, aside):
    """The source SHA-256s of results that have neither truth nor set-aside cells (scored against nothing, every
    value would count as extra or hallucination)."""
    return sorted({r["source_sha256"] for r in results} - set(truth) - set(aside))


def report_target(path):
    """A report of the acceptance run holds the owner's values: never inside a git work tree."""
    return refuse_in_git_work_tree(path, "a report of the owner's invoices")


def summarise(cfg, docs, runs):
    s = {"config": cfg, "runs": runs, "docs": len(docs), "files": len({d["rec"]["source_sha256"] for d in docs}),
         "groups": len({d["rec"]["group"] for d in docs}),
         "errors": collections.Counter((d["rec"].get("error") or {}).get("rule") for d in docs if not d["ok"])}
    s["errors"].pop(None, None)
    s["family"] = {}
    for fam in FAMILIES + ["all", "booking"]:
        items, counts = [], collections.Counter()
        for d in docs:
            cs = [c for c in d["cells"] if c["cls"] in ("correct", "wrong", "missing")
                  and (fam == "all" or (fam == "booking" and c["path"] in BOOKING) or family(c["path"]) == fam)]
            if cs:
                items.append((d["rec"]["group"], d["w"], sum(c["cls"] == "correct" for c in cs), len(cs)))
            counts.update(c["cls"] for c in cs)
        printed = []
        for d in docs:
            cs = [c for c in d["cells"] if c["cls"] in ("correct", "wrong", "missing") and c.get("printed")
                  and (fam == "all" or (fam == "booking" and c["path"] in BOOKING) or family(c["path"]) == fam)]
            if cs:
                printed.append((d["rec"]["group"], d["w"], sum(c["cls"] == "correct" for c in cs), len(cs)))
        s["family"][fam] = {"acc": weighted_rate(items), "ci": bootstrap(items), "cells": sum(counts.values()),
                            "acc_printed": weighted_rate(printed), "cells_printed": sum(x[3] for x in printed),
                            "correct": counts["correct"], "wrong": counts["wrong"], "missing": counts["missing"]}
    k = sum(d["booking_ok"] for d in docs)
    s["booking_docs"] = {"k": k, "n": len(docs), "wilson": wilson(k, len(docs)),
                         "weighted": weighted_rate([(d["rec"]["group"], d["w"], d["booking_ok"], 1) for d in docs]),
                         "ci": bootstrap([(d["rec"]["group"], d["w"], d["booking_ok"], 1) for d in docs])}
    k = sum(d["lines_ok"] for d in docs if d["ok"])
    n = sum(1 for d in docs if d["ok"])
    s["line_count"] = {"k": k, "n": n, "wilson": wilson(k, n)}
    ext_cells = [c for d in docs for c in d["cells"] if c["value"] is not None]
    hall = sum(c["cls"] == "hallucination" for c in ext_cells)
    s["hallucination"] = {"k": hall, "n": len(ext_cells), "rate": hall / len(ext_cells) if ext_cells else float("nan"),
                          "extra": sum(c["cls"] == "extra" for c in ext_cells)}
    # confidence buckets: extracted values with a verdict (correct vs wrong / hallucination)
    s["buckets"] = []
    judged = [c for c in ext_cells if c["cls"] in ("correct", "wrong", "hallucination")]
    s["conf_missing"] = sum(1 for c in judged if c.get("conf") is None)
    for lo, hi in BUCKETS:
        cs = [c for c in judged if c.get("conf") is not None and lo <= c["conf"] < hi]
        k = sum(c["cls"] == "correct" for c in cs)
        s["buckets"].append({"lo": lo, "hi": min(hi, 1.0), "n": len(cs), "k": k, "wilson": wilson(k, len(cs))})
    s["doc_conf"] = []
    for lo, hi in BUCKETS:
        ds = [d for d in docs if d["ok"] and lo <= ((d["rec"].get("extraction") or {}).get("confidence") or 0) < hi]
        k = sum(d["booking_ok"] for d in ds)
        s["doc_conf"].append({"lo": lo, "hi": min(hi, 1.0), "n": len(ds), "k": k})
    rules = {}
    for rule in ("llm.not_on_page", "llm.low_confidence"):
        fired = collections.Counter(c["cls"] for c in judged if rule in (c.get("rules") or []))
        total = collections.Counter(c["cls"] for c in judged)
        rules[rule] = {cls: (fired[cls], total[cls]) for cls in ("correct", "wrong", "hallucination")}
    s["rules"] = rules
    # latency, tokens, 429s
    lat = [d["rec"].get("latency_s") for d in docs if d["rec"].get("latency_s") is not None]
    s["latency"] = {"p50": pct(lat, 0.5), "p95": pct(lat, 0.95), "n": len(lat)}
    req = [q for d in docs for q in d["rec"].get("requests") or []]
    rlat = [q["latency_s"] for q in req if q.get("latency_s") is not None]
    s["request_latency"] = {"p50": pct(rlat, 0.5), "p95": pct(rlat, 0.95), "n": len(rlat)}
    s["requests"] = len(req)
    s["status"] = dict(collections.Counter(str(q.get("status")) for q in req))
    s["http_429"] = sum(1 for q in req if q.get("status") == 429)
    tin = [sum((q.get("usage") or {}).get("input", 0) or 0 for q in d["rec"].get("requests") or []) for d in docs]
    tout = [sum((q.get("usage") or {}).get("output", 0) or 0 for q in d["rec"].get("requests") or []) for d in docs]
    s["tokens"] = {"input_mean": sum(tin) / len(tin) if tin else 0, "output_mean": sum(tout) / len(tout) if tout else 0,
                   "input_total": sum(tin), "output_total": sum(tout)}
    # run-to-run agreement
    by = collections.defaultdict(dict)
    for d in docs:
        by[d["rec"]["source_sha256"]][d["rec"]["run"]] = d
    agree = cells = same_booking = pairs = 0
    for sha, rr in by.items():
        if len(runs) < 2 or not all(r in rr for r in runs[:2]):
            continue
        a, b = rr[runs[0]], rr[runs[1]]
        pairs += 1
        na = {k: norm(k[0], v) for k, v in a["ext"].items()}
        nb = {k: norm(k[0], v) for k, v in b["ext"].items()}
        keys = set(na) | set(nb)
        cells += len(keys)
        agree += sum(na.get(k) == nb.get(k) for k in keys)
        same_booking += all(na.get((p, "")) == nb.get((p, "")) for p in BOOKING) and a["ok"] == b["ok"]
    s["agreement"] = {"cells": cells, "agree": agree, "rate": agree / cells if cells else float("nan"),
                      "pairs": pairs, "booking_same": same_booking}
    # worst fields with examples
    per = collections.defaultdict(lambda: {"items": [], "examples": [], "n": 0, "k": 0})
    for d in docs:
        byp = collections.defaultdict(list)
        for c in d["cells"]:
            if c["cls"] in ("correct", "wrong", "missing"):
                byp[c["path"]].append(c)
        for p, cs in byp.items():
            e = per[p]
            k = sum(c["cls"] == "correct" for c in cs)
            e["items"].append((d["rec"]["group"], d["w"], k, len(cs)))
            e["n"] += len(cs)
            e["k"] += k
            for c in cs:
                if c["cls"] != "correct" and len(e["examples"]) < 3 and \
                        all(x[0] != d["rec"]["path"] for x in e["examples"]):
                    e["examples"].append((d["rec"]["path"], c["truth"], c["value"], c["t_idx"]))
    worst = sorted(((p, weighted_rate(e["items"]), e["n"], e["k"], e["examples"]) for p, e in per.items()
                    if e["n"] >= 5), key=lambda x: (x[1], -x[2]))
    s["worst"] = [w for w in worst if w[1] < 1.0][:10]
    s["per_path"] = sorted(((p, weighted_rate(e["items"]), e["n"], e["k"]) for p, e in per.items()), key=lambda x: x[0])
    return s


def fmt_rate(v, ci=None):
    if v is None or (isinstance(v, float) and math.isnan(v)):
        return "n/a"
    out = f"{100 * v:.1f} %"
    if ci and not math.isnan(ci[0]):
        out += f" [{100 * ci[0]:.1f}, {100 * ci[1]:.1f}]"
    return out


def markdown(report):
    L = []
    for cfg, s in report.items():
        prov, model, der, mode = cfg
        L.append(f"### {prov} / {model} / {der} / llm_input '{mode}'\n")
        L.append(f"{s['files']} files in {s['groups']} groups, runs {', '.join(map(str, s['runs']))}: {s['docs']} "
                 f"reads, {s['requests']} HTTP requests (status {s['status']}), 429s: {s['http_429']}; "
                 f"error rows: {dict(s['errors']) or 'none'}.\n")
        L.append("| Path family | Field accuracy, weighted [95 % bootstrap over groups] | cells | correct | wrong "
                 "| missing | accuracy, truth printed on the page (cells) |")
        L.append("|---|---|---|---|---|---|---|")
        for fam in FAMILIES + ["booking", "all"]:
            f = s["family"][fam]
            if s.get("only") and not f["cells"]:
                continue
            L.append(f"| {fam} | {fmt_rate(f['acc'], f['ci'])} | {f['cells']} | {f['correct']} | {f['wrong']} | "
                     f"{f['missing']} | {fmt_rate(f['acc_printed'])} ({f['cells_printed']}) |")
        b = s["booking_docs"]
        L.append("")
        L.append(f"- Every booking field correct: {b['k']} / {b['n']} reads = {fmt_rate(b['k'] / b['n'] if b['n'] else float('nan'), b['wilson'])} "
                 f"(Wilson 95 %); group-weighted {fmt_rate(b['weighted'], b['ci'])} (bootstrap).")
        lc = s["line_count"]
        if lc is not None:
            L.append(f"- Line count right: {lc['k']} / {lc['n']} = {fmt_rate(lc['k'] / lc['n'] if lc['n'] else float('nan'), lc['wilson'])}.")
        h = s["hallucination"]
        L.append(f"- Hallucinations: {h['k']} of {h['n']} extracted values = {fmt_rate(h['rate'])}; unscored extras "
                 f"(truth NULL, value in the text): {h['extra']}.")
        L.append(f"- Latency per file: p50 {s['latency']['p50']:.1f} s, p95 {s['latency']['p95']:.1f} s; per HTTP "
                 f"request p50 {s['request_latency']['p50']:.1f} s, p95 {s['request_latency']['p95']:.1f} s.")
        t = s["tokens"]
        L.append(f"- Tokens per read: {t['input_mean']:.0f} in, {t['output_mean']:.0f} out (total {t['input_total']} in, "
                 f"{t['output_total']} out).")
        a = s["agreement"]
        L.append(f"- Run-to-run agreement: {fmt_rate(a['rate'])} of {a['cells']} extracted cells equal in both runs; "
                 f"booking fields identical in {a['booking_same']} / {a['pairs']} files.")
        L.append("")
        L.append("| Field confidence | n | accuracy [Wilson 95 %] |")
        L.append("|---|---|---|")
        for bk in s["buckets"]:
            flag = " (n < 30)" if bk["n"] < 30 else ""
            L.append(f"| [{bk['lo']:.1f}, {bk['hi']:.1f}{']' if bk['hi'] >= 1 else ')'} | {bk['n']}{flag} | "
                     f"{fmt_rate(bk['k'] / bk['n'] if bk['n'] else float('nan'), bk['wilson'])} |")
        if s["conf_missing"]:
            L.append(f"\n({s['conf_missing']} judged values had no field_confidence entry.)")
        L.append("")
        L.append("| Document confidence | n | every booking field correct |")
        L.append("|---|---|---|")
        for bk in s["doc_conf"]:
            flag = " (n < 30)" if bk["n"] < 30 else ""
            L.append(f"| [{bk['lo']:.1f}, {bk['hi']:.1f}{']' if bk['hi'] >= 1 else ')'} | {bk['n']}{flag} | "
                     f"{bk['k']} |")
        L.append("")
        L.append("| Rule fired on | correct | wrong | hallucination |")
        L.append("|---|---|---|---|")
        for rule, v in s["rules"].items():
            L.append(f"| `{rule}` | " + " | ".join(
                f"{v[c][0]} / {v[c][1]} ({fmt_rate(v[c][0] / v[c][1] if v[c][1] else float('nan'))})"
                for c in ("correct", "wrong", "hallucination")) + " |")
        L.append("")
        if s["worst"]:
            L.append("Worst fields (at least 5 truth cells):\n")
            for p, acc, n, k, ex in s["worst"]:
                L.append(f"- `{p}`: {fmt_rate(acc)} ({k} / {n} cells)")
                for path, tv, ev, ti in ex:
                    L.append(f"  - `{path}`{f' [{ti}]' if ti else ''}: truth {tv!r}, extracted {ev!r}")
            L.append("")
    return "\n".join(L)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--truth", default="build/llm-pilot/truth")
    ap.add_argument("--run", action="append", required=True, help="a run directory (repeatable)")
    ap.add_argument("--acceptance", metavar="DIR",
                    help="score the owner's acceptance run: truth DIR/truth, the booking fields only, every result "
                         "must have truth, --md/--json outside every git work tree")
    ap.add_argument("--md")
    ap.add_argument("--json")
    a = ap.parse_args()
    if a.acceptance:
        a.truth = os.path.join(refuse_in_git_work_tree(a.acceptance, "the acceptance folder"), "truth")
    truth, aside, texts, _ = load_truth(a.truth)
    results = load_results(a.run)
    if a.acceptance:
        missing = without_truth(results, truth, aside)
        if missing:
            raise SystemExit(f"FAIL {len(missing)} results without truth in {a.truth}: "
                             f"{', '.join(m[:12] for m in missing)}")
        a.md, a.json = (report_target(x) if x else None for x in (a.md, a.json))
    report = analyse(results, truth, aside, texts, BOOKING if a.acceptance else None)
    md = markdown(report)
    if a.md:
        with open(a.md, "w", encoding="utf-8") as f:
            f.write(md + "\n")
    else:
        print(md)
    if a.json:
        with open(a.json, "w", encoding="utf-8") as f:
            json.dump({" / ".join(k): v for k, v in report.items()}, f, indent=1, default=str)


if __name__ == "__main__":
    main()
