#!/usr/bin/env -S uv run --script
# /// script
# dependencies = ["lxml"]
# ///
"""Payment data of the committed sample invoices, read with lxml (never with erpl_edi): the oracle of
test/sql/invoic02_terms.test. Usage: uv run --script codegen/golden_payment.py > test/data/golden/invoic02_payment.csv"""
import csv
import glob
import sys

from lxml import etree


def texts(root, path):
    steps = "".join("/*" if s == "*" else "/*[local-name()='%s']" % s for s in path.split("/"))
    return [(e.text or "").strip() for e in root.xpath(steps) if (e.text or "").strip()]


CII = "CrossIndustryInvoice/SupplyChainTradeTransaction/ApplicableHeaderTradeSettlement/"
DOC = "CrossIndustryInvoice/ExchangedDocument/"


def read(root):
    tag = etree.QName(root).localname
    if tag == "CrossIndustryInvoice":
        terms = CII + "SpecifiedTradePaymentTerms/"
        return (texts(root, DOC + "TypeCode"), texts(root, DOC + "IssueDateTime/DateTimeString"),
                texts(root, terms + "DueDateDateTime/DateTimeString"), texts(root, terms + "Description"),
                texts(root, CII + "SpecifiedTradeSettlementPaymentMeans/TypeCode"))
    if tag in ("Invoice", "CreditNote"):
        return (texts(root, tag + "/" + tag + "TypeCode"), texts(root, tag + "/IssueDate"),
                texts(root, tag + "/DueDate") or texts(root, tag + "/PaymentMeans/PaymentDueDate"),
                texts(root, tag + "/PaymentTerms/Note"), texts(root, tag + "/PaymentMeans/PaymentMeansCode"))
    return None


out = csv.writer(sys.stdout, lineterminator="\n")
out.writerow(["path", "type_code", "issue_date", "due_dates", "terms", "means"])
for path in sorted(glob.glob("test/data/committed/kosit/**/*.xml", recursive=True)
                   + glob.glob("test/data/committed/corpus/**/*.xml", recursive=True)
                   + glob.glob("test/data/committed/akretion/xml/*.xml", recursive=True)):
    try:
        row = read(etree.parse(path).getroot())
    except etree.XMLSyntaxError:
        continue
    if row and row[1]:
        day = lambda d: d.replace("-", "")[:8]
        out.writerow([path, row[0][0] if row[0] else "", day(row[1][0]), "|".join(sorted({day(d) for d in row[2]})),
                      "\n".join(row[3]), "|".join(sorted(set(row[4])))])
