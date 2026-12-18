# /// script
# requires-python = ">=3.10"
# dependencies = ["lxml", "pypdf"]
# ///
"""ADR 0011 Tests 2 (a): an e-invoice that went through INVOIC02 and back keeps every term INVOIC02 carries.

For each pair (source, written) of the manifest, the lxml oracle (codegen/golden_terms.py, written from the syntax
bindings) reads every business term of the committed sample and of the XRechnung file written from
invoice_to_invoic02 -> IDoc file -> invoic02_to_invoice. The two must be equal on the terms the INVOIC02 mapping
writes and reads back (CARRIED, from the tables of docs/adr/0011-idoc-to-classes.md, column F = yes), but for the
named exceptions below. The terms the test supplies from the original file (buyer reference, electronic addresses,
seller contact, payment means and accounts, payment terms in text) are not compared: they did not pass the IDoc.

Exceptions, each with its reason; the allowed values come from the mapping file (mapping.csv of the frozen records)
and from the source file, never from erpl_edi:
- lines[].id: POSEX is numbered 1..n by the forward (ADR Q5).
- lines[].unit: a unit the mapping writes as PCE reads back as H87 (ADR decision 3: H87 -> PCE is the two-way row).
- purchase_order_reference: a po_number row turns the quoted reference into SAP's PO number, which reads back.
- buyer.ids / seller.ids: the PARTN of a '*' buyer_partner or vendor row (not invertible) reads back as an id
  without a scheme (ADR decision 3, "Without a row"); for the buyer it replaces the buyer's own identifier (BT-46),
  as the forward writes the company code there.
- lines[].purchase_order_line_reference: with the rules 'as_is,po_dot_item' the forward writes the item of
  '<PO>.<item>'; the reverse applies the first rule (as_is) and reads the item back.
- due_date: net days (a #SKONTO# line at 0.00 %) are written as E1EDK18 003 and read back as baseline + days.
- payment.terms: only the #SKONTO# lines above 0 % are written (E1EDK18 001/002); they are compared as a set.
Decimals compare as numbers, as in scripts/golden_write.py.

    uv run --script scripts/golden_idoc_xrechnung.py MANIFEST.csv MAPPING.csv   # manifest rows: source,written
"""
import csv
import datetime
import os
import re
import sys
from decimal import Decimal, InvalidOperation

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "codegen"))
import golden_terms as GT  # noqa: E402

PARTY = ["name", "address.lines", "address.city", "address.postcode", "address.country", "ids[].id", "ids[].scheme"]
CARRIED = {"number", "issue_date", "type_code", "currency", "purchase_order_reference", "due_date", "payment.terms",
           "lines[].id", "lines[].quantity", "lines[].unit", "lines[].net_amount", "lines[].price.net",
           "lines[].price.base_quantity", "lines[].vat.category", "lines[].vat.rate", "lines[].item.name",
           "lines[].item.seller_item_id", "lines[].item.buyer_item_id", "lines[].item.standard_id.id",
           "lines[].item.standard_id.scheme", "lines[].purchase_order_line_reference",
           "vat_breakdown[].category", "vat_breakdown[].rate", "vat_breakdown[].tax", "vat_breakdown[].taxable",
           "totals.line_net", "totals.tax_exclusive", "totals.tax", "totals.tax_inclusive", "totals.payable"}
# the seller's VAT id is the key of a two-way vendor row; the buyer's is only a key of buyer_partner (KUNDEUINR is
# read, not written: ADR Q14)
CARRIED |= {f"{p}.{f}" for p in ("seller", "buyer") for f in PARTY} | {"seller.vat_id"}
SKONTO = re.compile(r"#SKONTO#TAGE=([0-9]+)#PROZENT=([0-9.]+)#")


def norm(value):
    try:
        return format(Decimal(value).normalize(), "f")
    except (InvalidOperation, ValueError):
        return value


def terms(path):
    out = {}
    for r in GT.terms_of(path):
        f = r["field"]
        if f not in CARRIED or (f.endswith("address.lines") and r["idx"] != "1"):
            continue
        v = r["value"]
        if f == "payment.terms":
            v = sorted((int(d), Decimal(p)) for d, p in SKONTO.findall(v) if Decimal(p) > 0)
            if not v:
                continue
        out[(f, r["idx"] or "")] = v if f == "payment.terms" else norm(v)
    return out


def mapping(path):
    rows = list(csv.DictReader(open(path, encoding="utf-8")))
    po = {r["source"].split("|", 1)[1]: r["target"] for r in rows if r["kind"] == "po_number" and r["target"] != "*"}
    star = {r["target"] for r in rows if r["kind"] in ("buyer_partner", "vendor") and r["source"] == "*"}
    pce = {r["source"] for r in rows if r["kind"] == "unit" and r["target"] == "PCE"} | {"C62", "H87"}
    return po, star, pce


def net_days(source_terms):
    days = [int(d) for d, p in SKONTO.findall(source_terms or "") if Decimal(p) == 0]
    return max(days) if days else None


def main():
    pairs = list(csv.reader(open(sys.argv[1], encoding="utf-8")))
    po, star, pce = mapping(sys.argv[2])
    bad = 0
    for source, written in pairs:
        a, b = terms(source), terms(written)
        raw = {(r["field"], r["idx"]): r["value"] for r in GT.terms_of(source)}
        problems, named = [], []
        for k in sorted(set(a) | set(b)):
            x, y = a.get(k), b.get(k)
            if x == y:
                continue
            f = k[0]
            if f == "lines[].id" and x is not None and y == k[1]:
                named.append("posex")
            elif f == "lines[].unit" and x in pce and y == "H87":
                named.append("unit")
            elif f == "purchase_order_reference" and po.get(x) == y:
                named.append("po_number")
            elif f.endswith(".ids[].id") and y in star:
                named.append("partn")
            elif f == "lines[].purchase_order_line_reference" and x is not None and x.endswith("." + (y or "-")):
                named.append("po_dot_item")
            elif f == "due_date" and x is None and net_days(raw.get(("payment.terms", ""))) is not None and \
                    datetime.date.fromisoformat(y) - datetime.date.fromisoformat(a[("issue_date", "")]) == \
                    datetime.timedelta(days=net_days(raw.get(("payment.terms", "")))):
                named.append("net_days")
            else:
                problems.append(f"{f} [{k[1]}]: {x!r} -> {y!r}"[:120])
        if problems:
            bad += 1
            print(f"  {written} (from {source}):")
            for p in problems[:10]:
                print(f"    {p}")
        elif os.environ.get("VERBOSE"):
            print(f"  {source}: {len(a)} carried terms equal; exceptions {sorted(set(named))}")
    print(f"idoc golden terms: {len(pairs)} XRechnung files, {len(pairs) - bad} equal to their source on what INVOIC02 carries")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
