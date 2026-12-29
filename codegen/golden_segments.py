#!/usr/bin/env python3
"""Independent oracle for the `segments` column (ADR 0012): every segment of every message of the committed EDIFACT and
X12 files, with its position. It is the expected side of test/sql/segments_golden.test.

Shares no code with erpl_edi. The tokeniser follows ISO 9735 (UNA service string, release character, the syntax 4
repetition separator) and ASC X12.6 (separators from the fixed positions of ISA, ISA11 as repetition separator from
00402). The group tables below are the documented design (ADR 0006, decision 7), written again in a compact form; the
position rules are those of ADR 0012. Standard library only.

One CSV row per segment of a message: file, document_index, segment_index, tag, elements (JSON: element -> repetition
-> component, empty positions ""), section, line, within. An empty field is NULL.

Files: everything under test/data/committed that starts with UNA, UNB, UNH or ISA. Messages that are cut off, and files
that break the syntax, are left out and printed. No message is left out for size. An ISA that is not padded to its fixed
width is kept and printed, because the separators are still unambiguous (edinet/x12.810a.edi is such a file).

    python3 codegen/golden_segments.py            # write test/data/golden/segments.csv
    python3 codegen/golden_segments.py --check    # fail if the committed file is not current
"""
import csv
import io
import json
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE = "test/data/committed"
TARGET = "test/data/golden/segments.csv"
QUALIFIER_LIMIT = 35


# --- group tables ----------------------------------------------------------------------------------------------------

def g(members="", **children):
    """One group: the tags of its member segments and its child groups by trigger tag."""
    return set(members.split()), children


_DTM = g("DTM")
_LOC_QD = g("QTY DTM")
_NAD = g("LOC FII", RFF=_DTM, DOC=_DTM, CTA=g("COM"))
_ALC_CHILDREN = dict(QTY=g("RNG"), PCD=g("RNG"), MOA=g("RNG CUX DTM"), RTE=g("RNG"), TAX=g("MOA"))
_X12_N1 = g("N2 N3 N4 REF PER FOB DMG")
_X12_ORDER_HEAD = ("CUR REF PER TAX FOB CTP PAM CSH SAC ITD DIS INC DTM LDT SI PID MEA PWK PKG TD1 TD5 TD3 TD4 TC2 "
                   "AMT CTT NTE")
_X12_PO1 = "LIN CTP PO3 PO4 PID MEA PWK PKG SCH DTM REF TD1 TD5 IT8 TAX TXI SAC TC2 NTE"


def _invoic():
    moa = g("CUX DTM RFF")
    tax = g("MOA LOC")
    alc = g("ALI DTM FTX", RFF=_DTM, **_ALC_CHILDREN)
    lin = g("PIA IMD MEA QTY PCD ALI DTM GIN GIR QVR EQD FTX DLM",
            MOA=moa, PAT=g("DTM PCD MOA"), PRI=g("CUX APR RNG DTM"), RFF=_DTM, PAC=g("MEA EQD PCI"), LOC=_LOC_QD,
            TAX=tax, NAD=_NAD, ALC=alc, TDT=g("LOC"), TOD=g("LOC"), RCS=g("RFF DTM FTX"))
    return g("BGM DTM PAI ALI IMD FTX LOC GIS DGS CNT",
             RFF=_DTM, NAD=_NAD, TAX=tax, CUX=_DTM, PAT=g("DTM PCD MOA PAI FII"), TDT=g("LOC"), TOD=g("LOC"),
             PAC=g("MEA PCI"), ALC=alc, RCS=g("RFF DTM FTX"), MOA=g(), LIN=lin,
             UNS=g("CNT", MOA=moa, TAX=tax, ALC=alc))


def _orders():
    moa = g("CUX DTM RFF")
    alc = g("ALI DTM FTX", **_ALC_CHILDREN)
    lin = g("PIA IMD MEA QTY PCD ALI DTM GIN GIR QVR DOC FTX DGS",
            MOA=moa, PAT=g("DTM PCD MOA"), PRI=g("CUX APR RNG DTM"), RFF=_DTM, PAC=g("MEA QTY DTM PCI"), LOC=_LOC_QD,
            TAX=g("MOA LOC"), NAD=_NAD, ALC=alc, TDT=g("LOC"), TOD=g("LOC"))
    return g("BGM DTM PAI ALI IMD FTX CNT",
             RFF=_DTM, NAD=_NAD, CUX=_DTM, PAT=g("DTM PCD MOA"), TOD=g("LOC"), TDT=g("LOC"), ALC=alc, LIN=lin,
             UNS=g("CNT", MOA=moa))


def _desadv():
    lin = g("PIA IMD MEA QTY ALI GIN GIR DLM DTM FTX QVR PCI DGS", RFF=_DTM, LOC=_LOC_QD, NAD=_NAD)
    pac = g("MEA QTY DTM PCI RFF GIN")
    return g("BGM DTM ALI MEA FTX CNT UNS LOC",
             RFF=_DTM, NAD=_NAD, TDT=g("LOC DTM RFF"), TOD=g("LOC"), CPS=g("FTX", PAC=pac, LIN=lin), LIN=lin)


# (syntax, message type) -> root group
TABLES = {
    ("edifact", "INVOIC"): _invoic(),
    ("edifact", "ORDERS"): _orders(),
    ("edifact", "DESADV"): _desadv(),
    ("x12", "810"): g(
        "BIG NTE CUR REF YNQ PER ITD DTM FOB PID MEA PWK PKG L7 BAL INC PAM TDS TXI CAD AMT SAC ISS CTT",
        N1=g("N2 N3 N4 REF PER DMG"), LM=g("LQ"), N9=g("MSG"),
        IT1=g("CRC QTY CUR IT3 TXI CTP PAM MEA PWK PKG PO4 ITD REF YNQ PER IT8 DTM CAD L7 SR",
              PID=g("MEA"), SAC=g("TXI"), SLN=g("DTM REF PID SAC TC2 TXI"), N1=g("N2 N3 N4 REF PER DMG"))),
    ("x12", "856"): g("BSN DTM CTT", HL=g("LIN SN1 SLN PRF PO4 PID MEA PWK PKG TD1 TD3 TD4 TD5 REF DTM FOB CLD SDQ MAN "
                                          "TMD ITA PAL LDT", N1=_X12_N1)),
    ("x12", "850"): g("BEG " + _X12_ORDER_HEAD, N1=_X12_N1, PO1=g(_X12_PO1 + " SLN", N1=_X12_N1)),
    ("x12", "855"): g("BAK " + _X12_ORDER_HEAD, N1=_X12_N1, PO1=g(_X12_PO1 + " ACK", N1=_X12_N1)),
    ("x12", "830"): g("BFR DTM REF NTE PER CTT", N1=_X12_N1,
                      LIN=g("UIT PID PO4 ATH SDP TD5 REF PRS PER MEA CUR QTY DTM LDT",
                            N1=_X12_N1, FST=g("SDQ DTM JIT QTY"), SHP=g("REF DTM"))),
}
LINE_TRIGGERS = {"LIN", "IT1", "PO1"}
DETAIL_TRIGGERS = {"HL", "CPS"}
SUMMARY_TAGS = {"UNS", "TDS", "CTT", "CNT"}


# --- positions -------------------------------------------------------------------------------------------------------

def qualifier(elements):
    return elements[0][0][0] if elements else ""


def positions(segments, root):
    """[(section, line, within)] for the segments [(tag, elements)] of one message."""
    if root is None:
        return [(None, None, None)] * len(segments)
    # a stack entry: (group, line number or None, path of within labels, inside a detail group)
    stack = [(root, None, (), False)]
    lines = 0
    placed = []
    for tag, elements in segments:
        if tag in ("UNH", "UNT", "ST", "SE"):
            placed.append(None)
            continue
        opened = None  # the frame of the parent, when this segment is a trigger
        for depth in range(len(stack) - 1, -1, -1):
            members, children = stack[depth][0]
            if tag in members:
                del stack[depth + 1:]
                break
            if tag in children:
                del stack[depth + 1:]
                _, line, path, detail = stack[depth]
                opened = (line, path)
                if tag in LINE_TRIGGERS:
                    lines += 1
                    line, detail = lines, True
                elif tag != "UNS":
                    q = qualifier(elements)[:QUALIFIER_LIMIT]
                    path = path + (tag + "+" + q if q else tag,)
                    detail = detail or tag in DETAIL_TRIGGERS
                stack.append((children[tag], line, path, detail))
                break
        # else: an unknown segment stays in the innermost open group
        _, line, path, detail = stack[-1]
        # a trigger is on the line it opens, but hangs from its parent's path
        within = opened[1] if opened else path
        placed.append((line, "/".join(within) or None, detail))

    last_detail = max((i for i, p in enumerate(placed) if p and p[2]), default=None)
    first_summary = next((i for i, (tag, _) in enumerate(segments) if tag in SUMMARY_TAGS), None)
    out = []
    for i, ((tag, _), p) in enumerate(zip(segments, placed)):
        if p is None:
            out.append(("header" if tag in ("UNH", "ST") else "summary", None, None))
            continue
        line, within, detail = p
        if detail:
            section = "detail"
        elif (first_summary is not None and i >= first_summary) or (last_detail is not None and i > last_detail):
            section = "summary"
        else:
            section = "header"
        out.append((section, line, within))
    return out


# --- tokenisers ------------------------------------------------------------------------------------------------------

class SyntaxBroken(Exception):
    pass


def split(text, separator, release):
    """Split at separator, honouring the release character; the release characters stay for the next level."""
    if not release:
        return text.split(separator) if separator else [text]
    parts, current, i = [], "", 0
    while i < len(text):
        if text[i] == release and i + 1 < len(text):
            current += text[i:i + 2]
            i += 2
        elif text[i] == separator:
            parts.append(current)
            current = ""
            i += 1
        else:
            current += text[i]
            i += 1
    parts.append(current)
    return parts


def unrelease(text, release):
    return re.sub(re.escape(release) + "(.)", r"\1", text, flags=re.S) if release else text


def segment(raw, element, component, repetition, release):
    parts = split(raw, element, release)
    tag = split(parts[0], component, release)[0] if component else parts[0]
    if not re.fullmatch(r"[A-Z][A-Z0-9]{1,2}", tag):
        raise SyntaxBroken("not a segment tag: %r" % tag[:20])
    elements = [[[unrelease(c, release) for c in split(r, component, release)]
                 for r in (split(e, repetition, release) if repetition else [e])]
                for e in parts[1:]]
    return tag, elements


def edifact(text):
    """The segments of an EDIFACT file and whether it ends inside a segment."""
    component, element, release, repetition, terminator = ":", "+", "?", None, "'"
    text = text.lstrip()
    una = None
    if text.startswith("UNA"):
        una = text[3:9]
        component, element, _, release, reserved, terminator = una
        release = None if release == " " else release
        repetition = None if reserved == " " else reserved
        text = text[9:]
    if terminator not in "\r\n":
        text = text.replace("\r", "").replace("\n", "")  # line breaks are no data (wrapped files)
    text = text.lstrip()
    syntax = re.match(r"UNB" + re.escape(element) + r"UNO[A-Z]" + re.escape(component) + r"(\d)", text)
    if not syntax or syntax.group(1) < "4":
        repetition = None  # position 5 of UNA is reserved before syntax version 4
    elif not una:
        repetition = "*"
    raws = split(text, terminator, release)
    rest = raws.pop()
    out = [segment(r.lstrip(), element, component, repetition, release) for r in raws]
    return out, bool(rest.strip())


def x12(text, notes):
    """The segments of an X12 file and whether it ends inside a segment. A padded ISA has its separators at the fixed
    positions 3, 82, 104 and 105. Some samples do not pad it: there the same characters are found by counting the 16
    element separators, and the file is named in the output."""
    out, at = [], 0
    text = text.lstrip()
    while at < len(text):
        if not text.startswith("ISA", at):
            raise SyntaxBroken("no ISA where an interchange has to start")
        element = text[at + 3:at + 4]
        fields = text[at:at + 200].split(element, 16) if element else []
        if len(fields) != 17 or len(fields[16]) < 2:
            raise SyntaxBroken("ISA has fewer than 16 elements")
        component, terminator = fields[16][0], fields[16][1]
        length = len(element.join(fields[:16])) + 3  # the element separator, ISA16, the terminator
        if [len(f) for f in fields[1:16]] != [2, 10, 2, 10, 2, 15, 2, 15, 6, 4, 1, 5, 9, 1, 1]:
            notes.append("kept although ISA is not of fixed width (separators found by counting)")
        isa11, version = fields[11], fields[12]
        repetition = isa11 if version >= "00402" and len(isa11) == 1 and isa11 not in "U " and not isa11.isalnum() else None
        out.append(("ISA", None))
        at += length
        while at < len(text):
            while at < len(text) and text[at] in "\r\n \t":
                at += 1
            if at >= len(text) or text.startswith("ISA", at):
                break
            end = text.find(terminator, at)
            if end < 0:
                return out, True
            raw = text[at:end]
            if terminator not in "\r\n":
                raw = raw.replace("\r", "").replace("\n", "")
            out.append(segment(raw, element, component, repetition, None))
            at = end + 1
            if out[-1][0] == "IEA":
                while at < len(text) and text[at] in "\r\n \t\x1a":
                    at += 1
                break
    return out, False


# --- files and messages ----------------------------------------------------------------------------------------------

def decode(data):
    if data.startswith(b"\xef\xbb\xbf"):
        data = data[3:]
    try:
        return data.decode("utf-8")
    except UnicodeDecodeError:
        return data.decode("latin-1")


def edi_files():
    found = []
    for folder, _, names in os.walk(os.path.join(ROOT, SOURCE)):
        for name in names:
            path = os.path.join(folder, name)
            with open(path, "rb") as f:
                text = decode(f.read()).lstrip()
            if text.startswith(("UNA", "UNB", "UNH", "ISA")):
                found.append((os.path.relpath(path, ROOT).replace(os.sep, "/"), text))
    return sorted(found)


def messages(segments, is_x12, cut):
    """Yield (document_index, segments, why it is left out or None)."""
    head, tail = ("ST", "SE") if is_x12 else ("UNH", "UNT")
    ends = {"GE", "IEA", "GS", "ISA"} if is_x12 else {"UNZ", "UNE", "UNG", "UNB"}
    index, current = 0, None
    for tag, elements in segments:
        if current is not None and (tag == head or tag in ends):
            yield index, current, "cut off: no %s before %s" % (tail, tag)
            index, current = index + 1, None
        if tag == head:
            current = [(tag, elements)]
        elif current is not None:
            current.append((tag, elements))
            if tag == tail:
                yield index, current, None
                index, current = index + 1, None
        elif tag not in ends:
            raise SyntaxBroken("%s outside a message" % tag)
    if current is not None:
        yield index, current, "cut off: the file ends before %s%s" % (tail, " (inside a segment)" if cut else "")


def message_type(segments, is_x12):
    elements = segments[0][1]
    at = 0 if is_x12 else 1
    return elements[at][0][0] if len(elements) > at else ""


def build():
    """(CSV text, counts, notes about what was left out or read leniently)."""
    out = io.StringIO()
    writer = csv.writer(out, lineterminator="\n")
    writer.writerow(["file", "document_index", "segment_index", "tag", "elements", "section", "line", "within"])
    files, count_messages, count_segments, notes = set(), 0, 0, []
    for path, text in edi_files():
        is_x12 = text.startswith("ISA")
        remarks = []
        try:
            segments, cut = x12(text, remarks) if is_x12 else edifact(text)
            found = list(messages(segments, is_x12, cut))
        except SyntaxBroken as error:
            notes.append("%s: whole file left out, %s" % (path, error))
            continue
        notes.extend("%s: %s" % (path, r) for r in remarks)
        if not found:
            notes.append("%s: no message" % path)
        elif cut and found[-1][2] is None:
            notes.append("%s: the trailer after the last message is cut off; the messages are kept" % path)
        for index, message, why in found:
            if why:
                notes.append("%s: document %d left out, %s" % (path, index, why))
                continue
            root = TABLES.get(("x12" if is_x12 else "edifact", message_type(message, is_x12)))
            for i, ((tag, elements), (section, line, within)) in enumerate(zip(message, positions(message, root))):
                writer.writerow([path, index, i, tag, json.dumps(elements, ensure_ascii=False, separators=(",", ":")),
                                 section, line, within])
            files.add(path)
            count_messages += 1
            count_segments += len(message)
    return out.getvalue(), (len(files), count_messages, count_segments), notes


def main(argv):
    if argv[1:] not in ([], ["--check"]):
        sys.exit(__doc__)
    text, counts, notes = build()
    for note in notes:
        print(note)
    print("%d files, %d messages, %d segments, %d bytes" % (counts + (len(text.encode("utf-8")),)))
    target = os.path.join(ROOT, TARGET)
    if argv[1:]:
        with open(target, encoding="utf-8", newline="") as f:
            if f.read() != text:
                sys.exit("%s is not current: run python3 codegen/golden_segments.py" % TARGET)
        print("%s is current" % TARGET)
    else:
        with open(target, "w", encoding="utf-8", newline="") as f:
            f.write(text)


if __name__ == "__main__":
    main(sys.argv)
