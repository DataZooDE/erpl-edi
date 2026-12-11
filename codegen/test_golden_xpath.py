"""Tests for the independent XPath oracle. Expected values were typed in by
reading the XML by eye (the element read is named in each comment)."""
import csv
import importlib.util
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent
SCRIPT = ROOT / "codegen" / "golden_xpath.py"
COMMITTED = ROOT / "test" / "data" / "committed"
EXTERNAL = ROOT / "test" / "data" / "external"


def load():
    spec = importlib.util.spec_from_file_location("golden_xpath", SCRIPT)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


@pytest.fixture(scope="module")
def g():
    return load()


def need(p: Path) -> Path:
    if not p.exists():
        pytest.skip(f"{p} not available")
    return p


def test_kosit_0101a_uncefact(g):
    r = g.extract(COMMITTED / "kosit/standard/01.01a-INVOICE_uncefact.xml")
    assert r["syntax"] == "cii"
    assert r["number"] == "123456XX"            # rsm:ExchangedDocument/ram:ID
    assert r["type_code"] == "380"              # ram:TypeCode
    assert r["issue_date"] == "2016-04-04"      # DateTimeString format=102 20160404
    assert r["currency"] == "EUR"               # ram:InvoiceCurrencyCode
    assert r["buyer_reference"] == "04011000-12345-03"  # ram:BuyerReference
    assert r["seller_name"] == "[Seller name]"
    assert r["seller_country"] == "DE"
    assert r["buyer_name"] == "[Buyer name]"
    assert r["line_count"] == "2"               # two IncludedSupplyChainTradeLineItem
    # 3 ApplicableTradeTax in the file, 2 are line level -> 1 header row
    assert r["vat_rows"] == "1"
    assert r["line_net_total"] == "314.86"      # LineTotalAmount in monetary summation
    assert r["tax_exclusive"] == "314.86"       # TaxBasisTotalAmount
    assert r["tax_total"] == "22.04"            # TaxTotalAmount currencyID=EUR
    assert r["payable"] == "336.9"              # DuePayableAmount (not normalised)


def test_ubl_credit_note_381_and_line_count(g):
    r = g.extract(need(EXTERNAL / "peppol-billing/base-creditnote-correction.xml"))
    assert r["syntax"] == "ubl"
    assert r["type_code"] == "381"              # cbc:CreditNoteTypeCode
    assert r["number"] == "Snippet1"            # cbc:ID
    assert r["issue_date"] == "2017-11-13"
    assert r["line_count"] == "2"               # two cac:CreditNoteLine
    assert r["payable"] == "1656.25"            # cbc:PayableAmount


def test_pdf_matches_cii_for_einfach(g):
    pdf = g.extract(COMMITTED / "corpus/FX/EN16931_Einfach.pdf")
    cii = g.extract(COMMITTED / "corpus/CII/EN16931_Einfach.cii.xml")
    assert cii["number"] == "471102"            # ram:ID under ExchangedDocument
    assert cii["payable"] == "529.87"           # DuePayableAmount
    assert pdf["syntax"] == "cii"
    assert pdf["number"] == cii["number"]
    assert pdf["payable"] == cii["payable"]


def test_minimum_has_no_lines(g):
    r = g.extract(COMMITTED / "akretion/xml/factur-x-minimum.xml")
    assert r["line_count"] == "0"               # MINIMUM has no line items
    assert r["number"] == "F20260023"           # ExchangedDocument/ram:ID
    assert r["payable"] == "104.90"             # DuePayableAmount, text kept as written
    assert r["first_line_id"] == ""


def test_ubl_invoice_fields(g):
    r = g.extract(COMMITTED / "akretion/xml/ubl-21-en16931.xml")
    assert r["syntax"] == "ubl"
    assert r["number"] == "F124212"             # cbc:ID line 6
    assert r["issue_date"] == "2026-06-17"
    assert r["due_date"] == "2026-07-16"
    assert r["type_code"] == "380"
    assert r["currency"] == "EUR"
    assert r["seller_name"] == "Au bon moulin"  # AccountingSupplierParty RegistrationName


def test_ubl_selfbilling_389(g):
    r = g.extract(COMMITTED / "corpus/UBL/EN16931_Gutschrift.ubl.xml")
    assert r["type_code"] == "389"              # cbc:InvoiceTypeCode
    assert r["number"] == "471102"
    assert r["payable"] == "529.87"             # cbc:PayableAmount


def test_cii_subinvoice_lines_counted(g):
    d = need(EXTERNAL / "mustang-zf252/4. EXTENDED/X02_SubInvoiceLines_Buero_Material_Bsp3")
    r = g.extract(d / "X02_01_SubInvoiceLines_Buero_Material_Bsp3__.xml")
    assert r["line_count"] == "8"               # LineIDs 0101-0103,01,0201-0203,02 (sub-lines flat)
    assert r["first_line_id"] == "0101"         # first in document order is a sub-line


def test_doctype_refused(g, tmp_path):
    p = tmp_path / "evil.xml"
    p.write_text('<?xml version="1.0"?><!DOCTYPE x [<!ENTITY e "boom">]><x>&e;</x>')
    with pytest.raises(g.ParseRefused):
        g.extract(p)


def test_pdf_without_attachment_gives_empty_row(g, tmp_path):
    from pypdf import PdfWriter
    w = PdfWriter()
    w.add_blank_page(100, 100)
    p = tmp_path / "plain.pdf"
    with open(p, "wb") as f:
        w.write(f)
    r = g.extract(p)
    assert r["syntax"] == ""
    assert all(r[c] == "" for c in g.COLUMNS if c not in ("path", "syntax"))


def test_cli_writes_header_and_relative_paths(tmp_path):
    out = tmp_path / "o.csv"
    rel = "test/data/committed/akretion/xml/factur-x-minimum.xml"
    subprocess.run([sys.executable, str(SCRIPT), "--out", str(out), str(ROOT / rel)],
                   check=True, cwd=ROOT)
    rows = list(csv.reader(out.open(newline="", encoding="utf-8")))
    assert rows[0][:5] == ["path", "syntax", "type_code", "number", "issue_date"]
    assert len(rows[0]) == 25
    assert rows[1][0] == rel
    assert len(rows) == 2
