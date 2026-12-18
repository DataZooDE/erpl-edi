#!/usr/bin/env python3
"""Generate the hostile PDFs for the helper's `text` and `pages` kinds (ADR 0010 decision 7) under
test/data/hostile/pdf_render/, and copy them as seeds to test/fuzz/corpus/helper_pages/ (stdlib only, deterministic).

Run from anywhere:  python3 scripts/gen_hostile_pdf_render.py

Each file and what the helper must do with it (rust/erpl-edi-rs/tests/pdf_helper.rs, rust/erpl-edi-render/tests/pdf.rs):
  image_bomb.pdf        one page drawing a 50 000 x 50 000 8-bit grey image (2.5 G pixels declared; the stream is
                        1 MiB of deflated zeros). Never decoded: limit `image` for `pages` and `text`.
  smask_bomb.pdf        a 10 x 10 image whose /SMask is 50 000 x 50 000: limit `image`.
  xobject_recursion.pdf a form XObject that draws a rectangle and itself twice (2^depth draws; hayro stops at depth
                        50, i.e. ~2^50 operations): limit `operations`.
  xobject_fanout.pdf    40 nested forms, each drawing the next 10 times: limit `operations`.
  huge_mediabox.pdf     one 200 000 x 200 000 pt page with the text "HUGE PAGE 4711": limit `page_size` for `pages`;
                        `text` reads "HUGE PAGE 4711".
  many_pages.pdf        1000 pages, each with the text "Page n": limit `pages` (default llm_max_pages 20).
  broken_font.pdf       text in a font whose /FontFile2 is garbage, then text in Helvetica: no crash, never a panic.
"""
import os
import shutil
import zlib

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
OUT = os.path.join(ROOT, "test", "data", "hostile", "pdf_render")
SEEDS = os.path.join(ROOT, "test", "fuzz", "corpus", "helper_pages")
HDR = b"%PDF-1.7\n%\xe2\xe3\xcf\xd3\n"
HELV = b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"


def stream(data, extra=b""):
    return b"<< /Length %d %s>>\nstream\n" % (len(data), extra) + data + b"\nendstream"


def build(objs, root=1):
    out = bytearray(HDR)
    offs = {}
    for num in sorted(objs):
        offs[num] = len(out)
        out += b"%d 0 obj\n" % num + objs[num] + b"\nendobj\n"
    xpos = len(out)
    size = max(objs) + 1
    out += b"xref\n0 %d\n" % size
    for i in range(size):
        out += b"%010d 00000 n \n" % offs[i] if i in offs else b"0000000000 65535 f \n"
    out += b"trailer\n<< /Size %d /Root %d 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (size, root, xpos)
    return bytes(out)


def one_page(content, resources=b"", media=b"[0 0 595 842]", extra=None, fonts=b"/F1 5 0 R"):
    objs = {
        1: b"<< /Type /Catalog /Pages 2 0 R >>",
        2: b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        3: b"<< /Type /Page /Parent 2 0 R /MediaBox %s /Resources << /Font << %s >> %s >> /Contents 4 0 R >>"
        % (media, fonts, resources),
        4: stream(content),
        5: HELV,
    }
    objs.update(extra or {})
    return build(objs)


def deflated_zeros(n):
    c = zlib.compressobj(9)
    out = c.compress(b"\0" * n)
    return out + c.flush()


def image_bomb():
    img = stream(deflated_zeros(1 << 20),
                 b"/Type /XObject /Subtype /Image /Width 50000 /Height 50000 /ColorSpace /DeviceGray "
                 b"/BitsPerComponent 8 /Filter /FlateDecode ")
    return one_page(b"q 500 0 0 500 50 50 cm /Im1 Do Q", b"/XObject << /Im1 6 0 R >>", extra={6: img})


def smask_bomb():
    img = stream(b"\xff" * 300, b"/Type /XObject /Subtype /Image /Width 10 /Height 10 /ColorSpace /DeviceRGB "
                 b"/BitsPerComponent 8 /SMask 7 0 R ")
    mask = stream(deflated_zeros(1 << 20),
                  b"/Type /XObject /Subtype /Image /Width 50000 /Height 50000 /ColorSpace /DeviceGray "
                  b"/BitsPerComponent 8 /Filter /FlateDecode ")
    return one_page(b"q 500 0 0 500 50 50 cm /Im1 Do Q", b"/XObject << /Im1 6 0 R >>", extra={6: img, 7: mask})


def xobject_recursion():
    form = stream(b"0 0 10 10 re f /X Do /X Do",
                  b"/Type /XObject /Subtype /Form /BBox [0 0 100 100] /Resources << /XObject << /X 6 0 R >> >> ")
    return one_page(b"/X Do", b"/XObject << /X 6 0 R >>", extra={6: form})


def xobject_fanout(levels=40, fan=10):
    extra = {}
    for i in range(levels):
        num = 6 + i
        if i + 1 < levels:
            body = b"0 0 1 1 re f " + b"/N Do " * fan
            res = b"/Resources << /XObject << /N %d 0 R >> >> " % (num + 1)
        else:
            body, res = b"0 0 1 1 re f", b""
        extra[num] = stream(body, b"/Type /XObject /Subtype /Form /BBox [0 0 100 100] " + res)
    return one_page(b"/N Do", b"/XObject << /N 6 0 R >>", extra=extra)


def huge_mediabox():
    return one_page(b"BT /F1 2000 Tf 1000 100000 Td (HUGE PAGE 4711) Tj ET", media=b"[0 0 200000 200000]")


def many_pages(n=1000):
    objs = {1: b"<< /Type /Catalog /Pages 2 0 R >>", 4: HELV}
    kids = []
    for i in range(n):
        page, content = 10 + 2 * i, 11 + 2 * i
        kids.append(b"%d 0 R" % page)
        objs[page] = (b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Resources << /Font << /F1 4 0 R >> >> "
                      b"/Contents %d 0 R >>" % content)
        objs[content] = stream(b"BT /F1 12 Tf 20 100 Td (Page %d) Tj ET" % (i + 1))
    objs[2] = b"<< /Type /Pages /Kids [%s] /Count %d >>" % (b" ".join(kids), n)
    return build(objs)


def broken_font():
    garbage = bytes((i * 131 + 7) % 256 for i in range(4096))
    font = (b"<< /Type /Font /Subtype /TrueType /BaseFont /Broken /FirstChar 32 /LastChar 126 "
            b"/Widths [%s] /FontDescriptor 7 0 R /Encoding /WinAnsiEncoding >>" % b" ".join([b"500"] * 95))
    desc = (b"<< /Type /FontDescriptor /FontName /Broken /Flags 32 /FontBBox [0 0 1000 1000] /ItalicAngle 0 "
            b"/Ascent 800 /Descent -200 /CapHeight 700 /StemV 80 /FontFile2 8 0 R >>")
    return one_page(b"BT /F2 12 Tf 50 700 Td (BROKEN FONT TEXT) Tj ET BT /F1 12 Tf 50 600 Td (Helvetica 0815) Tj ET",
                    extra={6: font, 7: desc, 8: stream(garbage, b"/Length1 4096 ")}, fonts=b"/F1 5 0 R /F2 6 0 R")


FILES = {
    "image_bomb.pdf": image_bomb,
    "smask_bomb.pdf": smask_bomb,
    "xobject_recursion.pdf": xobject_recursion,
    "xobject_fanout.pdf": xobject_fanout,
    "huge_mediabox.pdf": huge_mediabox,
    "many_pages.pdf": many_pages,
    "broken_font.pdf": broken_font,
}


def main():
    os.makedirs(OUT, exist_ok=True)
    os.makedirs(SEEDS, exist_ok=True)
    for name, make in FILES.items():
        data = make()
        with open(os.path.join(OUT, name), "wb") as f:
            f.write(data)
        print(f"{name}: {len(data)} bytes")
    # Fuzz seeds: the hostile files that are small, plus one real invoice page.
    for name in FILES:
        if os.path.getsize(os.path.join(OUT, name)) <= 256 * 1024:
            shutil.copyfile(os.path.join(OUT, name), os.path.join(SEEDS, name))
    shutil.copyfile(os.path.join(ROOT, "test", "data", "committed", "llm", "invoice_EN16931-stripped.pdf"),
                    os.path.join(SEEDS, "invoice_EN16931-stripped.pdf"))


if __name__ == "__main__":
    main()
