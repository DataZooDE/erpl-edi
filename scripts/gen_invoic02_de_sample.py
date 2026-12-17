#!/usr/bin/env python3
"""Writes the synthetic German SD billing INVOIC02 (ADR 0011 decision 14):
test/data/committed/idoc/samples/synthetic/invoic02_de_sd_billing.idoc.

SYNTHETIC: every value below was chosen by hand. The record sequence and the conventions of an SD sender
(segment definitions in SEGNAM, RS with LIFNR and no PARTN, left-justified values, data records padded to
the segment's length) follow the real blueseer sample (samples/blueseer/ACME_IDOC_INVOIC02out.txt). The
arithmetic is written down in samples/synthetic/README.md. ASCII only, so characters and bytes agree.

    python3 scripts/gen_invoic02_de_sample.py [--check]   # --check: exit 1 if the committed file differs
"""
import csv
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
DICT = ROOT / "test/data/committed/idoc/invoic02.dict.csv"
OUT = ROOT / "test/data/committed/idoc/samples/synthetic/invoic02_de_sd_billing.idoc"
DOCNUM, MANDT = "0000000000421337", "100"

# EDI_DC40 (524 characters): name, length, value
CONTROL = [("TABNAM", 10, "EDI_DC40"), ("MANDT", 3, MANDT), ("DOCNUM", 16, DOCNUM), ("DOCREL", 4, "750"),
           ("STATUS", 2, "30"), ("DIRECT", 1, "1"), ("OUTMOD", 1, "2"), ("EXPRSS", 1, ""), ("TEST", 1, ""),
           ("IDOCTYP", 30, "INVOIC02"), ("CIMTYP", 30, ""), ("MESTYP", 30, "INVOIC"), ("MESCOD", 3, ""),
           ("MESFCT", 3, ""), ("STD", 1, ""), ("STDVRS", 6, ""), ("STDMES", 6, ""), ("SNDPOR", 10, "SAPS4D"),
           ("SNDPRT", 2, "LS"), ("SNDPFC", 2, ""), ("SNDPRN", 10, "S4DCLNT100"), ("SNDSAD", 21, ""),
           ("SNDLAD", 70, ""), ("RCVPOR", 10, "EINVOICE"), ("RCVPRT", 2, "KU"), ("RCVPFC", 2, "RE"),
           ("RCVPRN", 10, "0000200100"), ("RCVSAD", 21, ""), ("RCVLAD", 70, ""), ("CREDAT", 8, "20261215"),
           ("CRETIM", 6, "101500"), ("REFINT", 14, ""), ("REFGRP", 14, ""), ("REFMES", 14, ""),
           ("ARCKEY", 70, ""), ("SERIAL", 20, "20261215101500")]

SELLER = dict(NAME1="Muster Pumpenwerk GmbH", STRAS="Industriestrasse 12", ORT01="Stuttgart", PSTLZ="70565",
              LAND1="DE", TELF1="0711 123456-0", SPRAS="D", REGIO="08", SPRAS_ISO="DE")
BILL_TO = dict(NAME1="Beispiel Stadtwerke AG", STRAS="Am Hafen 5", ORT01="Hamburg", PSTLZ="20457", LAND1="DE",
               TELF1="040 987654-0", SPRAS="D", REGIO="02", SPRAS_ISO="DE")
SOLD_TO = dict(NAME1="Beispiel Holding AG", STRAS="Ringstrasse 1", ORT01="Berlin", PSTLZ="10115", LAND1="DE",
               SPRAS="D", REGIO="11", SPRAS_ISO="DE")
SHIP_TO = dict(NAME1="Beispiel Stadtwerke AG Werk Nord", STRAS="Kaistrasse 9", ORT01="Kiel", PSTLZ="24103",
               LAND1="DE", SPRAS="D", REGIO="01", SPRAS_ISO="DE")

# (segment definition, level, parent: True for a child of the last E1EDP01, field values)
RECORDS = [
    ("E2EDK01005", 1, False, dict(CURCY="EUR", HWAER="EUR", WKURS="1.00000", ZTERM="ZB14",
                                  KUNDEUINR="DE987654321", EIGENUINR="DE123456789", BSART="INVO",
                                  BELNR="0090012345")),
    ("E2EDKA1003", 2, False, dict(PARVW="RS", LIFNR="0000470815", **SELLER)),
    ("E2EDKA1003", 2, False, dict(PARVW="AG", PARTN="0000200000", **SOLD_TO)),
    ("E2EDKA1003", 2, False, dict(PARVW="RE", PARTN="0000200100", **BILL_TO)),
    ("E2EDKA1003", 2, False, dict(PARVW="WE", PARTN="0000200101", **SHIP_TO)),
    ("E2EDK02", 2, False, dict(QUALF="009", BELNR="0090012345", DATUM="20261215")),
    ("E2EDK02", 2, False, dict(QUALF="001", BELNR="PO-4711-2026", DATUM="20261201")),
    ("E2EDK02", 2, False, dict(QUALF="002", BELNR="0000123456", DATUM="20261202")),
    ("E2EDK02", 2, False, dict(QUALF="012", BELNR="0080012345", DATUM="20261210")),
    ("E2EDK03", 2, False, dict(IDDAT="026", DATUM="20261215")),
    ("E2EDK03", 2, False, dict(IDDAT="012", DATUM="20261215")),
    ("E2EDK03", 2, False, dict(IDDAT="001", DATUM="20261210")),
    ("E2EDK03", 2, False, dict(IDDAT="024", DATUM="20261215")),
    ("E2EDK03", 2, False, dict(IDDAT="028", DATUM="20270114")),
    ("E2EDK04001", 2, False, dict(MWSKZ="A1", MSATZ="19.000", MWSBT="950.00", KTEXT="Ausgangssteuer 19 %")),
    ("E2EDK04001", 2, False, dict(MWSKZ="A2", MSATZ="7.000", MWSBT="10.48", KTEXT="Ausgangssteuer 7 %")),
    ("E2EDK18", 2, False, dict(QUALF="001", TAGE="14", PRZNT="2.000",
                               ZTERM_TXT="bis 29.12.2026 2 % Skonto")),
    ("E2EDK18", 2, False, dict(QUALF="002", TAGE="30", PRZNT="0", ZTERM_TXT="bis 14.01.2027 ohne Abzug")),
    ("E2EDK28", 2, False, dict(BCOUN="DE", BRNUM="COBADEFFXXX", BNAME="Commerzbank", BALOC="Stuttgart",
                               ACNUM="DE02120300000000202051", ACNAM="Muster Pumpenwerk GmbH")),
    ("E2EDP01011", 2, False, dict(POSEX="000010", MENGE="4.000", MENEE="PCE", PMENE="PCE", VPREI="1250.00",
                                  PEINH="1", NETWR="5000.00", MATNR="KP-40-STD")),
    ("E2EDP02002", 3, True, dict(QUALF="001", BELNR="PO-4711-2026", ZEILE="000010", DATUM="20261201")),
    ("E2EDP02002", 3, True, dict(QUALF="016", BELNR="0080012345", ZEILE="000010", DATUM="20261210")),
    ("E2EDP19003", 3, True, dict(QUALF="002", IDTNR="KP-40-STD", KTEXT="Kreiselpumpe KP-40")),
    ("E2EDP19003", 3, True, dict(QUALF="003", IDTNR="04012345000016")),
    ("E2EDP26", 3, True, dict(QUALF="003", BETRG="5000.00")),
    ("E2EDP04001", 3, True, dict(MWSKZ="A1", MSATZ="19.000", MWSBT="950.00")),
    ("E2EDP01011", 2, False, dict(POSEX="000020", MENGE="3.000", MENEE="PCE", PMENE="PCE", VPREI="49.90",
                                  PEINH="1", NETWR="149.70", MATNR="HB-PUMP-DE")),
    ("E2EDP02002", 3, True, dict(QUALF="001", BELNR="PO-4711-2026", ZEILE="000020", DATUM="20261201")),
    ("E2EDP02002", 3, True, dict(QUALF="016", BELNR="0080012345", ZEILE="000020", DATUM="20261210")),
    ("E2EDP19003", 3, True, dict(QUALF="002", IDTNR="HB-PUMP-DE", KTEXT="Wartungshandbuch Pumpen")),
    ("E2EDP19003", 3, True, dict(QUALF="003", IDTNR="04012345000023")),
    ("E2EDP26", 3, True, dict(QUALF="003", BETRG="149.70")),
    ("E2EDP04001", 3, True, dict(MWSKZ="A2", MSATZ="7.000", MWSBT="10.48")),
    ("E2EDS01", 2, False, dict(SUMID="001", SUMME="2")),
    ("E2EDS01", 2, False, dict(SUMID="010", SUMME="5149.70", WAERQ="EUR")),
    ("E2EDS01", 2, False, dict(SUMID="005", SUMME="960.48", WAERQ="EUR")),
    ("E2EDS01", 2, False, dict(SUMID="011", SUMME="6110.18", WAERQ="EUR")),
]


def pad(value, n):
    if len(value) > n or not value.isascii():
        sys.exit(f"value {value!r} does not fit {n} ASCII characters")
    return value.ljust(n)


def build():
    layout = {}
    with open(DICT, newline="", encoding="utf-8") as f:
        for r in csv.DictReader(f):
            layout.setdefault(r["segdef"], {})[r["field_name"]] = (int(r["offset"]), int(r["length"]))
    lines = ["".join(pad(v, n) for _, n, v in CONTROL)]
    item = None
    for segnum, (segdef, level, child, values) in enumerate(RECORDS, start=1):
        fields = layout[segdef]
        size = max(o + n for o, n in fields.values())
        sdata = [" "] * size
        for name, value in values.items():
            off, n = fields[name]
            sdata[off:off + n] = pad(value, n)
        if segdef.startswith("E2EDP01"):
            item = segnum
        psgnum = item if child else 0
        lines.append(pad(segdef, 30) + MANDT + DOCNUM + f"{segnum:06d}{psgnum:06d}{level:02d}" + "".join(sdata))
    return ("\n".join(lines) + "\n").encode("ascii")


if __name__ == "__main__":
    data = build()
    if "--check" in sys.argv[1:]:
        sys.exit(0 if OUT.read_bytes() == data else "the committed sample differs from the generator")
    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_bytes(data)
    print(f"{OUT.relative_to(ROOT)}: {len(data)} bytes, {len(RECORDS)} data records")
