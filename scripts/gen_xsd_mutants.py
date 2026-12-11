#!/usr/bin/env python3
"""Generate the XSD negative fixtures under test/data/xsd_mutants/ (deterministic, stdlib only).

KoSIT's negative cases are Schematron failures; for structural validation we derive our own:
scripted mutants of two KoSIT XRechnung invoices (Apache-2.0, committed under
test/data/committed/kosit/standard/), each breaking exactly one XSD rule. expected.csv lists, per
mutant, the schema, the rule validate_document must report first and its XPath location (our
convention: conventional prefixes, 1-based [k] on every step).

Every mutant must be rejected by libxml2 (xmllint) and both bases accepted: the generator checks
that and fails otherwise, so the fixtures cannot drift from the real schemas.

    python3 scripts/gen_xsd_mutants.py
"""
import csv
import os
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
BASE = os.path.join(ROOT, "test/data/committed/kosit/standard")
OUT = os.path.join(ROOT, "test/data/xsd_mutants")
XSD = os.path.join(ROOT, "test/data/external/mustang-xsd")
SCHEMA_FILES = {
    "cii-en16931": "ZF_260/EN16931/Factur-X_EN16931.xsd",
    "ubl-invoice": "UBL_21/maindoc/UBL-Invoice-2.1.xsd",
}
CII = ("01.01a-INVOICE_uncefact.xml", "cii-en16931")
UBL = ("01.01a-INVOICE_ubl.xml", "ubl-invoice")

CII_DOC = "/rsm:CrossIndustryInvoice[1]/rsm:ExchangedDocument[1]"
CII_TX = "/rsm:CrossIndustryInvoice[1]/rsm:SupplyChainTradeTransaction[1]"
CII_LINE2_QTY = CII_TX + "/ram:IncludedSupplyChainTradeLineItem[2]/ram:SpecifiedLineTradeDelivery[1]/ram:BilledQuantity[1]"
UBL_ROOT = "/ubl:Invoice[1]"


def once(text, old, new):
    if text.count(old) < 1:
        raise SystemExit(f"gen_xsd_mutants: '{old[:60]}' not found")
    return text.replace(old, new, 1)


def nth(text, old, new, n):
    """Replace the n-th (1-based) occurrence."""
    pos = -1
    for _ in range(n):
        pos = text.find(old, pos + 1)
        if pos < 0:
            raise SystemExit(f"gen_xsd_mutants: occurrence {n} of '{old[:60]}' not found")
    return text[:pos] + new + text[pos + len(old):]


# (file name, base, mutation, rule, location)
MUTANTS = [
    # --- CII (EN16931 profile schema) ---
    ("cii_missing_id.xml", CII,
     lambda t: once(t, "<ram:ID>123456XX</ram:ID>", ""),
     "xsd.unexpected_element", CII_DOC + "/ram:TypeCode[1]"),
    ("cii_missing_settlement.xml", CII,
     lambda t: t[:t.index("        <ram:ApplicableHeaderTradeSettlement>")]
     + t[t.index("</ram:ApplicableHeaderTradeSettlement>") + len("</ram:ApplicableHeaderTradeSettlement>\n"):],
     "xsd.missing_element", CII_TX),
    ("cii_extra_element.xml", CII,
     lambda t: once(t, "<ram:TypeCode>380</ram:TypeCode>", "<ram:TypeCode>380</ram:TypeCode><ram:Colour>blue</ram:Colour>"),
     "xsd.unexpected_element", CII_DOC + "/ram:Colour[1]"),
    ("cii_wrong_order.xml", CII,
     lambda t: once(t, "<ram:ID>123456XX</ram:ID>\n        <ram:TypeCode>380</ram:TypeCode>",
                    "<ram:TypeCode>380</ram:TypeCode>\n        <ram:ID>123456XX</ram:ID>"),
     "xsd.unexpected_element", CII_DOC + "/ram:TypeCode[1]"),
    ("cii_twice.xml", CII,
     lambda t: once(t, "<ram:TypeCode>380</ram:TypeCode>", "<ram:TypeCode>380</ram:TypeCode><ram:TypeCode>380</ram:TypeCode>"),
     "xsd.too_many", CII_DOC + "/ram:TypeCode[2]"),
    ("cii_bad_decimal.xml", CII,
     lambda t: nth(t, '<ram:BilledQuantity unitCode="XPP">1</ram:BilledQuantity>',
                   '<ram:BilledQuantity unitCode="XPP">1,5</ram:BilledQuantity>', 2),
     "xsd.datatype", CII_LINE2_QTY),
    ("cii_long_unitcode.xml", CII,
     lambda t: nth(t, '<ram:BilledQuantity unitCode="XPP">', '<ram:BilledQuantity unitCode="XPPX">', 2),
     "xsd.length", CII_LINE2_QTY + "/@unitCode"),
    ("cii_text_in_container.xml", CII,
     lambda t: once(t, "<rsm:ExchangedDocument>", "<rsm:ExchangedDocument>stray text"),
     "xsd.text", CII_DOC),
    ("cii_unexpected_attribute.xml", CII,
     lambda t: once(t, "<rsm:ExchangedDocument>", '<rsm:ExchangedDocument status="draft">'),
     "xsd.attribute_unexpected", CII_DOC + "/@status"),
    # --- UBL Invoice ---
    ("ubl_missing_issuedate.xml", UBL,
     lambda t: once(t, "<cbc:IssueDate>2016-04-04</cbc:IssueDate>", ""),
     "xsd.unexpected_element", UBL_ROOT + "/cbc:InvoiceTypeCode[1]"),
    ("ubl_bad_date.xml", UBL,
     lambda t: once(t, "<cbc:IssueDate>2016-04-04</cbc:IssueDate>", "<cbc:IssueDate>2016-13-04</cbc:IssueDate>"),
     "xsd.datatype", UBL_ROOT + "/cbc:IssueDate[1]"),
    ("ubl_id_twice.xml", UBL,
     lambda t: once(t, "<cbc:ID>123456XX</cbc:ID>", "<cbc:ID>123456XX</cbc:ID><cbc:ID>123456XY</cbc:ID>"),
     "xsd.too_many", UBL_ROOT + "/cbc:ID[2]"),
    ("ubl_no_currency.xml", UBL,
     lambda t: once(t, '<cbc:PayableAmount currencyID="EUR">', "<cbc:PayableAmount>"),
     "xsd.attribute_missing", UBL_ROOT + "/cac:LegalMonetaryTotal[1]/cbc:PayableAmount[1]"),
    ("ubl_bad_amount.xml", UBL,
     lambda t: once(t, '<cbc:PayableAmount currencyID="EUR">336.9<', '<cbc:PayableAmount currencyID="EUR">336.9 EUR<'),
     "xsd.datatype", UBL_ROOT + "/cac:LegalMonetaryTotal[1]/cbc:PayableAmount[1]"),
    ("ubl_no_lines.xml", UBL,
     lambda t: t[:t.index("    <cac:InvoiceLine>")] + "</ubl:Invoice>\n",
     "xsd.missing_element", UBL_ROOT),
    ("ubl_foreign_element.xml", UBL,
     lambda t: once(t, "<cbc:InvoiceTypeCode>380</cbc:InvoiceTypeCode>",
                    '<cbc:InvoiceTypeCode>380</cbc:InvoiceTypeCode><x:Note xmlns:x="urn:example:x">n</x:Note>'),
     "xsd.unexpected_element", UBL_ROOT + "/ns1:Note[1]"),
]


def xmllint_ok(path, schema):
    r = subprocess.run(["xmllint", "--noout", "--nonet", "--schema", os.path.join(XSD, SCHEMA_FILES[schema]), path],
                       capture_output=True, text=True)
    return r.returncode == 0, (r.stderr.splitlines() or [""])[0]


def main():
    for base, schema in (CII, UBL):
        ok, err = xmllint_ok(os.path.join(BASE, base), schema)
        if not ok:
            raise SystemExit(f"gen_xsd_mutants: base {base} is not valid for {schema}: {err}")
    os.makedirs(OUT, exist_ok=True)
    rows = []
    for name, (base, schema), fn, rule, location in MUTANTS:
        with open(os.path.join(BASE, base), encoding="utf-8") as f:
            text = f.read()
        mutated = fn(text)
        path = os.path.join(OUT, name)
        with open(path, "w", encoding="utf-8", newline="") as f:
            f.write(mutated)
        ok, err = xmllint_ok(path, schema)
        if ok:
            raise SystemExit(f"gen_xsd_mutants: xmllint accepts the mutant {name}; the mutation is not an XSD error")
        rows.append((name, schema, rule, location, err.split(": ", 1)[-1][:160]))
    with open(os.path.join(OUT, "expected.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(["file", "schema", "rule", "location", "xmllint_first_error"])
        w.writerows(rows)
    print(f"gen_xsd_mutants: {len(rows)} mutants, all rejected by xmllint, bases accepted")


if __name__ == "__main__":
    sys.exit(main())
