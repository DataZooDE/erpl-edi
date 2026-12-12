# /// script
# requires-python = ">=3.10"
# dependencies = ["lxml", "pypdf"]
# ///
"""Independent oracle for erpl_edi: extract core EN 16931 fields with lxml XPath.

Deliberately shares nothing with the C++ implementation. Writes one CSV row per
input file (CII XML, UBL XML, or PDF with embedded CII XML).

    uv run --script codegen/golden_xpath.py --out OUT.csv [--list FILE] FILE_OR_GLOB...
"""
import argparse
import csv
import glob
import io
import os
import sys
from pathlib import Path

from lxml import etree

REPO = Path(os.path.abspath(__file__)).parent.parent

COLUMNS = [
    "path", "syntax", "type_code", "number", "issue_date", "due_date", "currency",
    "buyer_reference", "seller_name", "seller_vat_id", "seller_country",
    "buyer_name", "buyer_country", "line_count", "line_net_total", "tax_exclusive",
    "tax_total", "tax_inclusive", "prepaid", "payable", "vat_rows", "first_line_id",
    "first_line_quantity", "first_line_unit", "first_line_net",
]

NS = {
    "rsm": "urn:un:unece:uncefact:data:standard:CrossIndustryInvoice:100",
    "ram": "urn:un:unece:uncefact:data:standard:ReusableAggregateBusinessInformationEntity:100",
    "udt": "urn:un:unece:uncefact:data:standard:UnqualifiedDataType:100",
    "inv": "urn:oasis:names:specification:ubl:schema:xsd:Invoice-2",
    "cn": "urn:oasis:names:specification:ubl:schema:xsd:CreditNote-2",
    "cac": "urn:oasis:names:specification:ubl:schema:xsd:CommonAggregateComponents-2",
    "cbc": "urn:oasis:names:specification:ubl:schema:xsd:CommonBasicComponents-2",
}

ATTACHMENT_NAMES = {"factur-x.xml", "zugferd-invoice.xml", "xrechnung.xml"}


class ParseRefused(Exception):
    """Input refused (DOCTYPE present, or not a recognised e-invoice root)."""


def parse_xml(data: bytes):
    parser = etree.XMLParser(resolve_entities=False, no_network=True, load_dtd=False,
                             dtd_validation=False, huge_tree=False)
    tree = etree.parse(io.BytesIO(data), parser)
    if tree.docinfo.doctype or tree.docinfo.internalDTD is not None:
        raise ParseRefused("DOCTYPE is not allowed")
    return tree.getroot()


def X(node, path):
    return node.xpath(path, namespaces=NS)


def txt(node, path):
    """Stripped text of the first match, else ''."""
    if node is None:
        return ""
    r = X(node, path)
    if not r:
        return ""
    v = r[0]
    return (v if isinstance(v, str) else (v.text or "")).strip()


def first(node, path):
    r = X(node, path) if node is not None else []
    return r[0] if r else None


def cii_date(el):
    """udt:DateTimeString with format 102 (YYYYMMDD) -> YYYY-MM-DD."""
    if el is None:
        return ""
    s = (el.text or "").strip()
    fmt = el.get("format", "")
    if fmt == "102" and len(s) == 8 and s.isdigit():
        return f"{s[0:4]}-{s[4:6]}-{s[6:8]}"
    return s


def empty_row(path=""):
    r = {c: "" for c in COLUMNS}
    r["path"] = path
    return r


def extract_cii(root):
    r = empty_row()
    r["syntax"] = "cii"
    doc = "/rsm:CrossIndustryInvoice/rsm:ExchangedDocument"
    r["number"] = txt(root, doc + "/ram:ID")
    r["type_code"] = txt(root, doc + "/ram:TypeCode")
    r["issue_date"] = cii_date(first(root, doc + "/ram:IssueDateTime/udt:DateTimeString"))
    tx = "/rsm:CrossIndustryInvoice/rsm:SupplyChainTradeTransaction"
    agr = tx + "/ram:ApplicableHeaderTradeAgreement"
    stl = tx + "/ram:ApplicableHeaderTradeSettlement"
    # BT-9 is the net due date. EXTENDED may carry a Skonto term first (it has
    # ApplicableTradePaymentDiscountTerms; its date is the discount deadline), so prefer the
    # first term without discount terms and fall back to the first term (Mustang X02).
    terms = stl + "/ram:SpecifiedTradePaymentTerms"
    # (lxml elements without children are falsy: compare with None, never use `or`)
    net = first(root, terms + "[not(ram:ApplicableTradePaymentDiscountTerms)]/ram:DueDateDateTime/udt:DateTimeString")
    r["due_date"] = cii_date(net if net is not None else first(root, terms + "/ram:DueDateDateTime/udt:DateTimeString"))
    cur = txt(root, stl + "/ram:InvoiceCurrencyCode")
    r["currency"] = cur
    r["buyer_reference"] = txt(root, agr + "/ram:BuyerReference")
    s = agr + "/ram:SellerTradeParty"
    r["seller_name"] = txt(root, s + "/ram:Name")
    r["seller_vat_id"] = txt(root, s + "/ram:SpecifiedTaxRegistration/ram:ID[@schemeID='VA']")
    r["seller_country"] = txt(root, s + "/ram:PostalTradeAddress/ram:CountryID")
    b = agr + "/ram:BuyerTradeParty"
    r["buyer_name"] = txt(root, b + "/ram:Name")
    r["buyer_country"] = txt(root, b + "/ram:PostalTradeAddress/ram:CountryID")
    m = stl + "/ram:SpecifiedTradeSettlementHeaderMonetarySummation"
    r["line_net_total"] = txt(root, m + "/ram:LineTotalAmount")
    r["tax_exclusive"] = txt(root, m + "/ram:TaxBasisTotalAmount")
    if cur:
        r["tax_total"] = txt(root, m + "/ram:TaxTotalAmount[@currencyID=$c]".replace("$c", f"'{cur}'"))
    r["tax_inclusive"] = txt(root, m + "/ram:GrandTotalAmount")
    r["prepaid"] = txt(root, m + "/ram:TotalPrepaidAmount")
    r["payable"] = txt(root, m + "/ram:DuePayableAmount")
    r["vat_rows"] = str(len(X(root, stl + "/ram:ApplicableTradeTax")))
    lines = X(root, tx + "/ram:IncludedSupplyChainTradeLineItem")
    r["line_count"] = str(len(lines))
    if lines:
        ln = lines[0]
        r["first_line_id"] = txt(ln, "ram:AssociatedDocumentLineDocument/ram:LineID")
        q = first(ln, "ram:SpecifiedLineTradeDelivery/ram:BilledQuantity")
        if q is not None:
            r["first_line_quantity"] = (q.text or "").strip()
            r["first_line_unit"] = q.get("unitCode", "").strip()
        r["first_line_net"] = txt(
            ln, "ram:SpecifiedLineTradeSettlement/"
                "ram:SpecifiedTradeSettlementLineMonetarySummation/ram:LineTotalAmount")
    return r


def ubl_party(root, role):
    return first(root, f"/*/cac:{role}/cac:Party")


def extract_ubl(root, is_cn):
    r = empty_row()
    r["syntax"] = "ubl"
    p = "/cn:CreditNote" if is_cn else "/inv:Invoice"
    r["type_code"] = txt(root, p + ("/cbc:CreditNoteTypeCode" if is_cn else "/cbc:InvoiceTypeCode"))
    r["number"] = txt(root, p + "/cbc:ID")
    r["issue_date"] = txt(root, p + "/cbc:IssueDate")
    # BT-9: Invoice has cbc:DueDate; CreditNote only has PaymentMeans/PaymentDueDate.
    r["due_date"] = txt(root, p + ("/cac:PaymentMeans/cbc:PaymentDueDate" if is_cn else "/cbc:DueDate"))
    cur = txt(root, p + "/cbc:DocumentCurrencyCode")
    r["currency"] = cur
    r["buyer_reference"] = txt(root, p + "/cbc:BuyerReference")
    sp = ubl_party(root, "AccountingSupplierParty")
    r["seller_name"] = (txt(sp, "cac:PartyLegalEntity/cbc:RegistrationName")
                        or txt(sp, "cac:PartyName/cbc:Name"))
    r["seller_vat_id"] = txt(sp, "cac:PartyTaxScheme[cac:TaxScheme/cbc:ID='VAT']/cbc:CompanyID")
    r["seller_country"] = txt(sp, "cac:PostalAddress/cac:Country/cbc:IdentificationCode")
    bp = ubl_party(root, "AccountingCustomerParty")
    r["buyer_name"] = (txt(bp, "cac:PartyLegalEntity/cbc:RegistrationName")
                       or txt(bp, "cac:PartyName/cbc:Name"))
    r["buyer_country"] = txt(bp, "cac:PostalAddress/cac:Country/cbc:IdentificationCode")
    m = p + "/cac:LegalMonetaryTotal"
    r["line_net_total"] = txt(root, m + "/cbc:LineExtensionAmount")
    r["tax_exclusive"] = txt(root, m + "/cbc:TaxExclusiveAmount")
    r["tax_inclusive"] = txt(root, m + "/cbc:TaxInclusiveAmount")
    r["prepaid"] = txt(root, m + "/cbc:PrepaidAmount")
    r["payable"] = txt(root, m + "/cbc:PayableAmount")
    if cur:
        tt = first(root, p + f"/cac:TaxTotal[cbc:TaxAmount/@currencyID='{cur}']")
        if tt is not None:
            r["tax_total"] = txt(tt, "cbc:TaxAmount")
            r["vat_rows"] = str(len(X(tt, "cac:TaxSubtotal")))
        else:
            r["vat_rows"] = "0"
    else:
        r["vat_rows"] = "0"
    top = X(root, p + "/cac:CreditNoteLine | " + p + "/cac:InvoiceLine")
    subs = 0
    for ln in top:
        subs += len(X(ln, ".//cac:SubInvoiceLine | .//cac:SubCreditNoteLine | "
                          ".//cac:InvoiceLine | .//cac:CreditNoteLine"))
    r["line_count"] = str(len(top) + subs)
    if top:
        ln = top[0]
        r["first_line_id"] = txt(ln, "cbc:ID")
        q = first(ln, "cbc:InvoicedQuantity | cbc:CreditedQuantity")
        if q is not None:
            r["first_line_quantity"] = (q.text or "").strip()
            r["first_line_unit"] = q.get("unitCode", "").strip()
        r["first_line_net"] = txt(ln, "cbc:LineExtensionAmount")
    return r


def extract_xml_bytes(data: bytes):
    root = parse_xml(data)
    q = etree.QName(root)
    if q.namespace == NS["rsm"] and q.localname == "CrossIndustryInvoice":
        return extract_cii(root)
    if q.namespace == NS["inv"] and q.localname == "Invoice":
        return extract_ubl(root, False)
    if q.namespace == NS["cn"] and q.localname == "CreditNote":
        return extract_ubl(root, True)
    raise ParseRefused(f"unsupported root element {root.tag}")


def _filespec_items(spec, out):
    try:
        spec = spec.get_object()
        name = spec.get("/UF") or spec.get("/F")
        ef = spec.get("/EF")
        if name is None or ef is None:
            return
        stream = ef.get_object().get("/F")
        if stream is None:
            return
        out.append((str(name), stream.get_object().get_data()))
    except Exception:
        return


def _walk_name_tree(node, out, seen):
    node = node.get_object()
    if id(node) in seen:
        return
    seen.add(id(node))
    names = node.get("/Names")
    if names:
        names = names.get_object()
        for i in range(1, len(names), 2):
            _filespec_items(names[i], out)
    for kid in (node.get("/Kids") or []):
        _walk_name_tree(kid, out, seen)


def pdf_attachments(data: bytes):
    from pypdf import PdfReader
    reader = PdfReader(io.BytesIO(data))
    root = reader.trailer["/Root"]
    out = []
    names = root.get("/Names")
    if names is not None:
        ef = names.get_object().get("/EmbeddedFiles")
        if ef is not None:
            _walk_name_tree(ef, out, set())
    for spec in (root.get("/AF") or []):
        _filespec_items(spec, out)
    return out


def extract_pdf(data: bytes):
    for name, blob in pdf_attachments(data):
        base = name.replace("\\", "/").rsplit("/", 1)[-1].lower()
        if base in ATTACHMENT_NAMES:
            return extract_xml_bytes(blob)
    return empty_row()


def extract(path):
    path = Path(path)
    data = path.read_bytes()
    if data[:5] == b"%PDF-":
        row = extract_pdf(data)
    else:
        row = extract_xml_bytes(data)
    row["path"] = rel(path)
    return row



# --- detail mode (--detail): long rows for the INVOIC02 mapping tests --------------------------------
# One row per (path, grp, idx, field, value). grp is header | seller | buyer | vat | line | totals; idx is
# the 1-based position of a vat row or line in document order (0 for the others). Values are the XML text
# as written (stripped); dates are YYYY-MM-DD. Only the fields the INVOIC02 slice maps are extracted.
DETAIL_COLUMNS = ["path", "grp", "idx", "field", "value"]


def _put(rows, grp, idx, field, value):
    if value is not None and value != "":
        rows.append({"grp": grp, "idx": str(idx), "field": field, "value": value})


def detail_cii(root):
    rows = []
    doc = "/rsm:CrossIndustryInvoice/rsm:ExchangedDocument"
    tx = "/rsm:CrossIndustryInvoice/rsm:SupplyChainTradeTransaction"
    agr = tx + "/ram:ApplicableHeaderTradeAgreement"
    stl = tx + "/ram:ApplicableHeaderTradeSettlement"
    _put(rows, "header", 0, "number", txt(root, doc + "/ram:ID"))
    _put(rows, "header", 0, "type_code", txt(root, doc + "/ram:TypeCode"))
    _put(rows, "header", 0, "issue_date", cii_date(first(root, doc + "/ram:IssueDateTime/udt:DateTimeString")))
    cur = txt(root, stl + "/ram:InvoiceCurrencyCode")
    _put(rows, "header", 0, "currency", cur)
    _put(rows, "header", 0, "purchase_order_reference", txt(root, agr + "/ram:BuyerOrderReferencedDocument/ram:IssuerAssignedID"))
    for grp, role in (("seller", "SellerTradeParty"), ("buyer", "BuyerTradeParty")):
        p = first(root, agr + "/ram:" + role)
        _put(rows, grp, 0, "name", txt(p, "ram:Name"))
        _put(rows, grp, 0, "street", txt(p, "ram:PostalTradeAddress/ram:LineOne"))
        _put(rows, grp, 0, "city", txt(p, "ram:PostalTradeAddress/ram:CityName"))
        _put(rows, grp, 0, "postcode", txt(p, "ram:PostalTradeAddress/ram:PostcodeCode"))
        _put(rows, grp, 0, "country", txt(p, "ram:PostalTradeAddress/ram:CountryID"))
        _put(rows, grp, 0, "vat_id", txt(p, "ram:SpecifiedTaxRegistration/ram:ID[@schemeID='VA']"))
    for i, t in enumerate(X(root, stl + "/ram:ApplicableTradeTax"), 1):
        _put(rows, "vat", i, "category", txt(t, "ram:CategoryCode"))
        _put(rows, "vat", i, "rate", txt(t, "ram:RateApplicablePercent"))
        _put(rows, "vat", i, "tax", txt(t, "ram:CalculatedAmount"))
    m = stl + "/ram:SpecifiedTradeSettlementHeaderMonetarySummation"
    _put(rows, "totals", 0, "tax_exclusive", txt(root, m + "/ram:TaxBasisTotalAmount"))
    if cur:
        _put(rows, "totals", 0, "tax", txt(root, m + f"/ram:TaxTotalAmount[@currencyID='{cur}']"))
    _put(rows, "totals", 0, "tax_inclusive", txt(root, m + "/ram:GrandTotalAmount"))
    _put(rows, "totals", 0, "payable", txt(root, m + "/ram:DuePayableAmount"))
    _put(rows, "totals", 0, "line_net", txt(root, m + "/ram:LineTotalAmount"))
    _put(rows, "totals", 0, "prepaid", txt(root, m + "/ram:TotalPrepaidAmount"))
    _put(rows, "totals", 0, "rounding", txt(root, m + "/ram:RoundingAmount"))
    _put(rows, "payee", 0, "name", txt(root, stl + "/ram:PayeeTradeParty/ram:Name"))
    for i, a in enumerate(X(root, stl + "/ram:SpecifiedTradeAllowanceCharge"), 1):
        _put(rows, "allowance_charge", i, "is_charge", txt(a, "ram:ChargeIndicator/udt:Indicator"))
        _put(rows, "allowance_charge", i, "amount", txt(a, "ram:ActualAmount"))
    for i, ln in enumerate(X(root, tx + "/ram:IncludedSupplyChainTradeLineItem"), 1):
        _put(rows, "line", i, "id", txt(ln, "ram:AssociatedDocumentLineDocument/ram:LineID"))
        q = first(ln, "ram:SpecifiedLineTradeDelivery/ram:BilledQuantity")
        if q is not None:
            _put(rows, "line", i, "quantity", (q.text or "").strip())
            _put(rows, "line", i, "unit", q.get("unitCode", "").strip())
        _put(rows, "line", i, "net", txt(ln, "ram:SpecifiedLineTradeSettlement/"
                                            "ram:SpecifiedTradeSettlementLineMonetarySummation/ram:LineTotalAmount"))
        _put(rows, "line", i, "price", txt(ln, "ram:SpecifiedLineTradeAgreement/ram:NetPriceProductTradePrice/ram:ChargeAmount"))
        b = first(ln, "ram:SpecifiedLineTradeAgreement/ram:NetPriceProductTradePrice/ram:BasisQuantity")
        if b is not None:
            _put(rows, "line", i, "price_base", (b.text or "").strip())
            _put(rows, "line", i, "price_base_unit", b.get("unitCode", "").strip())
        _put(rows, "line", i, "name", txt(ln, "ram:SpecifiedTradeProduct/ram:Name"))
        _put(rows, "line", i, "seller_item_id", txt(ln, "ram:SpecifiedTradeProduct/ram:SellerAssignedID"))
        _put(rows, "line", i, "buyer_item_id", txt(ln, "ram:SpecifiedTradeProduct/ram:BuyerAssignedID"))
        _put(rows, "line", i, "purchase_order_line_reference",
             txt(ln, "ram:SpecifiedLineTradeAgreement/ram:BuyerOrderReferencedDocument/ram:LineID"))
        _put(rows, "line", i, "vat_rate",
             txt(ln, "ram:SpecifiedLineTradeSettlement/ram:ApplicableTradeTax/ram:RateApplicablePercent"))
    return rows


def detail_ubl(root, is_cn):
    rows = []
    p = "/cn:CreditNote" if is_cn else "/inv:Invoice"
    _put(rows, "header", 0, "number", txt(root, p + "/cbc:ID"))
    _put(rows, "header", 0, "type_code", txt(root, p + ("/cbc:CreditNoteTypeCode" if is_cn else "/cbc:InvoiceTypeCode")))
    _put(rows, "header", 0, "issue_date", txt(root, p + "/cbc:IssueDate"))
    cur = txt(root, p + "/cbc:DocumentCurrencyCode")
    _put(rows, "header", 0, "currency", cur)
    _put(rows, "header", 0, "purchase_order_reference", txt(root, p + "/cac:OrderReference/cbc:ID"))
    for grp, role in (("seller", "AccountingSupplierParty"), ("buyer", "AccountingCustomerParty")):
        pt = ubl_party(root, role)
        _put(rows, grp, 0, "name", txt(pt, "cac:PartyLegalEntity/cbc:RegistrationName") or txt(pt, "cac:PartyName/cbc:Name"))
        _put(rows, grp, 0, "street", txt(pt, "cac:PostalAddress/cbc:StreetName"))
        _put(rows, grp, 0, "city", txt(pt, "cac:PostalAddress/cbc:CityName"))
        _put(rows, grp, 0, "postcode", txt(pt, "cac:PostalAddress/cbc:PostalZone"))
        _put(rows, grp, 0, "country", txt(pt, "cac:PostalAddress/cac:Country/cbc:IdentificationCode"))
        _put(rows, grp, 0, "vat_id", txt(pt, "cac:PartyTaxScheme[cac:TaxScheme/cbc:ID='VAT']/cbc:CompanyID"))
    tt = first(root, p + f"/cac:TaxTotal[cbc:TaxAmount/@currencyID='{cur}']") if cur else None
    if tt is not None:
        for i, st in enumerate(X(tt, "cac:TaxSubtotal"), 1):
            _put(rows, "vat", i, "category", txt(st, "cac:TaxCategory/cbc:ID"))
            _put(rows, "vat", i, "rate", txt(st, "cac:TaxCategory/cbc:Percent"))
            _put(rows, "vat", i, "tax", txt(st, "cbc:TaxAmount"))
        _put(rows, "totals", 0, "tax", txt(tt, "cbc:TaxAmount"))
    m = p + "/cac:LegalMonetaryTotal"
    _put(rows, "totals", 0, "tax_exclusive", txt(root, m + "/cbc:TaxExclusiveAmount"))
    _put(rows, "totals", 0, "tax_inclusive", txt(root, m + "/cbc:TaxInclusiveAmount"))
    _put(rows, "totals", 0, "payable", txt(root, m + "/cbc:PayableAmount"))
    _put(rows, "totals", 0, "line_net", txt(root, m + "/cbc:LineExtensionAmount"))
    _put(rows, "totals", 0, "prepaid", txt(root, m + "/cbc:PrepaidAmount"))
    _put(rows, "totals", 0, "rounding", txt(root, m + "/cbc:PayableRoundingAmount"))
    _put(rows, "payee", 0, "name", txt(root, p + "/cac:PayeeParty/cac:PartyName/cbc:Name"))
    for i, a in enumerate(X(root, p + "/cac:AllowanceCharge"), 1):
        _put(rows, "allowance_charge", i, "is_charge", txt(a, "cbc:ChargeIndicator"))
        _put(rows, "allowance_charge", i, "amount", txt(a, "cbc:Amount"))
    # top-level lines only: the slice maps no sub-lines
    for i, ln in enumerate(X(root, p + "/cac:CreditNoteLine | " + p + "/cac:InvoiceLine"), 1):
        _put(rows, "line", i, "id", txt(ln, "cbc:ID"))
        q = first(ln, "cbc:InvoicedQuantity | cbc:CreditedQuantity")
        if q is not None:
            _put(rows, "line", i, "quantity", (q.text or "").strip())
            _put(rows, "line", i, "unit", q.get("unitCode", "").strip())
        _put(rows, "line", i, "net", txt(ln, "cbc:LineExtensionAmount"))
        _put(rows, "line", i, "price", txt(ln, "cac:Price/cbc:PriceAmount"))
        b = first(ln, "cac:Price/cbc:BaseQuantity")
        if b is not None:
            _put(rows, "line", i, "price_base", (b.text or "").strip())
            _put(rows, "line", i, "price_base_unit", b.get("unitCode", "").strip())
        _put(rows, "line", i, "name", txt(ln, "cac:Item/cbc:Name"))
        _put(rows, "line", i, "seller_item_id", txt(ln, "cac:Item/cac:SellersItemIdentification/cbc:ID"))
        _put(rows, "line", i, "buyer_item_id", txt(ln, "cac:Item/cac:BuyersItemIdentification/cbc:ID"))
        _put(rows, "line", i, "purchase_order_line_reference", txt(ln, "cac:OrderLineReference/cbc:LineID"))
        _put(rows, "line", i, "vat_rate", txt(ln, "cac:Item/cac:ClassifiedTaxCategory/cbc:Percent"))
    return rows


def detail_xml_bytes(data: bytes):
    root = parse_xml(data)
    q = etree.QName(root)
    if q.namespace == NS["rsm"] and q.localname == "CrossIndustryInvoice":
        return detail_cii(root)
    if q.namespace == NS["inv"] and q.localname == "Invoice":
        return detail_ubl(root, False)
    if q.namespace == NS["cn"] and q.localname == "CreditNote":
        return detail_ubl(root, True)
    raise ParseRefused(f"unsupported root element {root.tag}")


def detail(path):
    path = Path(path)
    data = path.read_bytes()
    rows = []
    if data[:5] == b"%PDF-":
        for name, blob in pdf_attachments(data):
            if name.replace("\\", "/").rsplit("/", 1)[-1].lower() in ATTACHMENT_NAMES:
                rows = detail_xml_bytes(blob)
                break
    else:
        rows = detail_xml_bytes(data)
    for r in rows:
        r["path"] = rel(path)
    return rows


def rel(path: Path) -> str:
    # abspath, not resolve(): test/data/external is a symlink, keep the logical path
    p = Path(os.path.abspath(path))
    try:
        return p.relative_to(REPO).as_posix()
    except ValueError:
        return Path(path).as_posix()


def expand(args, list_file):
    items = []
    if list_file:
        for line in Path(list_file).read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if line and not line.startswith("#"):
                items.append(str(REPO / line))
    for a in args:
        if Path(a).exists():
            items.append(a)
        else:
            hits = sorted(glob.glob(a))
            if not hits:
                raise SystemExit(f"no such file or glob match: {a}")
            items.extend(hits)
    return items


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--out", required=True)
    ap.add_argument("--list", help="file with one repo-relative path per line")
    ap.add_argument("--detail", action="store_true",
                    help="long rows (path, grp, idx, field, value) for the INVOIC02 mapping tests")
    ap.add_argument("files", nargs="*")
    a = ap.parse_args(argv)
    paths = expand(a.files, a.list)
    if not paths:
        raise SystemExit("no input files")
    rows = []
    for p in paths:
        try:
            if a.detail:
                rows.extend(detail(p))
                continue
            rows.append(extract(p))
        except ParseRefused as e:
            raise SystemExit(f"{p}: refused: {e}")
    Path(a.out).parent.mkdir(parents=True, exist_ok=True)
    with open(a.out, "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=DETAIL_COLUMNS if a.detail else COLUMNS, lineterminator="\n")
        w.writeheader()
        w.writerows(rows)
    print(f"wrote {len(rows)} rows to {a.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
