#!/usr/bin/env python3
"""Generate the small hand-made PDFs under test/data/hostile/pdf/ (stdlib only, deterministic).

Run from anywhere:  python3 scripts/gen_hostile_pdfs.py

The expected values the tests assert for the "good" files (strings.pdf, af_only.pdf, incremental.pdf,
xrefstream.pdf, bad_xref.pdf, no_xref.pdf) are the values written here, cross-checked with
`qpdf --check` / `qpdf --list-attachments` / `pdfdetach -list`.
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

    for name, data in sorted(files.items()):
        with open(os.path.join(OUT, name), "wb") as f:
            f.write(data)
        print("%-24s %9d bytes" % (name, len(data)))


if __name__ == "__main__":
    main()
