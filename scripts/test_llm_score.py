# /// script
# requires-python = ">=3.10"
# dependencies = ["pypdf", "scipy"]
# ///
"""Unit tests of the pilot scorer (scripts/llm_score.py) with hand-made cases; offline.

    uv run --script scripts/test_llm_score.py
"""
import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import llm_score as S  # noqa: E402

failures = []


def check(name, cond, detail=""):
    print(("PASS " if cond else "FAIL ") + name + ("" if cond else f": {detail}"))
    if not cond:
        failures.append(name)


def eq(name, got, want):
    check(name, got == want, f"got {got!r}, want {want!r}")


# ---- normalisation ----
eq("name: NFC, trimmed, whitespace collapsed, case-folded",
   S.norm("seller.name", "  Müller   GmbH\n"), S.norm("seller.name", "MÜLLER GMBH"))
eq("name: casefold makes ß equal ss", S.norm("buyer.name", "Straße"), S.norm("buyer.name", "STRASSE"))
eq("id: spaces removed, upper-case", S.norm("payment.accounts[].iban", "de88 2008 0000 0970 3757 00"),
   "DE88200800000970375700")
eq("id: vat id with spaces", S.norm("seller.vat_id", "FR 05 987 654 321"), S.norm("seller.vat_id", "FR05987654321"))
eq("decimal: value, not text", S.norm("totals.payable", "104.9000"), S.norm("totals.payable", "104.9"))
eq("decimal: 100 = 100.00 = 1E2", {S.norm("totals.tax", v) for v in ("100", "100.00", "1E2")}, {"100"})
eq("decimal: -0 is 0", S.norm("totals.rounding", "-0.00"), "0")
check("decimal: sign matters", S.norm("totals.payable", "-8.79") != S.norm("totals.payable", "8.79"))
# the prompt (edi_llm.cpp, invoice-v2) asks for these four without their sign; the truth (the XML) keeps a
# correction's minus: compare magnitudes, as the reader's own totals check does
for p in ("allowances_charges[].amount", "totals.allowances", "totals.charges", "totals.prepaid"):
    eq(f"decimal: {p} aligns without its sign", S.norm(p, "-0.10"), S.norm(p, "0.1000"))
# One list in four places (prompt, rater, scorer; the totals check reads them as magnitudes): pinned to the prompt's
# field table, whose descriptions say "without its sign".
import re as _re
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
_src = open(os.path.join(ROOT, "src/edi/edi_llm.cpp"), encoding="utf-8").read()
_asked = set(_re.findall(r'\{"([a-z_.\[\]]+)", ValueKind::Decimal, "[^"]*without its sign', _src))
_rater = open(os.path.join(ROOT, "src/edi/edi_llm_confidence.cpp"), encoding="utf-8").read()
_m = _re.search(r"bool AskedUnsigned\(.*?\n\}", _rater, _re.S)
eq("unsigned: the scorer's list is the prompt's", S.UNSIGNED, _asked)
eq("unsigned: the rater's list is the prompt's", set(_re.findall(r'"([a-z_.\[\]]+)"', _m.group(0))) if _m else None,
   _asked)
# Scoring is one-sided: the answer keeps its sign (a minus breaks the contract), the truth is read in the document's
# direction (the sign of its line total): on a correction printed negative the XML's -0.10 is the asked 0.10; on a
# positive invoice an XML allowance of -0.10 adds, which an unsigned answer cannot say.
A = "allowances_charges[].amount"
eq("unsigned: correction, truth -0.10, answer 0.10", S.classify(A, "-0.10", "0.1000", None, -1), "correct")
eq("unsigned: correction, answer -0.10 breaks the contract", S.classify(A, "-0.10", "-0.10", None, -1), "wrong")
eq("unsigned: invoice, truth 0.10, answer 0.10", S.classify(A, "0.10", "0.10", None, 1), "correct")
eq("unsigned: invoice, truth -0.10 (adds), answer 0.10", S.classify(A, "-0.10", "0.10", None, 1), "wrong")
eq("unsigned: correction, truth +0.10 (adds), answer 0.10", S.classify(A, "0.10", "0.10", None, -1), "wrong")
eq("signed fields are unchanged", S.classify("totals.payable", "-8.79", "-8.79", None, -1), "correct")
eq("direction of a document: line total, else total with tax, else amount due",
   [S.direction({("totals.line_net", ""): "-7.90"}), S.direction({("totals.tax_inclusive", ""): "0"}),
    S.direction({("totals.payable", ""): "-1"}), S.direction({})], [-1, 1, -1, 1])
eq("decimal: garbage is None", S.norm("totals.payable", "abc"), None)
eq("date: ISO with time", S.norm("issue_date", "2026-01-31 00:00:00"), "2026-01-31")
eq("date: German form", S.norm("issue_date", "31.1.2026"), "2026-01-31")
eq("code: exact (case kept)", S.norm("currency", " EUR "), "EUR")
check("code: case matters", S.norm("lines[].unit", "h87") != S.norm("lines[].unit", "H87"))
eq("flag: bool and text", (S.norm("allowances_charges[].is_charge", False),
                           S.norm("allowances_charges[].is_charge", "true")), ("false", "true"))
eq("empty is NULL", (S.norm("number", ""), S.norm("number", "   "), S.norm("number", None)), (None, None, None))

# ---- flattening ----
row = {"number": "F1", "issue_date": "2026-01-31", "seller": {"name": "A", "address": {"lines": ["x", "y"]}},
       "lines": [{"id": "1", "price": {"net": "2.5"}}, {"id": "2", "item": {"name": "B"}}],
       "payment": {"accounts": [{"iban": "DE1"}]}, "totals": {"payable": None}}
flat = S.flatten(row)
eq("flatten: scalars, text lists and lists, 1-based", sorted(flat), sorted([
    ("number", ""), ("issue_date", ""), ("seller.name", ""), ("seller.address.lines", "1"),
    ("seller.address.lines", "2"), ("lines[].id", "1"), ("lines[].price.net", "1"), ("lines[].id", "2"),
    ("lines[].item.name", "2"), ("payment.accounts[].iban", "1")]))
eq("flatten: NULL leaves are absent", ("totals.payable", "") in flat, False)
eq("location: list cells use the extracted index", S.location("lines[].net_amount", "3"), "lines[3].net_amount")
eq("location: text list", S.location("seller.address.lines", "2"), "seller.address.lines[2]")

# ---- the text index ----
T = S.TextIndex("Rechnung Nr. RE 2020/508\nDatum: 21.11.2020  Fällig 12 décembre 2020\nGesamt 1.234,56 EUR\n"
                "Total due: 2,500.00\nIBAN DE88 2008 0000 0970 3757 00\nBei Spiel GmbH")
check("text: German amount", T.has("totals.payable", "1234.56"))
check("text: English amount", T.has("totals.payable", "2500"))
check("text: amount sign ignored (credit notes print positive)", T.has("totals.payable", "-1234.56"))
check("text: an amount not printed", not T.has("totals.payable", "99.99"))
check("text: German date", T.has("issue_date", "2020-11-21"))
check("text: French month name", T.has("due_date", "2020-12-12"))
check("text: a date not printed", not T.has("due_date", "2020-12-13"))
check("text: id without spaces", T.has("payment.accounts[].iban", "DE88200800000970375700"))
check("text: id with spaces", T.has("number", "RE 2020/508"))
check("text: name case-insensitive", T.has("seller.name", "BEI SPIEL GMBH"))
check("text: name not printed", not T.has("buyer.name", "Theodor Est"))

# ---- classes ----
eq("class: correct", S.classify("totals.payable", "104.90", "104.9", T), "correct")
eq("class: wrong", S.classify("totals.payable", "104.90", "105", T), "wrong")
eq("class: missing", S.classify("totals.payable", "104.90", None, T), "missing")
eq("class: hallucination (truth NULL, not in text)", S.classify("buyer.name", None, "Theodor Est", T), "hallucination")
eq("class: unscored extra (truth NULL, in text)", S.classify("seller.name", None, "Bei Spiel GmbH", T), "extra")
eq("class: both NULL is no cell", S.classify("buyer.name", None, None, T), None)


def cls_of(cells, path, t_idx=None, e_idx=None):
    return [c["cls"] for c in cells if c["path"] == path
            and (t_idx is None or c["t_idx"] == t_idx) and (e_idx is None or c["e_idx"] == e_idx)]


# ---- lines: in order, then optimal 1:1 ----
truth = {("number", ""): "F1",
         ("lines[].id", "1"): "1", ("lines[].item.name", "1"): "Apple", ("lines[].net_amount", "1"): "10",
         ("lines[].id", "2"): "2", ("lines[].item.name", "2"): "Pear", ("lines[].net_amount", "2"): "20",
         ("lines[].id", "3"): "3", ("lines[].item.name", "3"): "Plum", ("lines[].net_amount", "3"): "30"}
# extracted in another order, the middle line lost, one invented line
ext = {("number", ""): "F1",
       ("lines[].id", "1"): "3", ("lines[].item.name", "1"): "Plum", ("lines[].net_amount", "1"): "30",
       ("lines[].id", "2"): "1", ("lines[].item.name", "2"): "Apple", ("lines[].net_amount", "2"): "10",
       ("lines[].id", "3"): "9", ("lines[].item.name", "3"): "Cherry", ("lines[].net_amount", "3"): "77"}
empty = S.TextIndex("")
cells = S.score_doc(truth, ext, set(), empty)
eq("lines: reordered lines are matched by content", (cls_of(cells, "lines[].item.name", "1", "2"),
                                                     cls_of(cells, "lines[].item.name", "3", "1")),
   (["correct"], ["correct"]))
eq("lines: the lost truth line pairs with the leftover (wrong) or is missing",
   sorted(cls_of(cells, "lines[].item.name", "2")), ["wrong"])
eq("lines: number correct", cls_of(cells, "number"), ["correct"])
same = S.score_doc(truth, dict(truth), set(), empty)
eq("lines: identical lines keep the printed order", sorted({(c["t_idx"], c["e_idx"]) for c in same if c["t_idx"]}),
   [("", ""), ("1", "1"), ("2", "2"), ("3", "3")][1:])
# tie: two identical lines must stay in order
tt = {("lines[].item.name", "1"): "X", ("lines[].item.name", "2"): "X"}
tie = S.score_doc(tt, dict(tt), set(), empty)
eq("lines: ties keep the printed order", sorted((c["t_idx"], c["e_idx"]) for c in tie), [("1", "1"), ("2", "2")])
# more extracted lines than truth lines: the unmatched one is hallucination or extra per value
short = {("lines[].item.name", "1"): "Apple", ("lines[].net_amount", "1"): "10"}
more = {("lines[].item.name", "1"): "Apple", ("lines[].net_amount", "1"): "10",
        ("lines[].item.name", "2"): "Shipping", ("lines[].net_amount", "2"): "4.95"}
cs = S.score_doc(short, more, set(), S.TextIndex("Shipping 4,95"))
eq("lines: an unmatched extracted line printed on the page is an unscored extra",
   sorted(c["cls"] for c in cs if c["e_idx"] == "2"), ["extra", "extra"])
cs = S.score_doc(short, more, set(), empty)
eq("lines: an unmatched extracted line not on the page is hallucination",
   sorted(c["cls"] for c in cs if c["e_idx"] == "2"), ["hallucination", "hallucination"])
cs = S.score_doc(truth, {}, set(), empty)
eq("lines: nothing extracted: every truth cell missing", {c["cls"] for c in cs}, {"missing"})

# ---- set-aside cells are never scored ----
cs = S.score_doc({("number", ""): "F1"}, {("number", ""): "F2", ("currency", ""): "EUR"},
                 {("number", ""), ("currency", "")}, empty)
eq("set aside: no cell for a set-aside path", cs, [])

# ---- statistics ----
lo, hi = S.wilson(8, 10)
check("wilson: 8/10 is about [0.49, 0.94]", abs(lo - 0.490) < 0.005 and abs(hi - 0.943) < 0.005, (lo, hi))
lo, hi = S.wilson(0, 10)
check("wilson: 0/10 starts at 0", lo == 0.0 and 0.25 < hi < 0.32, (lo, hi))
check("wilson: n = 0 is nan", math.isnan(S.wilson(0, 0)[0]))
# group weights: a group with 4 files counts as much as a group with 1 file
items = [("g1", 0.25, 1, 1)] * 4 + [("g2", 1.0, 0, 1)]
eq("weighted rate: groups count once", S.weighted_rate(items), 0.5)
lo, hi = S.bootstrap(items, reps=500)
check("bootstrap: interval contains the estimate, inside [0, 1]", 0 <= lo <= 0.5 <= hi <= 1, (lo, hi))
eq("bootstrap: one group, all correct", S.bootstrap([("g", 1.0, 3, 3)], reps=50), (1.0, 1.0))
eq("percentile", (S.pct([1, 2, 3, 4], 0.5), S.pct([5], 0.95)), (2.5, 5))
eq("family of paths", [S.family(p) for p in ("number", "seller.vat_id", "payee.name", "payment.terms",
                                              "vat_breakdown[].tax", "totals.payable", "lines[].id",
                                              "allowances_charges[].amount", "delivery.date")],
   ["header", "parties", "parties", "payment", "vat", "totals", "lines", "allowances", "header"])
eq("scored paths: the v1 allowlist (63 paths) without document_kind", len(S.SCORED), 62)

# ---- acceptance: only the booking fields are annotated (ADR 0010, "Acceptance") ----
bt = {("number", ""): "RE-7", ("issue_date", ""): "2026-04-15", ("seller.name", ""): "Beispiel GmbH",
      ("currency", ""): "EUR", ("totals.tax", ""): "19.00", ("totals.payable", ""): "119.00"}
bx = dict(bt)
bx[("buyer.name", "")] = "Kunde AG"            # annotated nowhere: not a hallucination when only booking counts
bx[("lines[].quantity", "0")] = "1"
bx[("seller.vat_id", "")] = "DE123456789"      # booking field with truth absent, not on the page: a hallucination
bcells = S.score_doc(bt, bx, set(), empty, only=S.BOOKING)
eq("acceptance: only booking paths are scored", sorted({c["path"] for c in bcells}), sorted(S.BOOKING))
eq("acceptance: an absent booking value invented is a hallucination",
   [c["cls"] for c in bcells if c["path"] == "seller.vat_id"], ["hallucination"])
eq("acceptance: the annotated booking values are correct",
   sorted(c["cls"] for c in bcells if c["path"] != "seller.vat_id"), ["correct"] * 6)
eq("default: every scored path still counts", "buyer.name" in {c["path"] for c in S.score_doc(bt, bx, set(), empty)}, True)

# ---- crew review 2026-12-18 (F2-F4): the acceptance report ----
import tempfile  # noqa: E402
rec = {"provider": "gemini", "model": "m", "derivative": "original", "mode": "pdf", "run": 1, "group": "g",
       "source_sha256": "a" * 64, "path": "/owner/x.pdf", "status": "extracted", "requests": [{"status": 200}],
       "latency_s": 1.0, "warnings": [],
       "invoice": {"number": "RE-7", "lines": [{"quantity": "1"}, {"quantity": "2"}]},
       "extraction": {"field_confidence": {"number": 1.0}}}
rep = S.analyse([rec], {"a" * 64: {("number", ""): "RE-7"}}, {}, {}, only=S.BOOKING)
s1 = next(iter(rep.values()))
eq("acceptance: no line-count measure without annotated lines", s1["line_count"], None)
check("acceptance: the markdown leaves out the line count", "Line count" not in S.markdown(rep))
check("acceptance: families outside booking are left out", "| lines |" not in S.markdown(rep))
eq("acceptance: results without truth are named", S.without_truth([rec, dict(rec, source_sha256="b" * 64)],
                                                                   {"a" * 64: {}}, {}), ["b" * 64])
try:
    S.report_target(os.path.join(S.ROOT, "docs", "acceptance.md"))
    check("a report inside the repository is refused", False, "not refused")
except SystemExit as e:
    check("a report inside the repository is refused", "git work tree" in str(e), str(e))
with tempfile.TemporaryDirectory() as d:
    eq("a report outside any git work tree is allowed", S.report_target(os.path.join(d, "a.md")),
       os.path.join(os.path.realpath(d), "a.md"))

if failures:
    raise SystemExit(f"FAIL test_llm_score: {len(failures)} check(s)")
print("ok   test_llm_score")
