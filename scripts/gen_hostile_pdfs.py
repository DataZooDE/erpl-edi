#!/usr/bin/env python3
"""Generate the small hand-made PDFs under test/data/hostile/pdf/ (stdlib only, deterministic).

Run from anywhere:  python3 scripts/gen_hostile_pdfs.py

The expected values the tests assert for the "good" files (strings.pdf, af_only.pdf, incremental.pdf,
xrefstream.pdf, bad_xref.pdf, no_xref.pdf) are the values written here, cross-checked with
`qpdf --check` / `qpdf --list-attachments` / `pdfdetach -list`.

Attachment-isolation fixtures (one bad attachment must not lose the invoice):
  corrupt_supplement.pdf    valid factur-x.xml (EN16931 CII, invoice INV-ISO-1, payable 119.00) + supplement.xml
                            (relationship Data) whose flate stream is corrupt -> zugferd + pdf.attachment_skipped
  corrupt_invoice_only.pdf  factur-x.xml with a corrupt flate stream and nothing else -> pdf.malformed
  shared_bombs.pdf          64 *.xml attachments sharing one 300 MiB zero stream: per-attachment budget
                            rollbacks must not multiply the decompression work -> limit.decoded_bytes, fast
"""
import os
import random
import struct
import zlib

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "test", "data", "hostile", "pdf")
HDR = b"%PDF-1.7\n%\xe2\xe3\xcf\xd3\n"
XML = b'<?xml version="1.0"?><rsm:CrossIndustryInvoice xmlns:rsm="urn:un:unece:uncefact:data:standard:CrossIndustryInvoice:100"/>'


def stream(data, extra=b"", length=None):
    n = len(data) if length is None else length
    return b"<< /Length %d %s>>\nstream\n" % (n, extra) + data + b"\nendstream"


def build(objs, root=1, trailer_extra=b"", prev_self=False, header=HDR, xref_ok=True, size=None):
    out = bytearray(header)
    offs = {}
    for num in sorted(objs):
        offs[num] = len(out)
        out += b"%d 0 obj\n" % num + objs[num] + b"\nendobj\n"
    xpos = len(out)
    size = size if size is not None else max(objs) + 1
    out += b"xref\n0 %d\n" % size
    for i in range(size):
        if i in offs:
            out += b"%010d 00000 n \n" % (offs[i] if xref_ok else 7)
        else:
            out += b"0000000000 65535 f \n"
    prev = b"/Prev %d " % xpos if prev_self else b""
    out += b"trailer\n<< /Size %d /Root %d 0 R %s%s>>\nstartxref\n%d\n%%%%EOF\n" % (
        size, root, prev, trailer_extra, xpos)
    return bytes(out)


def filespec(name, ef_obj, rel=b"Data", extra=b""):
    return (b"<< /Type /Filespec /F (%s) /UF (%s) /EF << /F %d 0 R >> /AFRelationship /%s %s>>"
            % (name, name, ef_obj, rel, extra))


def base_objs(names_array=b"[]", catalog_extra=b""):
    return {
        1: b"<< /Type /Catalog /Pages 2 0 R /Names << /EmbeddedFiles 3 0 R >> %s>>" % catalog_extra,
        2: b"<< /Type /Pages /Kids [] /Count 0 >>",
        3: b"<< /Names %s >>" % names_array,
    }


def with_attachments(n, data=XML):
    objs = base_objs()
    arr = b"["
    for i in range(n):
        name = b"f%04d.xml" % i
        objs[10 + 2 * i] = filespec(name, 11 + 2 * i)
        objs[11 + 2 * i] = stream(data, b"/Type /EmbeddedFile /Subtype /text#2Fxml ")
        arr += b"(%s) %d 0 R " % (name, 10 + 2 * i)
    objs[3] = b"<< /Names %s] >>" % arr
    return objs


def flate_zeros(total):
    """Deflate `total` zero bytes without holding them in memory."""
    c = zlib.compressobj(9)
    out = bytearray()
    chunk = b"\0" * (1 << 20)
    left = total
    while left > 0:
        k = min(left, len(chunk))
        out += c.compress(chunk[:k])
        left -= k
    out += c.flush()
    return bytes(out)


def png_up(rows, cols):
    out = bytearray()
    prev = bytes(cols)
    for r in rows:
        out.append(2)
        out += bytes((a - b) & 255 for a, b in zip(r, prev))
        prev = r
    return bytes(out)


def xref_stream_pdf():
    """PDF 1.5 file: xref stream (/W [1 4 2], PNG-Up predictor) + an object stream + flate attachment."""
    members = {
        1: b"<< /Type /Catalog /Pages 2 0 R /Names << /EmbeddedFiles 3 0 R >> /AF [10 0 R] >>",
        2: b"<< /Type /Pages /Kids [] /Count 0 >>",
        3: b"<< /Names [(zugferd-invoice.xml) 10 0 R] >>",
        10: b"<< /Type /Filespec /F (zugferd-invoice.xml) /UF (zugferd-invoice.xml) /Desc (Objstm invoice) "
            b"/EF << /F 11 0 R /UF 11 0 R >> /AFRelationship /Alternative >>",
    }
    order = sorted(members)
    body = b""
    head = b""
    for num in order:
        head += b"%d %d " % (num, len(body))
        body += members[num] + b"\n"
    objstm_data = head + body
    out = bytearray(HDR)
    off = {}
    comp = zlib.compress(XML)
    off[11] = len(out)
    out += b"11 0 obj\n" + stream(comp, b"/Type /EmbeddedFile /Subtype /text#2Fxml /Filter /FlateDecode ") + b"\nendobj\n"
    off[4] = len(out)
    oc = zlib.compress(objstm_data)
    out += b"4 0 obj\n" + stream(oc, b"/Type /ObjStm /N %d /First %d /Filter /FlateDecode " % (len(order), len(head))) + b"\nendobj\n"
    off[5] = len(out)
    rows = []
    for i in range(12):
        if i in members:
            rows.append(struct.pack(">BIH", 2, 4, order.index(i)))
        elif i in off or i == 5:
            rows.append(struct.pack(">BIH", 1, off[i] if i != 5 else len(out), 0))
        else:
            rows.append(struct.pack(">BIH", 0, 0, 65535 if i == 0 else 0))
    raw = png_up(rows, 7)
    xs = zlib.compress(raw)
    xpos = len(out)
    out += b"5 0 obj\n" + stream(xs, b"/Type /XRef /Size 12 /W [1 4 2] /Root 1 0 R "
                                 b"/Filter /FlateDecode /DecodeParms << /Predictor 12 /Columns 7 >> ") + b"\nendobj\n"
    out += b"startxref\n%d\n%%%%EOF\n" % xpos
    return bytes(out)


def build_compact(objs, root=1):
    """Like build() but without the cosmetic newlines: used for the very long object chains."""
    out = bytearray(b"%PDF-1.7\n")
    offs = {}
    for num in sorted(objs):
        offs[num] = len(out)
        out += b"%d 0 obj" % num + objs[num] + b"endobj\n"
    xpos = len(out)
    size = max(objs) + 1
    out += b"xref\n0 %d\n" % size
    for i in range(size):
        if i in offs:
            out += b"%010d 00000 n \n" % offs[i]
        else:
            out += b"0000000000 65535 f \n"
    out += b"trailer\n<</Size %d/Root %d 0 R>>\nstartxref\n%d\n%%%%EOF\n" % (size, root, xpos)
    return bytes(out)


def length_chain_pdf(n=22000):
    """Acyclic chain: stream 11 has /Length 12 0 R, stream 12 has /Length 13 0 R, ... (F1)."""
    objs = base_objs(b"[(chain.xml) 10 0 R]")
    objs[1] = objs[1] + b"\n"
    objs = {k: v + b"\n" for k, v in objs.items()}
    objs[10] = filespec(b"chain.xml", 11) + b"\n"
    for k in range(11, 11 + n):
        objs[k] = b"<</Length %d 0 R>>stream\n\nendstream\n" % (k + 1)
    objs[11 + n] = b"0\n"
    return build_compact(objs)


def objstm_chain_pdf(levels=12000):
    """Chained object streams (F1): the Metadata stream's /Filter is a reference to an object that lives in
    object stream S1, whose own /Filter is a reference to an object in S2, ... S<levels> has a direct filter.
    S_j = object 10+2j (a plain stream), C_j = object 11+2j (the name /FlateDecode, stored inside S_{j+1})."""
    out = bytearray(b"%PDF-1.7\n")
    off = {}

    def put(num, body):
        off[num] = len(out)
        out.extend(b"%d 0 obj" % num + body + b"endobj\n")

    put(1, b"<</Type/Catalog/Pages 2 0 R/Metadata 5 0 R>>\n")
    put(2, b"<</Type/Pages/Kids[]/Count 0>>\n")
    put(5, b"<</Type/Metadata/Subtype/XML/Filter 11 0 R/Length 4>>stream\nabcd\nendstream\n")
    for j in range(1, levels + 1):
        sj = 10 + 2 * j
        header = b"%d 0 " % (11 + 2 * (j - 1))
        data = zlib.compress(header + b"/FlateDecode")
        flt = b"/FlateDecode" if j == levels else b"%d 0 R" % (11 + 2 * j)
        put(sj, b"<</Type/ObjStm/N 1/First %d/Filter %s/Length %d>>stream\n" % (len(header), flt, len(data))
            + data + b"\nendstream\n")
    size = 10 + 2 * levels + 1
    xnum = size
    xpos = len(out)
    off[xnum] = xpos
    rows = b""
    for i in range(size + 1):
        if i in off:
            rows += struct.pack(">BIH", 1, off[i], 0)
        elif i >= 11 and i % 2 == 1:      # C_j lives in S_{j+1}
            j = (i - 11) // 2
            rows += struct.pack(">BIH", 2, 10 + 2 * (j + 1), 0)
        else:
            rows += struct.pack(">BIH", 0, 0, 65535 if i == 0 else 0)
    xs = zlib.compress(rows)
    out.extend(b"%d 0 obj" % xnum + b"<</Type/XRef/Size %d/W[1 4 2]/Root 1 0 R/Filter/FlateDecode/Length %d>>stream\n"
               % (size + 1, len(xs)) + xs + b"\nendstream\nendobj\n")
    out.extend(b"startxref\n%d\n%%%%EOF\n" % xpos)
    return bytes(out)


XMP_NS = b'xmlns:fx="urn:factur-x:pdfa:CrossIndustryDocument:invoice:1p0#"'


def xmp_bomb_pdf(kind, total=16 << 20):
    """A valid attachment plus an XMP packet of `total` bytes that is tiny on disk (flate)."""
    if kind == "amp":
        mid = b"&" * total
        xmp = b"<x:xmpmeta " + XMP_NS + b"><fx:DocumentType>" + mid + b"</fx:DocumentType></x:xmpmeta>"
    else:
        mid = b"xmlns:" * (total // 6)
        xmp = b"<x:xmpmeta " + XMP_NS + b">" + mid + b"</x:xmpmeta>"
    c = zlib.compressobj(9)
    comp = c.compress(xmp) + c.flush()
    objs = with_attachments(1)
    objs[1] = b"<< /Type /Catalog /Pages 2 0 R /Names << /EmbeddedFiles 3 0 R >> /Metadata 4 0 R >>"
    objs[4] = stream(comp, b"/Type /Metadata /Subtype /XML /Filter /FlateDecode ")
    return build(objs)


def utf8_pdf():
    objs = base_objs(b"[(a) 10 0 R (b) 12 0 R]")
    objs[1] = b"<< /Type /Catalog /Pages 2 0 R /Names << /EmbeddedFiles 3 0 R >> /Metadata 4 0 R >>"
    # lone high surrogate in a UTF-16BE /UF
    objs[10] = (b"<< /Type /Filespec /F (plain.xml) /UF <FEFFD800 0041 002E 0078 006D 006C> /EF << /F 11 0 R >> "
                b"/AFRelationship /Data >>")
    objs[11] = stream(XML, b"/Type /EmbeddedFile /Subtype /text#2Fxml ")
    # UTF-8-BOM strings that are not valid UTF-8 (C3 28, C0 AF), invalid bytes in names (#C3#28)
    objs[12] = (b"<< /Type /Filespec /UF <EFBBBF C3 28 2E786D6C> /Desc <EFBBBF 41 C0 AF 42> /EF << /F 13 0 R >> "
                b"/AFRelationship /Data#C3#28 >>")
    objs[13] = stream(XML, b"/Type /EmbeddedFile /Subtype /text#2Fxml#C3#28 ")
    xmp = (b"<x:xmpmeta " + XMP_NS + b"><fx:DocumentType>INV\xc3(OICE</fx:DocumentType><!--\xff\xfe--></x:xmpmeta>")
    objs[4] = stream(xmp, b"/Type /Metadata /Subtype /XML ")
    return build(objs)


def hybrid_pdf(gaps=False):
    """Hybrid-reference file (F8). The /XRefStm section says objects 3 and 10 live in object stream 4.
    gaps=False: the classic table lists them as FREE entries. qpdf 12.4 does NOT override a free table entry
    (`qpdf --show-xref` lists neither object, --list-attachments finds nothing); our reader deliberately does.
    gaps=True: the classic table has no entry for them (subsection gaps). qpdf --show-xref: `3/0: compressed;
    stream = 4, index = 0` and `10/0: compressed; stream = 4, index = 1`, --list-attachments: `hyb.xml -> 11,0`."""
    members = {
        3: b"<< /Names [(hyb.xml) 10 0 R] >>",
        10: filespec(b"hyb.xml", 11),
    }
    order = sorted(members)
    head = b""
    body = b""
    for num in order:
        head += b"%d %d " % (num, len(body))
        body += members[num] + b"\n"
    out = bytearray(HDR)
    off = {}

    def put(num, body_):
        off[num] = len(out)
        out.extend(b"%d 0 obj\n" % num + body_ + b"\nendobj\n")

    put(1, b"<< /Type /Catalog /Pages 2 0 R /Names << /EmbeddedFiles 3 0 R >> >>")
    put(2, b"<< /Type /Pages /Kids [] /Count 0 >>")
    put(11, stream(XML, b"/Type /EmbeddedFile /Subtype /text#2Fxml "))
    put(4, stream(head + body, b"/Type /ObjStm /N %d /First %d " % (len(order), len(head))))
    # the xref stream with the two compressed entries (sections: 3 and 10)
    rows = struct.pack(">BIH", 2, 4, 0) + struct.pack(">BIH", 2, 4, 1)
    xs_off = len(out)
    out.extend(b"5 0 obj\n" + stream(rows, b"/Type /XRef /Size 12 /W [1 4 2] /Index [3 1 10 1] ") + b"\nendobj\n")
    xpos = len(out)
    if gaps:
        out.extend(b"xref\n0 1\n0000000000 65535 f \n1 2\n%010d 00000 n \n%010d 00000 n \n4 2\n%010d 00000 n \n"
                   b"%010d 00000 n \n11 1\n%010d 00000 n \n" % (off[1], off[2], off[4], xs_off, off[11]))
    else:
        out.extend(b"xref\n0 12\n")
        for i in range(12):
            if i in (1, 2, 4, 5, 11):
                o = xs_off if i == 5 else off[i]
                out.extend(b"%010d 00000 n \n" % o)
            else:
                out.extend(b"0000000000 %05d f \n" % (65535 if i == 0 else 0))
    out.extend(b"trailer\n<< /Size 12 /Root 1 0 R /XRefStm %d >>\nstartxref\n%d\n%%%%EOF\n" % (xs_off, xpos))
    return bytes(out)


CII = (
    b'<?xml version="1.0" encoding="UTF-8"?>'
    b'<rsm:CrossIndustryInvoice xmlns:rsm="urn:un:unece:uncefact:data:standard:CrossIndustryInvoice:100" '
    b'xmlns:ram="urn:un:unece:uncefact:data:standard:ReusableAggregateBusinessInformationEntity:100" '
    b'xmlns:udt="urn:un:unece:uncefact:data:standard:UnqualifiedDataType:100">'
    b'<rsm:ExchangedDocumentContext><ram:GuidelineSpecifiedDocumentContextParameter>'
    b'<ram:ID>urn:cen.eu:en16931:2017</ram:ID></ram:GuidelineSpecifiedDocumentContextParameter>'
    b'</rsm:ExchangedDocumentContext>'
    b'<rsm:ExchangedDocument><ram:ID>INV-ISO-1</ram:ID><ram:TypeCode>380</ram:TypeCode>'
    b'<ram:IssueDateTime><udt:DateTimeString format="102">20261211</udt:DateTimeString></ram:IssueDateTime>'
    b'</rsm:ExchangedDocument>'
    b'<rsm:SupplyChainTradeTransaction>'
    b'<ram:IncludedSupplyChainTradeLineItem><ram:AssociatedDocumentLineDocument><ram:LineID>1</ram:LineID>'
    b'</ram:AssociatedDocumentLineDocument><ram:SpecifiedTradeProduct><ram:Name>Widget</ram:Name>'
    b'</ram:SpecifiedTradeProduct><ram:SpecifiedLineTradeAgreement><ram:NetPriceProductTradePrice>'
    b'<ram:ChargeAmount>100.00</ram:ChargeAmount></ram:NetPriceProductTradePrice></ram:SpecifiedLineTradeAgreement>'
    b'<ram:SpecifiedLineTradeDelivery><ram:BilledQuantity unitCode="C62">1</ram:BilledQuantity>'
    b'</ram:SpecifiedLineTradeDelivery><ram:SpecifiedLineTradeSettlement><ram:ApplicableTradeTax>'
    b'<ram:TypeCode>VAT</ram:TypeCode><ram:CategoryCode>S</ram:CategoryCode>'
    b'<ram:RateApplicablePercent>19.00</ram:RateApplicablePercent></ram:ApplicableTradeTax>'
    b'<ram:SpecifiedTradeSettlementLineMonetarySummation><ram:LineTotalAmount>100.00</ram:LineTotalAmount>'
    b'</ram:SpecifiedTradeSettlementLineMonetarySummation></ram:SpecifiedLineTradeSettlement>'
    b'</ram:IncludedSupplyChainTradeLineItem>'
    b'<ram:ApplicableHeaderTradeAgreement><ram:SellerTradeParty><ram:Name>Seller GmbH</ram:Name>'
    b'</ram:SellerTradeParty><ram:BuyerTradeParty><ram:Name>Buyer AG</ram:Name></ram:BuyerTradeParty>'
    b'</ram:ApplicableHeaderTradeAgreement><ram:ApplicableHeaderTradeDelivery/>'
    b'<ram:ApplicableHeaderTradeSettlement><ram:InvoiceCurrencyCode>EUR</ram:InvoiceCurrencyCode>'
    b'<ram:ApplicableTradeTax><ram:CalculatedAmount>19.00</ram:CalculatedAmount><ram:TypeCode>VAT</ram:TypeCode>'
    b'<ram:BasisAmount>100.00</ram:BasisAmount><ram:CategoryCode>S</ram:CategoryCode>'
    b'<ram:RateApplicablePercent>19.00</ram:RateApplicablePercent></ram:ApplicableTradeTax>'
    b'<ram:SpecifiedTradeSettlementHeaderMonetarySummation><ram:LineTotalAmount>100.00</ram:LineTotalAmount>'
    b'<ram:TaxBasisTotalAmount>100.00</ram:TaxBasisTotalAmount>'
    b'<ram:TaxTotalAmount currencyID="EUR">19.00</ram:TaxTotalAmount>'
    b'<ram:GrandTotalAmount>119.00</ram:GrandTotalAmount><ram:DuePayableAmount>119.00</ram:DuePayableAmount>'
    b'</ram:SpecifiedTradeSettlementHeaderMonetarySummation></ram:ApplicableHeaderTradeSettlement>'
    b'</rsm:SupplyChainTradeTransaction></rsm:CrossIndustryInvoice>')


def corrupt_flate():
    """A flate stream whose header is valid but whose body is garbage (inflate -> Z_DATA_ERROR)."""
    return b"\x78\x9c" + b"\xff" * 64


def corrupt_supplement_pdf():
    objs = base_objs(b"[(factur-x.xml) 10 0 R (supplement.xml) 12 0 R]")
    objs[10] = filespec(b"factur-x.xml", 11, b"Alternative")
    objs[11] = stream(CII, b"/Type /EmbeddedFile /Subtype /text#2Fxml ")
    objs[12] = filespec(b"supplement.xml", 13, b"Data")
    objs[13] = stream(corrupt_flate(), b"/Type /EmbeddedFile /Subtype /text#2Fxml /Filter /FlateDecode ")
    return build(objs)


def corrupt_invoice_only_pdf():
    objs = base_objs(b"[(factur-x.xml) 10 0 R]")
    objs[10] = filespec(b"factur-x.xml", 11, b"Alternative")
    objs[11] = stream(corrupt_flate(), b"/Type /EmbeddedFile /Subtype /text#2Fxml /Filter /FlateDecode ")
    return build(objs)


def lazy_big_pdf():
    """A valid factur-x.xml plus a 300 MiB-of-zeros flate attachment (> the 256 MiB decoded budget) (F10)."""
    objs = base_objs(b"[(big.bin) 12 0 R (factur-x.xml) 10 0 R]")
    objs[10] = filespec(b"factur-x.xml", 11, b"Alternative")
    objs[11] = stream(XML, b"/Type /EmbeddedFile /Subtype /text#2Fxml ")
    objs[12] = filespec(b"big.bin", 13, b"Unspecified")
    objs[13] = stream(flate_zeros(300 << 20), b"/Type /EmbeddedFile /Subtype /application#2Foctet-stream /Filter /FlateDecode ")
    return build(objs)


def many_nonef_pdf():
    """100 /AF filespecs without /EF (F12) + 2 real embedded files."""
    objs = {
        1: b"<< /Type /Catalog /Pages 2 0 R /AF [" + b" ".join(b"%d 0 R" % (20 + k) for k in range(100)) + b" 10 0 R 12 0 R] >>",
        2: b"<< /Type /Pages /Kids [] /Count 0 >>",
        10: filespec(b"one.xml", 11),
        11: stream(XML, b"/Type /EmbeddedFile /Subtype /text#2Fxml "),
        12: filespec(b"two.xml", 13),
        13: stream(b"<b/>", b"/Type /EmbeddedFile /Subtype /text#2Fxml "),
    }
    for k in range(100):
        objs[20 + k] = b"<< /Type /Filespec /F (ref%d.txt) >>" % k
    return build(objs)


def cycle_skip_pdf():
    """No xref, no trailer: the catalogue is found by the scan. Object 20 has a self-referencing /Length (F13)."""
    objs = with_attachments(1)
    objs[20] = b"<< /Length 20 0 R >>\nstream\nabc\nendstream"
    out = bytearray(HDR)
    for num in sorted(objs, reverse=True):  # descending, so the cycle object is met before the catalogue
        out.extend(b"%d 0 obj\n" % num + objs[num] + b"\nendobj\n")
    return bytes(out)


def xref_indirect_filter_pdf():
    """The older xref STREAM has /Filter 6 0 R (an indirect value, forbidden). The newest section is a classic
    table that redefines object 6, so a reader that resolves the reference while the xref is half loaded would
    succeed and trust the xref (F14). Object 10 exists twice: the xref points at good.xml, the later (stale)
    definition is stale.xml, which a whole-file recovery scan prefers."""
    out = bytearray(HDR)
    off = {}

    def put(num, body):
        off[num] = len(out)
        out.extend(b"%d 0 obj\n" % num + body + b"\nendobj\n")

    put(1, b"<< /Type /Catalog /Pages 2 0 R /Names << /EmbeddedFiles 3 0 R >> >>")
    put(2, b"<< /Type /Pages /Kids [] /Count 0 >>")
    put(3, b"<< /Names [(k) 10 0 R] >>")
    put(6, b"/FlateDecode")
    put(10, filespec(b"good.xml", 11))
    put(11, stream(XML, b"/Type /EmbeddedFile /Subtype /text#2Fxml "))
    rows = b""
    for i in range(12):
        if i in off:
            rows += struct.pack(">BIH", 1, off[i], 0)
        elif i == 5:
            rows += struct.pack(">BIH", 1, len(out), 0)
        else:
            rows += struct.pack(">BIH", 0, 0, 65535 if i == 0 else 0)
    xs = zlib.compress(rows)
    xs_off = len(out)
    out.extend(b"5 0 obj\n" + stream(xs, b"/Type /XRef /Size 12 /W [1 4 2] /Root 1 0 R /Filter 6 0 R ") + b"\nendobj\n")
    # stale duplicate of object 10 (not referenced by any xref)
    out.extend(b"10 0 obj\n" + filespec(b"stale.xml", 11) + b"\nendobj\n")
    new6 = len(out)
    out.extend(b"6 0 obj\n/FlateDecode\nendobj\n")
    xpos = len(out)
    out.extend(b"xref\n6 1\n%010d 00000 n \ntrailer\n<< /Size 12 /Root 1 0 R /Prev %d >>\nstartxref\n%d\n%%%%EOF\n"
               % (new6, xs_off, xpos))
    return bytes(out)


def shared_bombs_pdf():
    objs = base_objs()
    arr = b"["
    for i in range(64):
        name = b"f%04d.xml" % i
        objs[10 + i] = filespec(name, 200)
        arr += b"(%s) %d 0 R " % (name, 10 + i)
    objs[3] = b"<< /Names %s] >>" % arr
    objs[200] = stream(flate_zeros(300 << 20), b"/Type /EmbeddedFile /Subtype /text#2Fxml /Filter /FlateDecode ")
    return build(objs)


def main():
    os.makedirs(OUT, exist_ok=True)
    files = {}

    # plain PDF without any attachment: valid input, zero attachments
    files["plain.pdf"] = build({1: b"<< /Type /Catalog /Pages 2 0 R >>", 2: b"<< /Type /Pages /Kids [] /Count 0 >>"})

    # >1 GiB of zeros inside one flate stream (about 1 MB on disk)
    objs = base_objs(b"[(bomb.xml) 10 0 R]")
    objs[10] = filespec(b"bomb.xml", 11)
    objs[11] = stream(flate_zeros((1 << 30) + (1 << 26)), b"/Type /EmbeddedFile /Subtype /text#2Fxml /Filter /FlateDecode ")
    files["flate_bomb.pdf"] = build(objs)

    # /Kids reference cycle in the EmbeddedFiles name tree (obj 3 lists itself)
    objs = base_objs()
    objs[3] = b"<< /Kids [3 0 R] >>"
    files["kids_cycle.pdf"] = build(objs)

    # catalogue is its own kid
    objs = base_objs()
    objs[1] = b"<< /Type /Catalog /Kids [1 0 R] /Names << /EmbeddedFiles 1 0 R >> >>"
    files["kids_cycle_root.pdf"] = build(objs)

    # trailer /Prev points back at the same xref section
    files["prev_cycle.pdf"] = build(with_attachments(1), prev_self=True)

    # stream whose /Length is an indirect reference to the stream object itself
    objs = base_objs(b"[(self.xml) 10 0 R]")
    objs[10] = filespec(b"self.xml", 11)
    objs[11] = b"<< /Length 11 0 R /Type /EmbeddedFile >>\nstream\n" + XML + b"\nendstream"
    files["self_length.pdf"] = build(objs)

    # absurd /Length (still inside the file's int range) and absurd /Size
    objs = base_objs(b"[(len.xml) 10 0 R]")
    objs[10] = filespec(b"len.xml", 11)
    objs[11] = stream(XML, b"/Type /EmbeddedFile ", length=4000000000)
    files["absurd_length.pdf"] = build(objs)
    files["absurd_size.pdf"] = build(with_attachments(1)).replace(b"/Size 12", b"/Size 4000000000")

    # valid file cut in the middle of the attachment stream
    good = build(with_attachments(1, data=bytes(random.Random(1).randrange(256) for _ in range(3000))))
    cut = good.index(b"stream\n") + 1500
    files["truncated.pdf"] = good[:cut]

    # 100000 nested arrays in the catalogue
    n = 100000
    objs = base_objs()
    objs[1] = b"<< /Type /Catalog /Pages 2 0 R /X " + b"[" * n + b"]" * n + b" >>"
    files["nested_arrays.pdf"] = build(objs)
    objs[1] = b"<< /Type /Catalog /Pages 2 0 R /X " + b"<</A " * n + b"1" + b">>" * n + b" >>"
    files["nested_dicts.pdf"] = build(objs)

    # encrypted (classic trailer)
    files["encrypted.pdf"] = build(with_attachments(1), trailer_extra=b"/Encrypt 20 0 R ")
    # (the Encrypt dictionary object itself)
    enc = with_attachments(1)
    enc[20] = b"<< /Filter /Standard /V 1 /R 2 /O (aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa) /U (bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb) /P -4 >>"
    files["encrypted.pdf"] = build(enc, trailer_extra=b"/Encrypt 20 0 R ")

    # 1000 tiny embedded files (default limit is 64)
    files["many_files.pdf"] = build(with_attachments(1000, data=b"<a/>"))

    # random garbage after the header
    rnd = random.Random(20261211)
    files["garbage.pdf"] = b"%PDF-1.7\n" + bytes(rnd.randrange(256) for _ in range(4096))

    # a structurally fine file with wrong xref offsets (fallback scan must find everything)
    files["bad_xref.pdf"] = build(with_attachments(1), xref_ok=False)
    # no xref, no trailer at all
    ok = build(with_attachments(1))
    files["no_xref.pdf"] = ok[:ok.index(b"xref\n")]

    # string decoding: UTF-16BE /UF, hex /F name, octal escapes and \( in /Desc, name with #2F mime
    objs = base_objs(b"[(k) 10 0 R]")
    objs[10] = (b"<< /Type /Filespec /F <72656368 6E756E672E786D6C> /UF <FEFF00FC0062006500720077002E0078006D006C> "
                b"/Desc (Rechnung \\344\\366\\374 \\(Test\\) \\101) /EF << /F 11 0 R >> /AFRelationship /Supplement >>")
    objs[11] = stream(XML, b"/Type /EmbeddedFile /Subtype /application#2Fxml ")
    files["strings.pdf"] = build(objs)

    # attachments only through /AF (no name tree) + same filespec listed twice (de-duplication)
    objs = {
        1: b"<< /Type /Catalog /Pages 2 0 R /AF [10 0 R 10 0 R 12 0 R] >>",
        2: b"<< /Type /Pages /Kids [] /Count 0 >>",
        10: filespec(b"factur-x.xml", 11, b"Alternative"),
        11: stream(XML, b"/Type /EmbeddedFile /Subtype /text#2Fxml "),
        12: filespec(b"extra.txt", 13, b"Unspecified", b"/Desc (Extra) "),
        13: stream(b"hello", b"/Type /EmbeddedFile /Subtype /text#2Fplain "),
    }
    files["af_only.pdf"] = build(objs)

    # incremental update: object 10 is redefined with a new name; the old xref is reached through /Prev
    base = build(with_attachments(1))
    old_xpos = int(base.rsplit(b"startxref\n", 1)[1].split()[0])
    upd = bytearray(base)
    new_off = len(upd)
    upd += b"10 0 obj\n" + filespec(b"new.xml", 11) + b"\nendobj\n"
    xpos = len(upd)
    upd += b"xref\n10 1\n%010d 00000 n \ntrailer\n<< /Size 22 /Root 1 0 R /Prev %d >>\nstartxref\n%d\n%%%%EOF\n" % (
        new_off, old_xpos, xpos)
    files["incremental.pdf"] = bytes(upd)

    # xref stream + object stream + flate + predictor
    files["xrefstream.pdf"] = xref_stream_pdf()

    # XMP with a non-"fx" prefix, ZUGFeRD 2p0 namespace, values as attributes and as an element
    xmp = (b'<?xpacket begin="" id="W5M0MpCehiHzreSzNTczkc9d"?><x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF '
           b'xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#"><rdf:Description rdf:about="" '
           b'xmlns:zf="urn:zugferd:pdfa:CrossIndustryDocument:invoice:2p0#" zf:DocumentType="INVOICE" '
           b"zf:DocumentFileName='zugferd-invoice.xml' zf:Version=\"2p0\"><zf:ConformanceLevel>EN &amp; 16931"
           b'</zf:ConformanceLevel></rdf:Description></rdf:RDF></x:xmpmeta><?xpacket end="w"?>')
    objs = with_attachments(1)
    objs[1] = b"<< /Type /Catalog /Pages 2 0 R /Names << /EmbeddedFiles 3 0 R >> /Metadata 4 0 R >>"
    objs[4] = stream(xmp, b"/Type /Metadata /Subtype /XML ")
    files["xmp_attr.pdf"] = build(objs)

    # ---- hardening battery (crew F1, F3, F5, F7, F8, F10, F12, F13, F14)
    files["length_chain.pdf"] = length_chain_pdf()
    files["objstm_chain.pdf"] = objstm_chain_pdf()
    files["xmp_amp.pdf"] = xmp_bomb_pdf("amp")
    files["xmp_xmlns.pdf"] = xmp_bomb_pdf("xmlns")
    files["scan_trailer_string.pdf"] = b"%PDF-1.7\n" + b"trailer<</a(" * 100000 + b"x" * 400000
    files["utf8_names.pdf"] = utf8_pdf()
    files["hybrid_xref.pdf"] = hybrid_pdf()
    files["hybrid_gap.pdf"] = hybrid_pdf(gaps=True)
    files["lazy_big.pdf"] = lazy_big_pdf()
    files["many_nonef.pdf"] = many_nonef_pdf()
    files["cycle_skip.pdf"] = cycle_skip_pdf()
    files["xref_indirect_filter.pdf"] = xref_indirect_filter_pdf()
    files["corrupt_supplement.pdf"] = corrupt_supplement_pdf()
    files["corrupt_invoice_only.pdf"] = corrupt_invoice_only_pdf()
    files["shared_bombs.pdf"] = shared_bombs_pdf()

    for name, data in sorted(files.items()):
        with open(os.path.join(OUT, name), "wb") as f:
            f.write(data)
        print("%-24s %9d bytes" % (name, len(data)))


if __name__ == "__main__":
    main()
