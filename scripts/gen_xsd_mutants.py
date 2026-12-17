#!/usr/bin/env python3
"""Generate the XSD negative fixtures under test/data/xsd_mutants/ (deterministic, stdlib only).

KoSIT's negative cases are Schematron failures; for structural validation we derive our own:
scripted mutants of two KoSIT XRechnung invoices (Apache-2.0, committed under
test/data/committed/kosit/standard/), each breaking exactly one XSD rule. expected.csv lists, per
mutant, the schema, the rule validate_document must report first and its XPath location (our
convention: conventional prefixes, 1-based [k] on every step).

Every mutant must be rejected by libxml2 (xmllint) and both bases accepted: the generator checks
that and fails otherwise, so the fixtures cannot drift from the real schemas. The variants under
valid/ are edge cases libxml2 accepts (validate_document must report nothing for them).

KSeF FA(3) (ADR 0009 decision 10): the same under ksef/, from one committed FA(3) sample (MIT,
test/data/committed/ksef), at least one mutant per facet kind and per pattern the sample reaches, and
the value-space edge cases libxml2 accepts under ksef/valid/. Their verdicts come from xmllint only;
test/cpp/test_xsd_ksef.cpp and `make xsd_diff` compare ours with them.

    python3 scripts/gen_xsd_mutants.py
"""
import csv
import os
import subprocess
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "codegen"))
from xsd_codegen import SCHEMA_SETS  # noqa: E402  (one list of schema sets for codegen, oracle, mutants)

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
BASE = os.path.join(ROOT, "test/data/committed/kosit/standard")
OUT = os.path.join(ROOT, "test/data/xsd_mutants")
XSD = os.path.join(ROOT, "test/data/external/mustang-xsd")
SCHEMA_FILES = dict(SCHEMA_SETS)
CII = ("01.01a-INVOICE_uncefact.xml", "cii-en16931")
UBL = ("01.01a-INVOICE_ubl.xml", "ubl-invoice")

CII_DOC = "/rsm:CrossIndustryInvoice[1]/rsm:ExchangedDocument[1]"
CII_TX = "/rsm:CrossIndustryInvoice[1]/rsm:SupplyChainTradeTransaction[1]"
CII_LINE2_QTY = CII_TX + "/ram:IncludedSupplyChainTradeLineItem[2]/ram:SpecifiedLineTradeDelivery[1]/ram:BilledQuantity[1]"
UBL_ROOT = "/ubl:Invoice[1]"
XSI = 'xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance"'
EXT_NS = 'xmlns:ext="urn:oasis:names:specification:ubl:schema:xsd:CommonExtensionComponents-2"'
UBL_EXT = UBL_ROOT + "/ext:UBLExtensions[1]/ext:UBLExtension[1]/ext:ExtensionContent[1]"
ISSUE = "<cbc:IssueDate>2016-04-04</cbc:IssueDate>"


def extension(t, content):
    """UBL extension content as the first child of the Invoice (where UBLExtensions belongs)."""
    i = t.index(">", t.index("<ubl:Invoice")) + 1
    return (t[:i] + "<ext:UBLExtensions %s><ext:UBLExtension><ext:ExtensionContent>%s"
            "</ext:ExtensionContent></ext:UBLExtension></ext:UBLExtensions>" % (EXT_NS, content) + t[i:])


def attachment(t, b64):
    """An embedded attachment (BG-24) just before the seller (the base has no other document references)."""
    return once(t, "<cac:AccountingSupplierParty>",
                '<cac:AdditionalDocumentReference><cbc:ID>att-1</cbc:ID><cac:Attachment>'
                '<cbc:EmbeddedDocumentBinaryObject mimeCode="text/plain" filename="a.txt">%s'
                '</cbc:EmbeddedDocumentBinaryObject></cac:Attachment></cac:AdditionalDocumentReference>'
                "<cac:AccountingSupplierParty>" % b64)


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
    # --- libxml2 parity (P1b crew): xsi attributes, value space edges, lax wildcards ---
    ("ubl_xsi_nil.xml", UBL,
     lambda t: once(t, ISSUE, '<cbc:IssueDate %s xsi:nil="true">2016-04-04</cbc:IssueDate>' % XSI),
     "xsd.attribute_unexpected", UBL_ROOT + "/cbc:IssueDate[1]/@xsi:nil"),
    ("ubl_xsi_type.xml", UBL,
     lambda t: once(t, ISSUE, '<cbc:IssueDate %s xsi:type="cbc:DoesNotExist">2016-04-04</cbc:IssueDate>' % XSI),
     "xsd.attribute_unexpected", UBL_ROOT + "/cbc:IssueDate[1]/@xsi:type"),
    ("ubl_year_zero.xml", UBL,
     lambda t: once(t, ISSUE, "<cbc:IssueDate>0000-04-04</cbc:IssueDate>"),
     "xsd.datatype", UBL_ROOT + "/cbc:IssueDate[1]"),
    ("ubl_base64_padding.xml", UBL,
     lambda t: attachment(t, "AB=="),
     "xsd.datatype", UBL_ROOT + "/cac:AdditionalDocumentReference[1]/cac:Attachment[1]/cbc:EmbeddedDocumentBinaryObject[1]"),
    ("ubl_lax_known_bad.xml", UBL,
     lambda t: extension(t, "<cbc:IssueDate>not-a-date</cbc:IssueDate>"),
     "xsd.datatype", UBL_EXT + "/cbc:IssueDate[1]"),
    ("ubl_lax_inside_unknown.xml", UBL,
     lambda t: extension(t, '<x:Foo xmlns:x="urn:example:x"><cbc:IssueDate>bad</cbc:IssueDate></x:Foo>'),
     "xsd.datatype", UBL_EXT + "/ns1:Foo[1]/cbc:IssueDate[1]"),
]

# (file name, base, change): edge cases libxml2 accepts; written to valid/
VALID = [
    ("ubl_normalized_tab.xml", UBL,
     lambda t: once(t, '<cbc:PayableAmount currencyID="EUR">', '<cbc:PayableAmount currencyID="E&#9;UR">')),
    ("ubl_lax_known_good.xml", UBL,
     lambda t: extension(t, ISSUE)),
    ("ubl_lax_unknown.xml", UBL,
     lambda t: extension(t, '<x:Foo xmlns:x="urn:example:x" a="1"><x:Bar>anything</x:Bar></x:Foo>')),
    ("ubl_base64_ok.xml", UBL,
     lambda t: attachment(t, "AA==")),
    ("cii_date_text.xml", CII,  # CII dates are xs:string in the XSD: structurally valid, caught by read_invoice
     lambda t: once(t, '<udt:DateTimeString format="102">20160404</udt:DateTimeString>',
                    '<udt:DateTimeString format="102">20161304</udt:DateTimeString>')),
    ("ubl_xsi_schemalocation.xml", UBL,
     lambda t: once(t, "<ubl:Invoice ", '<ubl:Invoice %s xsi:schemaLocation="urn:oasis:names:specification:ubl:schema:xsd:Invoice-2 x.xsd" ' % XSI)),
]


# --- KSeF FA(3) ---
KSEF = os.path.join(ROOT, "test/data/committed/ksef")  # as KSEF_ROOT / KSEF_FA3_XSD in codegen/xsd_codegen.py
KSEF_XSD = os.path.join(KSEF, "schemy/FA/schemat_FA(3)_v1-0E.xsd")
KSEF_CATALOG = os.path.join(KSEF, "schemy/FA/catalog.xmlcat")  # the absolute import -> bazowe/
KSEF_BASE = os.path.join(KSEF, "fa3/cs-KSeF.Client.Tests-invoice-template-fa-3.xml")
KSEF_OUT = os.path.join(OUT, "ksef")
F = "/ns1:Faktura[1]"
NAG = F + "/ns1:Naglowek[1]"
P1 = F + "/ns1:Podmiot1[1]"
FA = F + "/ns1:Fa[1]"
LINE1 = FA + "/ns1:FaWiersz[1]"
P12 = "<P_12>23</P_12>"


def tag(name, old, new, n=1):
    """<name>old< -> <name>new< (the n-th occurrence)."""
    return lambda t: nth(t, "<%s>%s<" % (name, old), "<%s>%s<" % (name, new), n)


def percent(v):
    """A P_12_XII (tns:TProcentowy: decimal, totalDigits 9, fractionDigits 6, 0..100) on the first line."""
    return lambda t: once(t, P12, P12 + "<P_12_XII>%s</P_12_XII>" % v)


def prefix(v):
    """Podmiot1/PrefiksPodatnika (tns:TKodyKrajowUE, fixed="PL")."""
    return lambda t: once(t, "<Podmiot1>", "<Podmiot1><PrefiksPodatnika>%s</PrefiksPodatnika>" % v)


DWF = "DataWytworzeniaFa"  # TDataCzas restricted to 2025-09-01T00:00:00Z .. 2050-01-01T23:59:59Z
# (file name, mutation, rule, location): rejected by libxml2; rule and location are ours (first finding)
KSEF_MUTANTS = [
    # pattern (etd:TNrNIP, tns:TKwotowy, etd:TNrKRS, etd:TAdresEmail, etd:TData), \d is ASCII in both
    ("ksef_nip_pattern.xml", tag("NIP", "1111111111", "0111111111"), "xsd.pattern",
     P1 + "/ns1:DaneIdentyfikacyjne[1]/ns1:NIP[1]"),
    ("ksef_nip_arabic_digits.xml", tag("NIP", "1111111111", "\u0661" * 10), "xsd.pattern",
     P1 + "/ns1:DaneIdentyfikacyjne[1]/ns1:NIP[1]"),
    ("ksef_nip_leading_space.xml", tag("NIP", "1111111111", " 1111111111"), "xsd.pattern",
     P1 + "/ns1:DaneIdentyfikacyjne[1]/ns1:NIP[1]"),
    ("ksef_amount_leading_zero.xml", tag("P_13_1", "43.60", "043.60"), "xsd.pattern", FA + "/ns1:P_13_1[1]"),
    ("ksef_amount_three_decimals.xml", tag("P_13_1", "43.60", "43.601"), "xsd.pattern", FA + "/ns1:P_13_1[1]"),
    ("ksef_krs_letter.xml", tag("KRS", "0000099999", "000009999X"), "xsd.pattern",
     F + "/ns1:Stopka[1]/ns1:Rejestry[1]/ns1:KRS[1]"),
    ("ksef_email_no_at.xml", tag("Email", "jan@kowalski.pl", "jan.kowalski.pl"), "xsd.pattern",
     F + "/ns1:Podmiot2[1]/ns1:DaneKontaktowe[1]/ns1:Email[1]"),
    ("ksef_date_timezone.xml", tag("P_1", "2025-12-08", "2025-12-08Z"), "xsd.pattern", FA + "/ns1:P_1[1]"),
    # union (etd:TNrREGON: 9 or 14 digits)
    ("ksef_regon_ten_digits.xml", tag("REGON", "999999999", "9999999999"), "xsd.union",
     F + "/ns1:Stopka[1]/ns1:Rejestry[1]/ns1:REGON[1]"),
    ("ksef_regon_space.xml", tag("REGON", "999999999", " 999999999"), "xsd.union",
     F + "/ns1:Stopka[1]/ns1:Rejestry[1]/ns1:REGON[1]"),
    # minInclusive / maxInclusive on dates (tns:TDataT 2006-01-01..2050-01-01 over etd:TData 1900..2050-12-31)
    ("ksef_date_before_min.xml", tag("P_1", "2025-12-08", "2005-12-31"), "xsd.range", FA + "/ns1:P_1[1]"),
    ("ksef_date_after_max.xml", tag("P_1", "2025-12-08", "2050-01-02"), "xsd.range", FA + "/ns1:P_1[1]"),
    # ... on dateTime, with and without timezone (libxml2: equal as written but one has a timezone = fails)
    ("ksef_datetime_before_min.xml", tag(DWF, "2025-09-01T00:00:00Z", "2025-08-31T23:59:59Z"), "xsd.range",
     NAG + "/ns1:DataWytworzeniaFa[1]"),
    ("ksef_datetime_offset_before_min.xml", tag(DWF, "2025-09-01T00:00:00Z", "2025-09-01T00:30:00+01:00"),
     "xsd.range", NAG + "/ns1:DataWytworzeniaFa[1]"),
    ("ksef_datetime_no_tz_at_min.xml", tag(DWF, "2025-09-01T00:00:00Z", "2025-09-01T00:00:00"), "xsd.range",
     NAG + "/ns1:DataWytworzeniaFa[1]"),
    ("ksef_datetime_fraction_after_max.xml", tag(DWF, "2025-09-01T00:00:00Z", "2050-01-01T23:59:59.5Z"),
     "xsd.range", NAG + "/ns1:DataWytworzeniaFa[1]"),
    ("ksef_datetime_no_tz_after_max.xml", tag(DWF, "2025-09-01T00:00:00Z", "2050-01-02T09:59:59"), "xsd.range",
     NAG + "/ns1:DataWytworzeniaFa[1]"),
    # minInclusive / maxInclusive / minExclusive on numbers
    ("ksef_percent_over_max.xml", percent("100.000001"), "xsd.range", LINE1 + "/ns1:P_12_XII[1]"),
    ("ksef_percent_negative.xml", percent("-1"), "xsd.range", LINE1 + "/ns1:P_12_XII[1]"),
    ("ksef_line_number_zero.xml", tag("NrWierszaFa", "1", "0"), "xsd.range", LINE1 + "/ns1:NrWierszaFa[1]"),
    ("ksef_line_number_minus_zero.xml", tag("NrWierszaFa", "1", "-0"), "xsd.range", LINE1 + "/ns1:NrWierszaFa[1]"),
    # totalDigits / fractionDigits
    ("ksef_percent_fraction_digits.xml", percent("50.1234567"), "xsd.digits", LINE1 + "/ns1:P_12_XII[1]"),
    ("ksef_line_number_total_digits.xml", tag("NrWierszaFa", "1", "100000000000000"), "xsd.digits",
     LINE1 + "/ns1:NrWierszaFa[1]"),
    # built-ins: byte range, integer, decimal
    ("ksef_byte_over_range.xml", tag("WariantFormularza", "3", "128"), "xsd.datatype",
     NAG + "/ns1:WariantFormularza[1]"),
    ("ksef_integer_with_fraction.xml", tag("NrWierszaFa", "1", "1.0"), "xsd.datatype",
     LINE1 + "/ns1:NrWierszaFa[1]"),
    ("ksef_decimal_exponent.xml", percent("1e1"), "xsd.datatype", LINE1 + "/ns1:P_12_XII[1]"),
    # enumeration (byte values, normalizedString without collapse)
    ("ksef_byte_enumeration.xml", tag("P_16", "2", "3"), "xsd.enumeration", FA + "/ns1:Adnotacje[1]/ns1:P_16[1]"),
    ("ksef_currency_spaces.xml", tag("KodWaluty", "PLN", " PLN "), "xsd.enumeration", FA + "/ns1:KodWaluty[1]"),
    ("ksef_country_unknown.xml", tag("KodKraju", "PL", "XX"), "xsd.enumeration",
     P1 + "/ns1:Adres[1]/ns1:KodKraju[1]"),
    # whiteSpace collapse before length
    ("ksef_place_only_spaces.xml", tag("P_1M", "Warszawa", "  "), "xsd.length", FA + "/ns1:P_1M[1]"),
    ("ksef_phone_too_long.xml", tag("Telefon", "667444555", "12345678901234567"), "xsd.length",
     P1 + "/ns1:DaneKontaktowe[1]/ns1:Telefon[1]"),
    # fixed values
    ("ksef_fixed_attribute.xml", lambda t: once(t, 'kodSystemowy="FA (3)"', 'kodSystemowy="FA (2)"'), "xsd.fixed",
     NAG + "/ns1:KodFormularza[1]/@kodSystemowy"),
    ("ksef_fixed_element.xml", prefix("DE"), "xsd.fixed", P1 + "/ns1:PrefiksPodatnika[1]"),
    # structure: an unknown element
    ("ksef_unknown_element.xml", lambda t: once(t, "<Naglowek>", "<Naglowek><Foo/>"), "xsd.unexpected_element",
     NAG + "/ns1:Foo[1]"),
]

# (file name, change): accepted by libxml2; written to ksef/valid/
KSEF_VALID = [
    ("ksef_regon_fourteen_digits.xml", tag("REGON", "999999999", "99999999999999")),
    ("ksef_email_collapsed.xml", tag("Email", "jan@kowalski.pl", "  jan@kowalski.pl  ")),
    ("ksef_email_non_ascii.xml", tag("Email", "jan@kowalski.pl", "\u017c@\u017a")),
    ("ksef_amount_negative.xml", tag("P_13_1", "43.60", "-43.60")),
    ("ksef_amount_spaces.xml", tag("P_13_1", "43.60", " 43.60 ")),
    ("ksef_date_at_min.xml", tag("P_1", "2025-12-08", "2006-01-01")),
    ("ksef_date_at_max.xml", tag("P_1", "2025-12-08", "2050-01-01")),
    ("ksef_datetime_offset_at_min.xml", tag(DWF, "2025-09-01T00:00:00Z", "2025-09-01T01:00:00+01:00")),
    ("ksef_datetime_no_tz_after_min.xml", tag(DWF, "2025-09-01T00:00:00Z", "2025-09-01T13:59:59")),
    ("ksef_datetime_no_tz_before_max.xml", tag(DWF, "2025-09-01T00:00:00Z", "2050-01-01T20:00:00")),
    ("ksef_datetime_offset_at_max.xml", tag(DWF, "2025-09-01T00:00:00Z", "2050-01-02T00:00:00+01:00")),
    ("ksef_datetime_24h.xml", tag(DWF, "2025-09-01T00:00:00Z", "2049-12-31T24:00:00Z")),
    ("ksef_byte_leading_zero.xml", tag("WariantFormularza", "3", "03")),
    ("ksef_byte_plus_spaces.xml", tag("WariantFormularza", "3", " +3 ")),
    ("ksef_enumeration_value_space.xml", tag("P_16", "2", "02")),
    ("ksef_integer_enumeration_plus.xml", tag("FormaPlatnosci", "6", "+06")),
    ("ksef_total_digits_leading_zeros.xml", tag("NrWierszaFa", "1", "00000000000000001")),
    ("ksef_total_digits_at_max.xml", tag("NrWierszaFa", "1", "99999999999999")),
    ("ksef_percent_trailing_zero.xml", percent("50.1234560")),
    ("ksef_percent_leading_zeros.xml", percent("0100.00000")),
    ("ksef_percent_minus_zero.xml", percent("-0.0")),
    ("ksef_percent_no_integer_part.xml", percent(".5")),
    ("ksef_percent_no_fraction.xml", percent("5.")),
    ("ksef_fixed_element_empty.xml", prefix("")),
    ("ksef_fixed_element_value.xml", prefix("PL")),
    ("ksef_phone_collapsed_length.xml", tag("Telefon", "667444555", "  1234567890123456  ")),
    ("ksef_token_enumeration_spaces.xml", tag("RodzajFaktury", "VAT", " VAT ")),
]


def ksef_xmllint_ok(path):
    r = subprocess.run(["xmllint", "--noout", "--nonet", "--schema", KSEF_XSD, path], capture_output=True, text=True,
                       env=dict(os.environ, XML_CATALOG_FILES=KSEF_CATALOG))
    errs = [line for line in r.stderr.splitlines() if "error" in line] or [""]
    if "failed to compile" in r.stderr or "Failed to locate" in r.stderr:
        raise SystemExit(f"gen_xsd_mutants: the FA(3) schema does not load: {errs[0]}")
    return r.returncode == 0, errs[0]


def ksef():
    ok, err = ksef_xmllint_ok(KSEF_BASE)
    if not ok:
        raise SystemExit(f"gen_xsd_mutants: FA(3) base is not valid: {err}")
    with open(KSEF_BASE, encoding="utf-8") as f:
        text = f.read()
    os.makedirs(os.path.join(KSEF_OUT, "valid"), exist_ok=True)
    rows = []
    for name, fn, rule, location in KSEF_MUTANTS:
        path = os.path.join(KSEF_OUT, name)
        with open(path, "w", encoding="utf-8", newline="") as f:
            f.write(fn(text))
        ok, err = ksef_xmllint_ok(path)
        if ok:
            raise SystemExit(f"gen_xsd_mutants: xmllint accepts the FA(3) mutant {name}")
        rows.append((name, "ksef-fa3", rule, location, err.split(": ", 1)[-1][:160]))
    for name, fn in KSEF_VALID:
        path = os.path.join(KSEF_OUT, "valid", name)
        with open(path, "w", encoding="utf-8", newline="") as f:
            f.write(fn(text))
        ok, err = ksef_xmllint_ok(path)
        if not ok:
            raise SystemExit(f"gen_xsd_mutants: xmllint rejects the FA(3) valid variant {name}: {err}")
    with open(os.path.join(KSEF_OUT, "expected.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(["file", "schema", "rule", "location", "xmllint_first_error"])
        w.writerows(rows)
    return len(rows)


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
    os.makedirs(os.path.join(OUT, "valid"), exist_ok=True)
    for name, (base, schema), fn in VALID:
        with open(os.path.join(BASE, base), encoding="utf-8") as f:
            text = f.read()
        path = os.path.join(OUT, "valid", name)
        with open(path, "w", encoding="utf-8", newline="") as f:
            f.write(fn(text))
        ok, err = xmllint_ok(path, schema)
        if not ok:
            raise SystemExit(f"gen_xsd_mutants: xmllint rejects the valid variant {name}: {err}")
    with open(os.path.join(OUT, "expected.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(["file", "schema", "rule", "location", "xmllint_first_error"])
        w.writerows(rows)
    print(f"gen_xsd_mutants: {len(rows)} mutants rejected and {len(VALID)} valid variants accepted by xmllint")
    n = ksef()
    print(f"gen_xsd_mutants: FA(3): {n} mutants rejected and {len(KSEF_VALID)} valid variants accepted by xmllint")


if __name__ == "__main__":
    sys.exit(main())
