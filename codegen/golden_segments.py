#!/usr/bin/env python3
"""Independent oracle for the `segments` column (ADR 0012): every segment of every message of the committed EDIFACT and
X12 files, with its position. It is the expected side of test/sql/segments_golden.test.

Shares no code with erpl_edi. The tokeniser follows ISO 9735 (UNA service string, release character, the syntax 4
repetition separator) and ASC X12.6 (separators from the fixed positions of ISA, ISA11 as repetition separator from
00402). The position rules are those of ADR 0012. Standard library only.

The group tables below are written from the published directories, not from erpl_edi's C++ tables, which were written
separately:

    EDIFACT D.96A INVOIC  https://www.stylusstudio.com/edifact/D96A/INVOIC.htm
                          https://www.edifactory.de/edifact/directory/D96A/message/INVOIC
    EDIFACT D.96A ORDERS  https://www.stylusstudio.com/edifact/D96A/ORDERS.htm
                          https://www.edifactory.de/edifact/directory/D96A/message/ORDERS
    EDIFACT D.96A DESADV  https://www.stylusstudio.com/edifact/D96A/DESADV.htm
    EDIFACT D.01B INVOIC  https://www.stylusstudio.com/edifact/D01B/INVOIC.htm
                          https://www.edifactory.de/edifact/directory/D01B/message/INVOIC
    X12 004010            https://www.stedi.com/edi/x12-004010/810, /850, /855, /856, /830

One table per message type serves all versions (for INVOIC the union of D.96A and D.01B; X12 004010 for every X12
version). What files of other versions or older habits have on top is listed in `additions`.

Two CSVs, one row per segment of a message: file, document_index, segment_index, tag, elements (JSON: element ->
repetition -> component, empty positions ""), section, line, within. An empty field is NULL.

test/data/golden/segments.csv: everything under test/data/committed that starts with UNA, UNB, UNH or ISA. Messages that
are cut off, and files that break the syntax, are left out and printed. No message is left out for size. An ISA that is
not padded to its fixed width is kept and printed, because the separators are still unambiguous (edinet/x12.810a.edi is
such a file).

test/data/golden/segments_groups.csv: the hand-written messages in GROUP_FILES below, for the groups that the committed
sample files do not have. The script writes them to test/data/edi_edge/groups/ and fails if a group of a table does not
occur in them.

    python3 codegen/golden_segments.py            # write both CSVs and the files of test/data/edi_edge/groups
    python3 codegen/golden_segments.py --check    # fail if a committed file is not current
"""
import copy
import csv
import io
import json
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE = "test/data/committed"
TARGET = "test/data/golden/segments.csv"
GROUP_SOURCE = "test/data/edi_edge/groups"
GROUP_TARGET = "test/data/golden/segments_groups.csv"
QUALIFIER_LIMIT = 35


# --- group tables ----------------------------------------------------------------------------------------------------
#
# The directories as published (URLs in the docstring), repetition counts and M/C flags left out. A line "SGn: ..." or
# "loop X: ..." is a group, opened by its first segment; its groups are indented under it. Any other line lists segments
# of the group it is indented under. In EDIFACT the groups after UNS belong to UNS (the summary).

D96A_INVOIC = """
Root: UNH BGM DTM PAI ALI IMD FTX
SG1: RFF DTM
SG2: NAD LOC FII
  SG3: RFF DTM
  SG4: DOC DTM
  SG5: CTA COM
SG6: TAX MOA LOC
SG7: CUX DTM
SG8: PAT DTM PCD MOA PAI FII
SG9: TDT
  SG10: LOC DTM
  SG11: RFF DTM
SG12: TOD LOC
SG13: PAC MEA
  SG14: PCI RFF DTM GIN
SG15: ALC ALI
  SG16: RFF DTM
  SG17: QTY RNG
  SG18: PCD RNG
  SG19: MOA RNG
  SG20: RTE RNG
  SG21: TAX MOA
SG22: RCS RFF DTM FTX
SG23: AJT FTX
SG24: INP FTX
SG25: LIN PIA IMD MEA QTY PCD ALI DTM GIN GIR QVR EQD FTX
  SG26: MOA CUX
  SG27: PAT DTM PCD MOA
  SG28: PRI APR RNG DTM
  SG29: RFF DTM
  SG30: PAC MEA
    SG31: PCI RFF DTM GIN
  SG32: LOC QTY DTM
  SG33: TAX MOA LOC
  SG34: NAD LOC
    SG35: RFF DTM
    SG36: DOC DTM
    SG37: CTA COM
  SG38: ALC ALI DTM
    SG39: QTY RNG
    SG40: PCD RNG
    SG41: MOA RNG
    SG42: RTE RNG
    SG43: TAX MOA
  SG44: TDT
    SG45: LOC DTM
  SG46: TOD LOC
  SG47: RCS RFF DTM FTX
UNS CNT
SG48: MOA
  SG49: RFF DTM
SG50: TAX MOA
SG51: ALC ALI MOA
"""

D01B_INVOIC = """
Root: UNH BGM DTM PAI ALI IMD FTX LOC GIS DGS GIR
SG1: RFF DTM GIR LOC MEA QTY FTX MOA RTE
SG2: NAD LOC FII MOA
  SG3: RFF DTM
  SG4: DOC DTM
  SG5: CTA COM
SG6: TAX MOA LOC
SG7: CUX DTM
SG8: PAT DTM PCD MOA PAI FII
SG9: TDT TSR
  SG10: LOC DTM
  SG11: RFF DTM
SG12: TOD LOC
SG13: EQD SEL
SG14: PAC MEA EQD
  SG15: PCI RFF DTM GIN
SG16: ALC ALI FTX
  SG17: RFF DTM
  SG18: QTY RNG
  SG19: PCD RNG
  SG20: MOA RNG CUX DTM
  SG21: RTE RNG
  SG22: TAX MOA
SG23: RCS RFF DTM FTX
SG24: AJT FTX
SG25: INP FTX
SG26: LIN PIA PGI IMD MEA QTY PCD ALI DTM GIN GIR QVR EQD FTX DGS
  SG27: MOA CUX
  SG28: PAT DTM PCD MOA
  SG29: PRI CUX APR RNG DTM
  SG30: RFF DTM
  SG31: PAC MEA EQD
    SG32: PCI RFF DTM GIN
  SG33: LOC QTY DTM
  SG34: TAX MOA LOC
  SG35: NAD LOC FII
    SG36: RFF DTM
    SG37: DOC DTM
    SG38: CTA COM
  SG39: ALC ALI DTM FTX
    SG40: QTY RNG
    SG41: PCD RNG
    SG42: MOA RNG CUX DTM
    SG43: RTE RNG
    SG44: TAX MOA
  SG45: TDT
    SG46: LOC DTM
  SG47: TOD LOC
  SG48: RCS RFF DTM FTX
  SG49: GIS RFF DTM GIR LOC MEA QTY FTX MOA
UNS CNT
SG50: MOA
  SG51: RFF DTM
SG52: TAX MOA
SG53: ALC ALI MOA FTX
"""

D96A_ORDERS = """
Root: UNH BGM DTM PAI ALI IMD FTX
SG1: RFF DTM
SG2: NAD LOC FII
  SG3: RFF DTM
  SG4: DOC DTM
  SG5: CTA COM
SG6: TAX MOA LOC
SG7: CUX PCD DTM
SG8: PAT DTM PCD MOA
SG9: TDT
  SG10: LOC DTM
SG11: TOD LOC
SG12: PAC MEA
  SG13: PCI RFF DTM GIN
SG14: EQD HAN MEA FTX
SG15: SCC FTX RFF DTM
  SG16: QTY DTM
SG17: APR DTM RNG
SG18: ALC ALI DTM
  SG19: QTY RNG
  SG20: PCD RNG
  SG21: MOA RNG
  SG22: RTE RNG
  SG23: TAX MOA
SG24: RCS RFF DTM FTX
SG25: LIN PIA IMD MEA QTY PCD ALI DTM MOA GIN GIR QVR DOC PAI FTX
  SG26: CCI CAV MEA
  SG27: PAT DTM PCD MOA
  SG28: PRI CUX APR RNG DTM
  SG29: RFF DTM
  SG30: PAC MEA QTY DTM
    SG31: RFF DTM
    SG32: PCI RFF DTM GIN
  SG33: LOC QTY DTM
  SG34: TAX MOA LOC
  SG35: NAD LOC
    SG36: RFF DTM
    SG37: DOC DTM
    SG38: CTA COM
  SG39: ALC ALI DTM
    SG40: QTY RNG
    SG41: PCD RNG
    SG42: MOA RNG
    SG43: RTE RNG
    SG44: TAX MOA
  SG45: TDT
    SG46: LOC DTM
  SG47: TOD LOC
  SG48: EQD HAN MEA FTX
  SG49: SCC FTX RFF DTM
    SG50: QTY DTM
  SG51: RCS RFF DTM FTX
  SG52: STG
    SG53: QTY MOA
UNS MOA CNT
SG54: ALC ALI MOA
"""

D96A_DESADV = """
Root: UNH BGM DTM ALI MEA MOA
SG1: RFF DTM
SG2: NAD LOC
  SG3: RFF DTM
  SG4: CTA COM
SG5: TOD LOC FTX
SG6: TDT PCD
  SG7: LOC DTM
SG8: EQD MEA SEL EQA
  SG9: HAN FTX
SG10: CPS FTX
  SG11: PAC MEA QTY
    SG12: HAN FTX
    SG13: PCI RFF DTM GIR
      SG14: GIN DLM
  SG15: LIN PIA IMD MEA QTY ALI GIN GIR DLM DTM FTX MOA
    SG16: RFF DTM
    SG17: DGS QTY FTX
    SG18: LOC NAD DTM QTY
    SG19: SGP QTY
    SG20: PCI DTM MEA QTY
      SG21: GIN DLM
      SG22: HAN FTX GIN
    SG23: QVR DTM
Root: CNT
"""

X12_810 = """
  ST BIG NTE CUR REF YNQ PER
  loop N1: N1 N2 N3 N4 REF PER DMG
  ITD DTM FOB PID MEA PWK PKG L7 BAL INC PAM
  loop LM: LM LQ
  loop N9: N9 MSG
  loop V1: V1 R4 DTM
  loop FA1: FA1 FA2
  loop IT1: IT1 CRC QTY CUR IT3 TXI CTP PAM MEA
    loop PID: PID MEA
    PWK PKG PO4 ITD REF YNQ PER SDQ DTM CAD L7 SR
    loop SAC: SAC TXI
    loop SLN: SLN DTM REF PID SAC TC2 TXI
    loop N1: N1 N2 N3 N4 REF PER DMG
    loop LM: LM LQ
    loop V1: V1 R4 DTM
    loop FA1: FA1 FA2
  TDS TXI CAD AMT
  loop SAC: SAC TXI
  loop ISS: ISS PID
  CTT SE
"""

# The summary "loop CTT: CTT AMT" of 850 and 855 is written as segments of the root: ADR 0012 has no CTT group.
X12_850 = """
  ST BEG CUR REF PER TAX FOB CTP PAM CSH TC2
  loop SAC: SAC CUR
  ITD DIS INC DTM LDT LIN SI PID MEA PWK PKG TD1 TD5 TD3 TD4 MAN PCT CTB TXI
  loop AMT: AMT REF DTM PCT
    loop FA1: FA1 FA2
  loop N9: N9 DTM MSG
  loop N1: N1 N2 N3 N4 NX2 REF PER SI FOB TD1 TD5 TD3 TD4 PKG
  loop LM: LM LQ
  loop SPI: SPI REF DTM MSG
    loop N1: N1 N2 N3 N4 REF G61 MSG
    loop CB1: CB1 REF DTM LDT MSG
  loop ADV: ADV DTM MTX
  loop PO1: PO1 LIN SI CUR CN1 PO3
    loop CTP: CTP CUR
    PAM MEA
    loop PID: PID MEA
    PWK PO4 REF PER
    loop SAC: SAC CUR CTP
    IT8 CSH ITD DIS INC TAX FOB SDQ IT3 DTM TC2 TD1 TD5 TD3 TD4 PCT MAN MSG SPI TXI CTB
    loop QTY: QTY SI
    loop SCH: SCH TD1 TD5 TD3 TD4 REF
    loop PKG: PKG MEA
    LS
    loop LDT: LDT QTY MSG REF
      loop LM: LM LQ
    LE
    loop N9: N9 DTM MEA MSG
    loop N1: N1 N2 N3 N4 QTY NX2 REF PER SI DTM FOB SCH TD1 TD5 TD3 TD4 PKG
      loop LDT: LDT MAN QTY MSG REF
    loop SLN: SLN MSG SI PID PO3 TC2 ADV DTM CTP PAM PO4 TAX
      loop N9: N9 DTM MSG
      loop SAC: SAC CUR CTP
      loop QTY: QTY SI
      loop N1: N1 N2 N3 N4 NX2 REF PER SI
    loop AMT: AMT REF PCT
    loop LM: LM LQ
  CTT AMT
  SE
"""

X12_855 = """
  ST BAK CUR REF PER TAX FOB CTP PAM CSH
  loop SAC: SAC CUR
  ITD DIS INC DTM LDT LIN SI PID MEA PWK PKG TD1 TD5 TD3 TD4 MAN TXI CTB
  loop N9: N9 DTM MSG
  loop N1: N1 N2 N3 N4 NX2 REF PER SI FOB TD1 TD5 TD3 TD4 PKG MSG
  loop ADV: ADV DTM MTX
  loop PO1: PO1 LIN SI CUR PO3 CTP PAM MEA
    loop PID: PID MEA
    PWK PO4 REF PER
    loop SAC: SAC CUR
    IT8 CSH ITD DIS INC TAX FOB SDQ DTM LDT TD1 TD5 TD3 TD4
    loop ACK: ACK DTM
    MAN AMT CTB TXI
    loop QTY: QTY SI
    loop PKG: PKG MEA
    loop SCH: SCH TD1 TD5 TD3 TD4 REF
    loop N9: N9 DTM MSG
    loop N1: N1 N2 N3 N4 NX2 REF PER SI DTM FOB SCH TD1 TD5 TD3 TD4 QTY PKG
    loop SLN: SLN MSG SI PID PO3 CTP PAM ACK
      loop SAC: SAC CUR
      DTM PO4 TAX ADV
      loop QTY: QTY SI
      loop N9: N9 DTM MSG
      loop N1: N1 N2 N3 N4 NX2 REF PER SI
  CTT AMT
  SE
"""

X12_856 = """
  ST BSN DTM
  loop HL: HL LIN SN1 SLN PRF PO4 PID MEA PWK PKG TD1 TD5 TD3 TD4 TSD REF PER
    loop LH1: LH1 LH2 LH3 LFH LEP LH4 LHT LHR PER LHE
    loop CLD: CLD REF DTP
    MAN DTM FOB PAL
    loop N1: N1 N2 N3 N4 REF PER FOB
    SDQ ETD CUR
    loop SAC: SAC CUR
    GF YNQ
    loop LM: LM LQ
    loop V1: V1 R4 DTM
  CTT SE
"""

X12_830 = """
  ST BFR XPO CUR REF PER TAX FOB CTP SAC CSH ITD DTM PID MEA PWK PKG TD1 TD5 TD3 TD4 MAN
  loop N1: N1 N2 N3 N4 REF PER FOB
  loop LM: LM LQ
  loop LIN: LIN UIT DTM CUR PO3 CTP PID MEA PWK PKG PO4 PRS REF PER SAC ITD TAX FOB LDT QTY ATH TD1 TD5 TD3 TD4 MAN DD
    loop SLN: SLN PID NM1
    loop N1: N1 N2 N3 N4 REF PER FOB
    loop LM: LM LQ
    loop FST: FST QTY SDQ
      loop LM: LM LQ
    loop SDP: SDP FST
    loop SHP: SHP REF
  CTT SE
"""


# A group is [segments of the group, {trigger: child group}].

def g(members="", **loops):
    return [set(members.split()), loops]


def tree(text):
    """The group tree of a directory as written above."""
    root = g()
    stack = [(-2, root)]
    for line in text.splitlines():
        body = line.strip()
        if not body:
            continue
        indent = len(line) - len(line.lstrip())
        while stack[-1][0] >= indent:
            stack.pop()
        header = re.match(r"(?:SG\d+|loop \w+|Root): (.*)$", body)
        tags = (header.group(1) if header else body).split()
        if body.startswith("Root:"):
            del stack[1:]
            root[0].update(tags)
        elif header:
            stack[-1][1][1][tags[0]] = group = g(" ".join(tags[1:]))
            stack.append((indent, group))
        elif tags[0] == "UNS":
            root[1]["UNS"] = group = g(" ".join(tags[1:]))
            stack.append((-1, group))  # above the groups that follow, which are not indented
        else:
            stack[-1][1][0].update(tags)
    return root


def union(a, b):
    a[0] |= b[0]
    for trigger, group in b[1].items():
        if trigger in a[1]:
            union(a[1][trigger], group)
        else:
            a[1][trigger] = copy.deepcopy(group)
    return a


def at(root, path):
    for trigger in path.split("/") if path else []:
        root = root[1][trigger]
    return root


def add(root, path, segments):
    at(root, path)[0].update(segments.split())


def every(root, trigger):
    """Every group with this trigger, at any depth."""
    for name, group in root[1].items():
        if name == trigger:
            yield group
        yield from every(group, trigger)


def only_loops(group):
    """A tag that opens a group at a level is that group there, not also a member."""
    group[0] -= set(group[1])
    for child in group[1].values():
        only_loops(child)
    return group


def additions(tables):
    """What files of other versions and older habits have on top of the directories (the complete list)."""
    invoic = tables[("edifact", "INVOIC")]
    add(invoic, "", "CNT")
    invoic[1]["MOA"] = g()  # messages without UNS
    add(invoic, "ALC", "DTM")
    add(invoic, "LIN", "DLM")
    at(invoic, "LIN/ALC")[1]["RFF"] = g("DTM")  # the agreement of a line's discount
    add(invoic, "UNS/MOA", "CUX DTM")
    add(invoic, "UNS/TAX", "LOC")  # as in the header's TAX group
    invoic[1]["UNS"][1]["ALC"] = copy.deepcopy(invoic[1]["ALC"])

    orders = tables[("edifact", "ORDERS")]
    add(orders, "", "CNT")
    add(orders, "LIN/NAD", "FII")
    add(orders, "LIN", "DGS")
    add(orders, "UNS", "CUX DTM")  # after a summary MOA
    for alc in list(every(orders, "ALC")):
        alc[0].add("FTX")
        if "MOA" in alc[1]:
            alc[1]["MOA"][0].update(("CUX", "DTM"))

    desadv = tables[("edifact", "DESADV")]
    add(desadv, "", "FTX LOC UNS")
    add(desadv, "NAD", "FII")
    at(desadv, "NAD")[1]["DOC"] = g("DTM")
    add(desadv, "TDT", "DTM RFF")
    add(desadv, "CPS/PAC", "DTM RFF GIN")
    at(desadv, "CPS/LIN")[1]["NAD"] = g("LOC FII", RFF=g("DTM"), DOC=g("DTM"), CTA=g("COM"))
    desadv[1]["LIN"] = copy.deepcopy(at(desadv, "CPS/LIN"))  # a line without a CPS

    add(tables[("x12", "810")], "IT1", "IT8 NTE")
    add(tables[("x12", "850")], "", "NTE")
    add(tables[("x12", "850")], "PO1", "NTE")
    add(tables[("x12", "855")], "", "NTE AMT TC2")
    add(tables[("x12", "855")], "PO1", "NTE TC2 MSG")
    add(tables[("x12", "856")], "HL", "TMD ITA LDT")
    add(tables[("x12", "830")], "", "NTE")
    add(tables[("x12", "830")], "LIN/FST", "DTM JIT")
    add(tables[("x12", "830")], "LIN/SHP", "DTM")
    for key in (("x12", "850"), ("x12", "855"), ("x12", "856"), ("x12", "830")):
        for n1 in every(tables[key], "N1"):
            n1[0].add("DMG")


# (syntax, message type) -> root group
TABLES = {
    ("edifact", "INVOIC"): union(tree(D96A_INVOIC), tree(D01B_INVOIC)),
    ("edifact", "ORDERS"): tree(D96A_ORDERS),
    ("edifact", "DESADV"): tree(D96A_DESADV),
    ("x12", "810"): tree(X12_810),
    ("x12", "850"): tree(X12_850),
    ("x12", "855"): tree(X12_855),
    ("x12", "856"): tree(X12_856),
    ("x12", "830"): tree(X12_830),
}
additions(TABLES)
for _table in TABLES.values():
    only_loops(_table)
# Tags that a message has before its lines only. In a line, a CPS or after UNS that does not know them they are out of place: no
# group ends, and they are not placed.
BEFORE_LINES = {id(TABLES[("edifact", "INVOIC")]): {"AJT", "INP", "EQD", "GIR"},
                id(TABLES[("edifact", "ORDERS")]): {"CUX", "APR", "RFF"},
                id(TABLES[("edifact", "DESADV")]): {"EQD", "MOA"},
                id(TABLES[("x12", "810")]): {"FOB", "BAL", "INC", "N9"},
                id(TABLES[("x12", "830")]): {"XPO", "CSH", "NTE"}}
LINE_TRIGGERS = {"LIN", "IT1", "PO1"}
DETAIL_TRIGGERS = {"HL", "CPS"}
SUMMARY_TAGS = {"UNS", "TDS", "CTT", "CNT"}


# --- positions -------------------------------------------------------------------------------------------------------

def qualifier(elements):
    return elements[0][0][0] if elements else ""


def positions(segments, root, opened=None):
    """[(section, line, within)] for the segments [(tag, elements)] of one message. The paths of the groups that were
    opened are added to the set `opened`."""
    if root is None:
        return [(None, None, None)] * len(segments)
    # a stack entry: (group, line number or None, path of within labels, inside a detail group, tags of the open loops)
    stack = [(root, None, (), False, ())]
    lines = 0
    placed = []
    for tag, elements in segments:
        if tag in ("UNH", "UNT", "ST", "SE"):
            placed.append(None)
            continue
        within = None
        # from the innermost open group outwards; at each group its members come before its loops
        for depth in range(len(stack) - 1, -1, -1):
            members, loops = stack[depth][0]
            if depth == 0 and tag in BEFORE_LINES.get(id(root), ()) and len(stack) > 1 and stack[1][4][0] in LINE_TRIGGERS | {"CPS", "UNS"}:
                break
            if tag in members:
                del stack[depth + 1:]
                within = stack[-1][2]
                break
            if tag in loops:
                del stack[depth + 1:]
                _, line, path, detail, tags = stack[depth]
                within = path  # the trigger hangs from its parent's path
                if tag in LINE_TRIGGERS:
                    lines += 1
                    line, detail = lines, True
                elif tag != "UNS":
                    q = qualifier(elements)[:QUALIFIER_LIMIT]
                    path = path + (tag + "+" + q if q else tag,)
                    detail = detail or tag in DETAIL_TRIGGERS
                stack.append((loops[tag], line, path, detail, tags + (tag,)))
                if opened is not None:
                    opened.add(tags + (tag,))
                break
        # within is still None if no open group knows the tag: it is not placed, and every group stays open
        _, line, _, detail, _ = stack[-1]
        placed.append((line, "?" if within is None else "/".join(within) or None, detail))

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


# --- hand-written messages --------------------------------------------------------------------------------------------
#
# Every group of every table occurs at least once. One segment per line, without its terminator; the envelope and the
# segment counts are added. ZZZ (EDIFACT) and XQ (X12) are in no table: one stands in the header and one on a line.
# Labels occur twice on purpose (two NAD+DP, the first without the RFF).

INVOIC_WITH_UNS = """
BGM+380+GRP-INV-1+9
DTM+137:20260110:102
PAI+::42
ALI+DE
IMD+F++:::Pumps
FTX+AAI+++Thank you
LOC+7+DEHAM
GIS+1
DGS+AAA
GIR+1+SER-H:BN
ZZZ+HDR
RFF+ON:ORDER-H1
DTM+171:20260102:102
GIR+1+SER-R:BN
LOC+7+DEBRE
MEA+AAE+AAB+KGM:5
QTY+1:1
FTX+AAI+++under the reference
MOA+9:1
RTE+1:1
RFF+ON:ORDER-H2
NAD+BY+4000000000001::9
LOC+11+DOCK1
FII+PB+DE02120300000000202051
MOA+9:2
RFF+VA:DE123456789
DTM+171:20260103:102
DOC+380+DOC-7
DTM+137:20260103:102
CTA+IC+:Jane Doe
COM+jane@example.com:EM
NAD+DP+4000000000002::9
NAD+DP+4000000000003::9
RFF+ADE:DP-REF
TAX+7+VAT+++:::19+S
MOA+124:19
LOC+19+DE
TAX+7+VAT+++:::7+S
MOA+124:7
CUX+2:EUR:4
DTM+134:20260110:102
PAT+3
DTM+13:20260210:102
PCD+12:2
MOA+52:2
PAI+::42
FII+RB+DE89370400440532013000
TDT+20+VOYAGE1+30
TSR+17
LOC+7+DEHAM
DTM+35:20260115:102
RFF+CN:CN-1
DTM+171:20260112:102
TOD+3++DAP
LOC+1+HAMBURG
EQD+CN+CONT1
SEL+SEAL1
PAC+1++CT
MEA+PD+AAB+KGM:12
EQD+CN+CONT2
PCI+33E
RFF+ON:PKGORDER
DTM+171:20260104:102
GIN+BJ+003123456789000012
ALC+C++++FC
ALI+DE
FTX+AAI+++freight
DTM+263:20260110:102
RFF+CT:CONTRACT-1
DTM+171:20251201:102
QTY+1:1
RNG+4+PCE:1:10
PCD+3:2
RNG+4+PCE:1:10
MOA+23:10
RNG+4+EUR:1:10
CUX+2:EUR:4
DTM+134:20260110:102
RTE+1:2
RNG+4+PCE:1:10
TAX+7+VAT+++:::19+S
MOA+124:1.9
RCS+15
RFF+ON:RCS-ORDER
DTM+171:20260105:102
FTX+AAI+++requirement
AJT+1
FTX+AAI+++adjustment
INP+1
FTX+AAI+++instruction
LIN+1++4000862141404:EN
PIA+1+ART-1:SA
PGI+14
IMD+F++:::Pump
MEA+AAE+AAB+KGM:3
QTY+47:1:PCE
PCD+1:2
ALI+DE
DTM+35:20260115:102
GIN+BN+BATCH1
GIR+1+SER-1:BN
QVR+1:21
EQD+CN+CONT3
FTX+AAI+++line text
DGS+AAA
DLM+1
ZZZ+LINE
MOA+203:100
CUX+2:EUR:4
RFF+ON:LINEPO:7
DTM+171:20260106:102
PAT+3
DTM+13:20260210:102
PCD+12:2
MOA+52:2
PRI+AAA:100
CUX+2:EUR:4
APR+WS
RNG+4+PCE:1:10
DTM+157:20260101:102
PAC+2
MEA+PD+AAB+KGM:3
EQD+CN+CONT4
PCI+30
RFF+DQ:PKGDN
DTM+171:20260107:102
GIN+BJ+003123456789000029
LOC+27+DE
QTY+11:1
DTM+2:20260115:102
TAX+7+VAT+++:::19+S
MOA+124:19
LOC+19+DE
NAD+DP+4000000000004::9
LOC+11+DOCK2
FII+PB+DE02120300000000202051
RFF+ADE:LINE-DP
DTM+171:20260108:102
DOC+380+DOC-8
DTM+137:20260108:102
CTA+IC+:John Roe
COM+john@example.com:EM
ALC+A++++DI
ALI+DE
DTM+263:20260110:102
FTX+AAI+++discount
RFF+CT:LINE-CONTRACT
DTM+171:20251202:102
QTY+1:1
RNG+4+PCE:1:10
PCD+1:2
RNG+4+PCE:1:10
MOA+204:2
RNG+4+EUR:1:10
CUX+2:EUR:4
DTM+134:20260110:102
RTE+1:2
RNG+4+PCE:1:10
TAX+7+VAT+++:::19+S
MOA+124:0.38
TDT+20+VOYAGE2+30
LOC+7+DEHAM
DTM+35:20260116:102
TOD+3++DAP
LOC+1+HAMBURG
RCS+15
RFF+ON:RCS-LINE
DTM+171:20260105:102
FTX+AAI+++line requirement
GIS+2
RFF+ON:GIS-ORDER
DTM+171:20260109:102
GIR+1+SER-G:BN
LOC+27+DE
MEA+AAE+AAB+KGM:1
QTY+1:1
FTX+AAI+++processing
MOA+203:1
LIN+2++4000862141411:EN
QTY+47:2:PCE
AJT+2
MOA+203:50
UNS+S
CNT+2:2
MOA+77:178.5
CUX+2:EUR:4
DTM+13:20260210:102
RFF+ON:SUMMARY-ORDER
DTM+171:20260110:102
EQD+CN+CONT9
TAX+7+VAT+++:::19+S
LOC+19+DE
MOA+124:28.5
ALC+C++++FC
ALI+DE
MOA+23:10
RNG+4+EUR:1:10
CUX+2:EUR:4
DTM+134:20260110:102
FTX+AAI+++total charges
DTM+263:20260110:102
RFF+CT:CONTRACT-1
DTM+171:20251201:102
QTY+1:1
PCD+3:2
RTE+1:2
TAX+7+VAT+++:::19+S
MOA+124:1.9
"""

INVOIC_WITHOUT_UNS = """
BGM+380+GRP-INV-2+9
DTM+137:20260111:102
NAD+SU+4000000000005::9
LIN+1++4000862141404:EN
QTY+47:1:PCE
MOA+203:100
CNT+2:1
MOA+77:119
"""

ORDERS_WITH_UNS = """
BGM+220+GRP-ORD-1+9
DTM+137:20260101:102
PAI+::42
ALI+DE
IMD+F++:::Pumps
FTX+AAI+++please confirm
ZZZ+HDR
RFF+CT:CONTRACT-2
DTM+171:20251201:102
NAD+SU+4000000000001::9
LOC+11+DOCK1
FII+PB+DE02120300000000202051
RFF+VA:DE111111111
DTM+171:20260101:102
DOC+220+DOC-1
DTM+137:20260101:102
CTA+PD+:Jane Doe
COM+jane@example.com:EM
NAD+BY+4000000000002::9
RFF+VA:DE222222222
NAD+DP+4000000000003::9
NAD+DP+4000000000004::9
RFF+ADE:DP-REF
TAX+7+VAT+++:::19+S
MOA+124:19
LOC+19+DE
CUX+2:EUR:9
PCD+1:2
DTM+134:20260101:102
PAT+3
DTM+13:20260201:102
PCD+12:2
MOA+52:2
TDT+20++30
LOC+7+DEHAM
DTM+133:20260501:102
TOD+3++DAP
LOC+1+HAMBURG
PAC+1++CT
MEA+PD+AAB+KGM:12
PCI+30
RFF+AAS:SHIP-1
DTM+171:20260101:102
GIN+BJ+003123456789000012
EQD+CN+CONT1
HAN+1
MEA+AAE+AAB+KGM:1
FTX+AAI+++equipment
SCC+1
FTX+AAI+++header schedule
RFF+ON:SCC-ORDER
QTY+113:100:PCE
DTM+2:20260510:102
APR+WS
DTM+157:20260101:102
RNG+4+PCE:1:10
ALC+C++++FC
ALI+DE
DTM+263:20260101:102
FTX+AAI+++freight
QTY+1:1
RNG+4+PCE:1:10
PCD+3:2
RNG+4+PCE:1:10
MOA+23:10
RNG+4+EUR:1:10
CUX+2:EUR:9
DTM+134:20260101:102
RTE+1:2
RNG+4+PCE:1:10
TAX+7+VAT+++:::19+S
MOA+124:1.9
RCS+15
RFF+CT:RCS-1
DTM+171:20260101:102
FTX+AAI+++requirement
LIN+1++4000862141404:EN
PIA+1+ART-1:SA
IMD+F++:::Pump
MEA+AAE+AAB+KGM:3
QTY+21:100:PCE
PCD+1:2
ALI+DE
DTM+2:20260510:102
MOA+203:500
GIN+BN+BATCH1
GIR+1+SER-1:BN
QVR+1:21
DOC+220+DOC-2
PAI+::42
FTX+AAI+++line text
DGS+AAA
ZZZ+LINE
CCI+1
CAV+A1
MEA+AAE+AAB+KGM:1
PAT+3
DTM+13:20260201:102
PCD+12:2
MOA+52:2
PRI+AAA:5
CUX+2:EUR:9
APR+WS
RNG+4+PCE:1:10
DTM+157:20260101:102
RFF+ON:LINEPO:7
DTM+171:20260106:102
PAC+2
MEA+PD+AAB+KGM:3
QTY+52:50
DTM+36:20261231:102
RFF+AAS:PAC-REF
DTM+171:20260107:102
PCI+30
RFF+DQ:PKGDN
DTM+171:20260107:102
GIN+BJ+003123456789000029
LOC+7+DEHAM
QTY+11:100
DTM+2:20260510:102
TAX+7+VAT+++:::19+S
MOA+124:95
LOC+19+DE
NAD+DP+4000000000005::9
LOC+11+DOCK2
FII+PB+DE02120300000000202051
RFF+ADE:LINE-DP
DTM+171:20260108:102
DOC+220+DOC-3
DTM+137:20260108:102
CTA+PD+:John Roe
COM+john@example.com:EM
ALC+A++++DI
ALI+DE
DTM+263:20260101:102
FTX+AAI+++discount
QTY+1:1
RNG+4+PCE:1:10
PCD+1:2
RNG+4+PCE:1:10
MOA+204:2
RNG+4+EUR:1:10
CUX+2:EUR:9
DTM+134:20260101:102
RTE+1:2
RNG+4+PCE:1:10
TAX+7+VAT+++:::19+S
MOA+124:0.38
TDT+20++30
LOC+7+DEHAM
DTM+133:20260502:102
TOD+3++DAP
LOC+1+HAMBURG
EQD+CN+CONT2
HAN+1
MEA+AAE+AAB+KGM:1
FTX+AAI+++line equipment
SCC+1
FTX+AAI+++first delivery
RFF+ON:CALL-1
QTY+113:60:PCE
DTM+2:20260510:102
SCC+1
QTY+113:40:PCE
DTM+2:20260601:102
RCS+15
RFF+CT:RCS-2
DTM+171:20260101:102
FTX+AAI+++line requirement
STG+1
QTY+21:1
MOA+203:5
LIN+2++4000862141411:EN
QTY+21:5:PCE
UNS+S
MOA+86:525
CNT+2:2
ALC+C++++FC
ALI+DE
MOA+23:10
"""

ORDERS_WITHOUT_UNS = """
BGM+220+GRP-ORD-2+9
DTM+137:20260102:102
LIN+1++4000862141404:EN
QTY+21:1:PCE
CNT+2:1
"""

_DESADV_LINE_GROUPS = """
RFF+ON:LINEPO:1
DTM+171:20260106:102
DGS+AAA
QTY+12:1
FTX+AAI+++dangerous goods
LOC+7+DEHAM
NAD+CN+4000000000009::9
DTM+2:20260510:102
QTY+12:1
SGP+CONT1
QTY+12:1
PCI+17
DTM+36:20261231:102
MEA+PD+AAB+KGM:1
QTY+12:1
GIN+BN+BATCH2
DLM+1
HAN+1
FTX+AAI+++keep dry
GIN+BN+BATCH3
QVR+12:21
DTM+2:20260520:102
NAD+DP+4000000000006::9
LOC+11+DOCK3
FII+PB+DE02120300000000202051
RFF+ADE:LINE-DP
DTM+171:20260108:102
DOC+351+DOC-4
DTM+137:20260108:102
CTA+DL+:John Roe
COM+john@example.com:EM
"""

DESADV_WITH_CPS = """
BGM+351+GRP-DES-1+9
DTM+137:20260101:102
ALI+DE
MEA+AAE+AAB+KGM:100
MOA+44:1000
FTX+AAI+++header text
LOC+7+DEHAM
ZZZ+HDR
RFF+ON:ORDER-H1
DTM+171:20251201:102
NAD+SU+4000000000001::9
LOC+11+DOCK1
FII+PB+DE02120300000000202051
RFF+VA:DE111111111
DTM+171:20260101:102
CTA+DL+:Jane Doe
COM+jane@example.com:EM
DOC+351+DOC-1
DTM+137:20260101:102
NAD+DP+4000000000003::9
NAD+DP+4000000000004::9
RFF+ADE:DP-REF
TOD+3++DAP
LOC+1+HAMBURG
FTX+AAI+++delivery terms
TDT+20+TRK-1+3
PCD+1:2
DTM+133:20260501:102
RFF+CN:CN-1
LOC+9+DEHAM
DTM+133:20260501:102
EQD+CN+CONT1
MEA+AAE+AAB+KGM:100
SEL+SEAL1
EQA+CN
HAN+1
FTX+AAI+++handle with care
CPS+1
FTX+AAI+++level one
PAC+3++201
MEA+PD+AAB+KGM:12
QTY+52:4
DTM+36:20261231:102
RFF+AAS:PAC-REF
GIN+BJ+003123456789000012
HAN+1
FTX+AAI+++upright
PCI+33E
RFF+ON:PKGORDER
DTM+171:20260104:102
GIR+1+SER-P:BN
GIN+BJ+003123456789000029
DLM+1
LIN+1++4000862141404:EN
PIA+1+ART-1:SA
IMD+F++:::Pump
MEA+AAE+AAB+KGM:3
QTY+12:1
ALI+DE
GIN+BN+BATCH1
GIR+1+SER-1:BN
DLM+1
DTM+36:20261231:102
FTX+AAI+++line text
MOA+203:100
ZZZ+LINE
""" + _DESADV_LINE_GROUPS + """
LIN+2++4000862141411:EN
QTY+12:2
UNS+S
CNT+2:2
"""

DESADV_WITHOUT_CPS = """
BGM+351+GRP-DES-2+9
DTM+137:20260102:102
LIN+1++4000862141404:EN
QTY+12:1
""" + _DESADV_LINE_GROUPS + """
CNT+2:1
"""

X12_INVOICE = """
BIG*20260101*GRP-810*20251201*PO-1
NTE*GEN*header note
CUR*BY*USD
REF*VR*VENDOR-1
YNQ*Q1*Y
PER*BD*Jane Doe
XQ*HDR
N1*BT*Buyer
N2*Buyer Two
N3*1 Main Street
N4*Springfield*IL*62701
REF*VR*N1-REF
PER*BD*John Roe
DMG*D8*19800101
N1*ST*Dock one
N1*ST*Dock two
REF*DP*7
ITD*01*3*2**10**30
DTM*011*20260102
FOB*PP
PID*F****Pumps
MEA*PD*WT*10*LB
PWK*OZ*EL
PKG*F
L7*1
BAL*M*YB*10
INC*01
PAM*5*1
LM*DF
LQ*ZZ*LM-1
N9*L1*NOTES
MSG*header message
V1*VESSEL1
R4*L*UN*USNYC
DTM*369*20260103
FA1*GT
FA2*18*ACC1
IT1*1*2*EA*10**BP*ART-1
CRC*G1*Y
QTY*D1*2
CUR*BY*USD
IT3*1*EA
TXI*ST*1.5
CTP**RES*10
PAM*1*5
MEA*PD*WT*5*LB
IT8*1
XQ*LINE
PID*F****Pump
MEA*PD*WT*5*LB
PWK*OZ*EL
PKG*F
PO4*1
ITD*01*3*2**10**30
REF*PO*LINE-PO
YNQ*Q2*Y
PER*BD*Line Contact
SDQ*EA*92*DC1*2
DTM*002*20260105
CAD*****FREEFORM
L7*1
SR*1
SAC*C*D240***500
TXI*ST*0.5
SLN*1**I*1*EA
DTM*011*20260106
REF*LI*SUB-1
PID*F****Part
SAC*A*C310***100
TC2*1*ZZ
TXI*ST*0.1
N1*ST*Line dock
N2*Dock Two
N3*2 Main Street
N4*Springfield*IL*62701
REF*DP*8
PER*BD*Dock Contact
DMG*D8*19800101
LM*DF
LQ*ZZ*LM-2
V1*VESSEL2
R4*L*UN*USBOS
DTM*369*20260107
FA1*GT
FA2*18*ACC2
IT1*2*1*EA*5**BP*ART-2
TDS*2500
TXI*ST*2
CAD*M
AMT*1*25
SAC*C*G830***600
TXI*ST*0.6
ISS*3*CA
PID*F****Cartons
CTT*2
"""

X12_ORDER = """
BEG*00*NE*GRP-850**20260101
CUR*BY*USD
REF*VR*VENDOR-1
PER*BD*Jane Doe
TAX*TAXID-1*ST
FOB*PP
CTP**RES*10
PAM*1*5
CSH*SC
TC2*1*ZZ
NTE*GEN*header note
XQ*HDR
SAC*C*G830***600
CUR*BY*USD
ITD*01*3*2**10**30
DIS*1*1*2*N
INC*01
DTM*002*20260201
LDT*AF*5*DA
LIN**BP*ART-0
SI*TI*SV
PID*F****Pumps
MEA*PD*WT*10*LB
PWK*OZ*EL
PKG*F
TD1*CTN25*1
TD5*B*2*UPSN
TD3*TL
TD4*ABC
MAN*GM*1
PCT*1*5
CTB*OR
TXI*ST*1.5
AMT*TT*25
REF*VR*AMT-REF
DTM*002*20260201
PCT*1*5
FA1*GT
FA2*18*ACC1
N9*L1*NOTES
DTM*097*20260101
MSG*header message
N1*ST*Dock one
N1*ST*Dock two
N2*Dock Two
N3*1 Main Street
N4*Springfield*IL*62701
NX2*01*Elm
REF*DP*7
PER*BD*John Roe
SI*TI*SV
FOB*PP
TD1*CTN25*1
TD5*B*2*UPSN
TD3*TL
TD4*ABC
PKG*F
DMG*D8*19800101
LM*DF
LQ*ZZ*LM-1
SPI*00*CT*AGR-1
REF*CT*AGR-REF
DTM*007*20260101
MSG*agreement message
N1*BT*Party
N2*Party Two
N3*3 Main Street
N4*Springfield*IL*62701
REF*VR*SPI-REF
G61*IC*Agreement Contact
MSG*party message
DMG*D8*19800101
CB1*ZZ*CB-1
REF*CT*CB-REF
DTM*007*20260101
LDT*AF*5*DA
MSG*cb message
ADV*ZZ
DTM*007*20260101
MTX**advertising
PO1*1*2*EA*10**BP*ART-1
LIN**VP*ART-1V
SI*TI*SV
CUR*BY*USD
CN1*02
PO3*PC*****10
NTE*GEN*line note
XQ*LINE
CTP**RES*10
CUR*BY*USD
PAM*1*5
MEA*PD*WT*5*LB
PID*F****Pump
MEA*PD*WT*5*LB
PWK*OZ*EL
PO4*1
REF*PO*LINE-PO
PER*BD*Line Contact
SAC*C*D240***500
CUR*BY*USD
CTP**RES*10
IT8*1
CSH*SC
ITD*01*3*2**10**30
DIS*1*1*2*N
INC*01
TAX*TAXID-2*ST
FOB*PP
SDQ*EA*92*DC1*2
IT3*1*EA
DTM*002*20260205
TC2*1*ZZ
TD1*CTN25*1
TD5*B*2*UPSN
TD3*TL
TD4*ABC
PCT*1*5
MAN*GM*2
MSG*line message
SPI*00*CT*AGR-2
TXI*ST*0.5
CTB*OR
QTY*01*2
SI*TI*SV
SCH*1*EA***002*20260210
TD1*CTN25*1
TD5*B*2*UPSN
TD3*TL
TD4*ABC
REF*PO*SCH-REF
PKG*F
MEA*PD*WT*1*LB
LS*LDT
LDT*AF*5*DA
QTY*01*1
MSG*lead time
REF*PO*LDT-REF
LM*DF
LQ*ZZ*LM-2
LE*LDT
N9*L1*LINE-NOTES
DTM*097*20260101
MEA*PD*WT*1*LB
MSG*line note text
N1*ST*Line dock
N2*Dock Two
N3*2 Main Street
N4*Springfield*IL*62701
QTY*01*1
NX2*01*Elm
REF*DP*8
PER*BD*Dock Contact
SI*TI*SV
DTM*002*20260206
FOB*PP
SCH*1*EA***002*20260211
TD1*CTN25*1
TD5*B*2*UPSN
TD3*TL
TD4*ABC
PKG*F
DMG*D8*19800101
LDT*AF*3*DA
MAN*GM*3
QTY*01*1
MSG*dock lead time
REF*PO*DOCK-LDT
SLN*1**I*1*EA
MSG*sub line message
SI*TI*SV
PID*F****Part
PO3*PC*****1
TC2*1*ZZ
ADV*ZZ
DTM*002*20260207
CTP**RES*1
PAM*1*1
PO4*1
TAX*TAXID-3*ST
N9*L1*SUB-NOTES
DTM*097*20260101
MSG*sub note
SAC*A*C310***100
CUR*BY*USD
CTP**RES*1
QTY*01*1
SI*TI*SV
N1*ST*Sub dock
N2*Dock Three
N3*4 Main Street
N4*Springfield*IL*62701
NX2*01*Elm
REF*DP*9
PER*BD*Sub Contact
SI*TI*SV
DMG*D8*19800101
AMT*1*20
REF*PO*AMT-LINE
PCT*1*5
LM*DF
LQ*ZZ*LM-3
PO1*2*1*EA*5**BP*ART-2
CTT*2
AMT*TT*25
"""

X12_ORDER_ACK = """
BAK*00*AD*GRP-855*20260101
CUR*BY*USD
REF*VR*VENDOR-1
PER*BD*Jane Doe
TAX*TAXID-1*ST
FOB*PP
CTP**RES*10
PAM*1*5
CSH*SC
NTE*GEN*header note
AMT*TT*25
TC2*1*ZZ
XQ*HDR
SAC*C*G830***600
CUR*BY*USD
ITD*01*3*2**10**30
DIS*1*1*2*N
INC*01
DTM*002*20260201
LDT*AF*5*DA
LIN**BP*ART-0
SI*TI*SV
PID*F****Pumps
MEA*PD*WT*10*LB
PWK*OZ*EL
PKG*F
TD1*CTN25*1
TD5*B*2*UPSN
TD3*TL
TD4*ABC
MAN*GM*1
TXI*ST*1.5
CTB*OR
N9*L1*NOTES
DTM*097*20260101
MSG*header message
N1*ST*Dock one
N1*ST*Dock two
N2*Dock Two
N3*1 Main Street
N4*Springfield*IL*62701
NX2*01*Elm
REF*DP*7
PER*BD*John Roe
SI*TI*SV
FOB*PP
TD1*CTN25*1
TD5*B*2*UPSN
TD3*TL
TD4*ABC
PKG*F
MSG*party message
DMG*D8*19800101
ADV*ZZ
DTM*007*20260101
MTX**advertising
PO1*1*2*EA*10**BP*ART-1
LIN**VP*ART-1V
SI*TI*SV
CUR*BY*USD
PO3*PC*****10
CTP**RES*10
PAM*1*5
MEA*PD*WT*5*LB
NTE*GEN*line note
TC2*1*ZZ
MSG*line message
XQ*LINE
PID*F****Pump
MEA*PD*WT*5*LB
PWK*OZ*EL
PO4*1
REF*PO*LINE-PO
PER*BD*Line Contact
SAC*C*D240***500
CUR*BY*USD
IT8*1
CSH*SC
ITD*01*3*2**10**30
DIS*1*1*2*N
INC*01
TAX*TAXID-2*ST
FOB*PP
SDQ*EA*92*DC1*2
DTM*002*20260205
LDT*AF*5*DA
TD1*CTN25*1
TD5*B*2*UPSN
TD3*TL
TD4*ABC
ACK*IA*2*EA
DTM*067*20260206
MAN*GM*2
AMT*1*20
CTB*OR
TXI*ST*0.5
QTY*01*2
SI*TI*SV
PKG*F
MEA*PD*WT*1*LB
SCH*2*EA***002*20260210
TD1*CTN25*1
TD5*B*2*UPSN
TD3*TL
TD4*ABC
REF*PO*SCH-REF
N9*L1*LINE-NOTES
DTM*097*20260101
MSG*line note text
N1*ST*Line dock
N2*Dock Two
N3*2 Main Street
N4*Springfield*IL*62701
NX2*01*Elm
REF*DP*8
PER*BD*Dock Contact
SI*TI*SV
DTM*002*20260206
FOB*PP
SCH*1*EA***002*20260211
TD1*CTN25*1
TD5*B*2*UPSN
TD3*TL
TD4*ABC
QTY*01*1
PKG*F
DMG*D8*19800101
SLN*1**I*1*EA
MSG*sub line message
SI*TI*SV
PID*F****Part
PO3*PC*****1
CTP**RES*1
PAM*1*1
ACK*IA*1*EA
SAC*A*C310***100
CUR*BY*USD
DTM*002*20260207
PO4*1
TAX*TAXID-3*ST
ADV*ZZ
QTY*01*1
SI*TI*SV
N9*L1*SUB-NOTES
DTM*097*20260101
MSG*sub note
N1*ST*Sub dock
N2*Dock Three
N3*4 Main Street
N4*Springfield*IL*62701
NX2*01*Elm
REF*DP*9
PER*BD*Sub Contact
SI*TI*SV
DMG*D8*19800101
PO1*2*1*EA*5**BP*ART-2
CTT*2
AMT*TT*25
"""

X12_SHIP_NOTICE = """
BSN*00*GRP-856*20260101*1200
DTM*011*20260102
XQ*HDR
HL*1**S
TD1*CTN25*2
TD5*B*2*UPSN
TD3*TL
TD4*ABC
TSD*1
REF*BM*BOL-1
PER*IC*Jane Doe
TMD*1
ITA*A
LDT*AF*5*DA
LH1*EA*1993*1
LH2*3
LH3*Flammable
LFH*ZZ*1
LEP*1
LH4*ERG1
LHT*3
LHR*ZZ*LHR-1
PER*HM*Hazmat Contact
LHE*1
CLD*1*10
REF*LT*LOT-1
DTP*036*D8*20261231
MAN*GM*003123456789000012
DTM*017*20260105
FOB*PP
PAL*1
N1*SF*Plant one
N1*SF*Plant two
N2*Plant Two
N3*1 Main Street
N4*Springfield*IL*62701
REF*DP*7
PER*IC*John Roe
FOB*PP
DMG*D8*19800101
SDQ*EA*92*DC1*2
ETD*ZZ
CUR*BY*USD
SAC*C*G830***600
CUR*BY*USD
GF*1
YNQ*Q1*Y
LM*DF
LQ*ZZ*LM-1
V1*VESSEL1
R4*L*UN*USNYC
DTM*369*20260103
HL*2*1*O
PRF*PO-1
XQ*ORDER
HL*3*2*I
LIN**BP*ART-1
SN1**2*EA
SLN*1**I*1*EA
PO4*1
PID*F****Pump
MEA*PD*WT*5*LB
PWK*OZ*EL
PKG*F
REF*LI*1
CTT*3
"""

X12_SCHEDULE = """
BFR*00**GRP-830**SH*A*20260101*20260331*20260101
XPO*PO-1
CUR*BY*USD
REF*VR*VENDOR-1
PER*BD*Jane Doe
TAX*TAXID-1*ST
FOB*PP
CTP**RES*10
SAC*C*G830***600
CSH*SC
ITD*01*3*2**10**30
DTM*097*20260101
PID*F****Pumps
MEA*PD*WT*10*LB
PWK*OZ*EL
PKG*F
TD1*CTN25*1
TD5*B*2*UPSN
TD3*TL
TD4*ABC
MAN*GM*1
NTE*GEN*header note
XQ*HDR
N1*ST*Dock one
N1*ST*Dock two
N2*Dock Two
N3*1 Main Street
N4*Springfield*IL*62701
REF*DP*7
PER*BD*John Roe
FOB*PP
DMG*D8*19800101
LM*DF
LQ*ZZ*LM-1
LIN**BP*ART-1
UIT*EA
DTM*002*20260201
CUR*BY*USD
PO3*PC*****10
CTP**RES*10
PID*F****Pump
MEA*PD*WT*5*LB
PWK*OZ*EL
PKG*F
PO4*1
PRS*5
REF*PO*LINE-PO
PER*BD*Line Contact
SAC*C*D240***500
ITD*01*3*2**10**30
TAX*TAXID-2*ST
FOB*PP
LDT*AF*5*DA
QTY*48*0
ATH*PQ*100***20260101
TD1*CTN25*1
TD5*B*2*UPSN
TD3*TL
TD4*ABC
MAN*GM*2
DD*1*EA
XQ*LINE
SLN*1**I*1*EA
PID*F****Part
NM1*ST*2
N1*ST*Line dock
N2*Dock Two
N3*2 Main Street
N4*Springfield*IL*62701
REF*DP*8
PER*BD*Dock Contact
FOB*PP
DMG*D8*19800101
LM*DF
LQ*ZZ*LM-2
FST*10*C*W*20260105*20260111
QTY*01*10
SDQ*EA*92*DC1*10
DTM*002*20260105
JIT*10*0800
LM*DF
LQ*ZZ*LM-3
SDP*Y*A
FST*5*C*W*20260112
SHP*01*7*050*20260101
REF*SI*SHIP-1
DTM*050*20260101
LIN**BP*ART-2
FST*20*C*W*20260112
CTT*2
"""

# name under test/data/edi_edge/groups -> (message type and version, the bodies of its messages)
GROUP_FILES = {
    "invoic.edi": ("INVOIC:D:01B:UN", [INVOIC_WITH_UNS, INVOIC_WITHOUT_UNS]),
    "orders.edi": ("ORDERS:D:96A:UN", [ORDERS_WITH_UNS, ORDERS_WITHOUT_UNS]),
    "desadv.edi": ("DESADV:D:96A:UN", [DESADV_WITH_CPS, DESADV_WITHOUT_CPS]),
    "810.x12": ("810", [X12_INVOICE]),
    "850.x12": ("850", [X12_ORDER]),
    "855.x12": ("855", [X12_ORDER_ACK]),
    "856.x12": ("856", [X12_SHIP_NOTICE]),
    "830.x12": ("830", [X12_SCHEDULE]),
}
FUNCTIONAL_GROUPS = {"810": "IN", "850": "PO", "855": "PR", "856": "SH", "830": "PS"}


def group_file(kind, bodies):
    """The interchange text of one file: one segment per line."""
    if kind in FUNCTIONAL_GROUPS:
        element, terminator = "*", "~"
        out = ["ISA*00*%10s*00*%10s*ZZ*%-15s*ZZ*%-15s*260101*1200*U*00401*000000001*0*T*>" % ("", "", "SENDER", "RECEIVER"),
               "GS*%s*SENDER*RECEIVER*20260101*1200*1*X*004010" % FUNCTIONAL_GROUPS[kind]]
        for i, body in enumerate(bodies, 1):
            lines = body.split("\n")
            lines = [line for line in lines if line]
            out += ["ST*%s*%04d" % (kind, i)] + lines + ["SE*%d*%04d" % (len(lines) + 2, i)]
        out += ["GE*%d*1" % len(bodies), "IEA*1*000000001"]
    else:
        element, terminator = "+", "'"
        out = ["UNB+UNOC:3+SENDER+RECEIVER+260101:1200+1"]
        for i, body in enumerate(bodies, 1):
            lines = [line for line in body.split("\n") if line]
            out += ["UNH+%d+%s" % (i, kind)] + lines + ["UNT+%d+%d" % (len(lines) + 2, i)]
        out += ["UNZ+%d+1" % len(bodies)]
    assert not any(terminator in line for line in out), kind
    return "".join(line + terminator + "\n" for line in out)


def check_line_count(path, message, is_x12):
    """CTT01 and CNT+2 of a hand-written message are what it says: HL segments in an 856, lines elsewhere."""
    triggers = {"HL"} if message_type(message, is_x12) == "856" else LINE_TRIGGERS
    if is_x12:
        # LIN is also a plain segment (850, 855, 856); only an 830 counts it
        if message_type(message, is_x12) in ("810", "850", "855"):
            triggers = {"IT1", "PO1"}
        stated = [e[0][0][0] for tag, e in message if tag == "CTT"]
    else:
        stated = [e[0][0][1] for tag, e in message if tag == "CNT"]
    found = str(sum(tag in triggers for tag, _ in message))
    assert stated == [found], "%s: line count %s, %s lines" % (path, stated, found)


def groups_of(table, path=()):
    for trigger, group in table[1].items():
        yield path + (trigger,)
        yield from groups_of(group, path + (trigger,))


# --- CSV --------------------------------------------------------------------------------------------------------------

def table_of(files, hand_written=False):
    """(CSV text, counts, notes about what was left out or read leniently) for [(path, text)]."""
    out = io.StringIO()
    writer = csv.writer(out, lineterminator="\n")
    writer.writerow(["file", "document_index", "segment_index", "tag", "elements", "section", "line", "within"])
    seen, count_messages, count_segments, notes = set(), 0, 0, []
    opened = {key: set() for key in TABLES}
    for path, text in files:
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
            key = ("x12" if is_x12 else "edifact", message_type(message, is_x12))
            if hand_written:
                check_line_count(path, message, is_x12)
            placed = positions(message, TABLES.get(key), opened.get(key))
            for i, ((tag, elements), (section, line, within)) in enumerate(zip(message, placed)):
                writer.writerow([path, index, i, tag, json.dumps(elements, ensure_ascii=False, separators=(",", ":")),
                                 section, line, within])
            seen.add(path)
            count_messages += 1
            count_segments += len(message)
    if hand_written:
        missing = ["%s %s" % (key[1], "/".join(p)) for key, table in TABLES.items() for p in groups_of(table)
                   if p not in opened[key]]
        assert not missing and not notes, "groups without a hand-written example: %s %s" % (missing, notes)
    return out.getvalue(), (len(seen), count_messages, count_segments), notes


def build():
    """{repo path: content} of everything the script writes, and what to print."""
    written = {"%s/%s" % (GROUP_SOURCE, name): group_file(*spec) for name, spec in GROUP_FILES.items()}
    report = []
    for target, files, hand_written in ((TARGET, edi_files(), False),
                                        (GROUP_TARGET, sorted(written.items()), True)):
        written[target], counts, notes = table_of(files, hand_written)
        report += notes + ["%s: %d files, %d messages, %d segments, %d bytes"
                           % ((target,) + counts + (len(written[target].encode("utf-8")),))]
    return written, report


def main(argv):
    if argv[1:] not in ([], ["--check"]):
        sys.exit(__doc__)
    written, report = build()
    for line in report:
        print(line)
    folder = os.path.join(ROOT, GROUP_SOURCE)
    extra = sorted("%s/%s" % (GROUP_SOURCE, n) for n in (os.listdir(folder) if os.path.isdir(folder) else []))
    stale = [path for path in extra if path not in written]
    if not argv[1:]:
        os.makedirs(folder, exist_ok=True)
    for path, text in written.items():
        target = os.path.join(ROOT, path)
        if argv[1:]:
            try:
                with open(target, encoding="utf-8", newline="") as f:
                    if f.read() != text:
                        stale.append(path)
            except FileNotFoundError:
                stale.append(path)
        else:
            with open(target, "w", encoding="utf-8", newline="") as f:
                f.write(text)
    if stale:
        sys.exit("not current: %s (run python3 codegen/golden_segments.py)" % ", ".join(stale))
    if argv[1:]:
        print("%d files are current" % len(written))


if __name__ == "__main__":
    main(sys.argv)
