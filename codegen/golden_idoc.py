"""Independent oracle for SAP IDoc flat files: a fixed-width slicer over the segment dictionary CSV.

Shares no code with erpl_idoc or erpl_edi (ADR 0011, order of work step 1). It shares only the dictionary
(test/data/committed/idoc/invoic02.dict.csv), so scripts/test_golden_idoc.py also checks one offset taken
from SAP's own documentation instead of the CSV. Standard library only.

Record layout (SAP structures EDI_DC40 and EDI_DD40, release 4.0 and later; character positions):
- control record, 524 characters: the EDI_DC40 fields below;
- data record: SEGNAM 30, MANDT 3, DOCNUM 16, SEGNUM 6, PSGNUM 6, HLEVEL 2, then SDATA (up to 1000).
  A file port may strip trailing blanks; a missing tail reads as blanks.
SEGNAM may hold the segment type (E1EDK01) or its definition (E2EDK01005); the dictionary's segdef column
maps a definition back to its type. A segment that is not in the dictionary has no fields.

    python3 codegen/golden_idoc.py DICT.csv FILE    # one line per non-blank field: segnum segnam field value
"""
import csv
import sys

EDI_DC40 = [("TABNAM", 10), ("MANDT", 3), ("DOCNUM", 16), ("DOCREL", 4), ("STATUS", 2), ("DIRECT", 1),
            ("OUTMOD", 1), ("EXPRSS", 1), ("TEST", 1), ("IDOCTYP", 30), ("CIMTYP", 30), ("MESTYP", 30),
            ("MESCOD", 3), ("MESFCT", 3), ("STD", 1), ("STDVRS", 6), ("STDMES", 6), ("SNDPOR", 10),
            ("SNDPRT", 2), ("SNDPFC", 2), ("SNDPRN", 10), ("SNDSAD", 21), ("SNDLAD", 70), ("RCVPOR", 10),
            ("RCVPRT", 2), ("RCVPFC", 2), ("RCVPRN", 10), ("RCVSAD", 21), ("RCVLAD", 70), ("CREDAT", 8),
            ("CRETIM", 6), ("REFINT", 14), ("REFGRP", 14), ("REFMES", 14), ("ARCKEY", 70), ("SERIAL", 20)]
DD_HEADER = [("SEGNAM", 30), ("MANDT", 3), ("DOCNUM", 16), ("SEGNUM", 6), ("PSGNUM", 6), ("HLEVEL", 2)]
SDATA_AT = 63


def cut(line, layout, at=0):
    """Slice consecutive (name, length) fields from at; values are right-trimmed only."""
    out = {}
    for name, length in layout:
        out[name] = line[at:at + length].rstrip(" ")
        at += length
    return out


def load_dict(path):
    """{segment type: [(field, offset, length)]} and {segment definition: segment type}."""
    fields, types = {}, {}
    with open(path, newline="", encoding="utf-8") as f:
        for row in csv.DictReader(f):
            fields.setdefault(row["segnam"], []).append((row["field_name"], int(row["offset"]), int(row["length"])))
            types[row["segdef"]] = row["segnam"]
    return fields, types


def read_idoc(path, dict_path):
    """[(header, fields)] per record, in file order. The control record has header {'SEGNUM': 'C', ...}."""
    fields, types = load_dict(dict_path)
    with open(path, encoding="utf-8", newline="") as f:
        lines = [ln.rstrip("\r") for ln in f.read().split("\n") if ln.strip("\r ")]
    records = []
    for line in lines:
        if line.startswith("EDI_DC40"):
            records.append(({"SEGNUM": "C", "SEGNAM": "EDI_DC40"}, cut(line.ljust(524), EDI_DC40)))
            continue
        head = cut(line, DD_HEADER)
        head["SEGNAM"] = types.get(head["SEGNAM"], head["SEGNAM"])
        sdata = line[SDATA_AT:].ljust(1000)
        values = {name: sdata[off:off + n].rstrip(" ") for name, off, n in fields.get(head["SEGNAM"], [])}
        records.append((head, values))
    return records


def main(argv):
    if len(argv) != 3:
        sys.exit(__doc__)
    for head, values in read_idoc(argv[2], argv[1]):
        for name, value in values.items():
            if value:
                print(head["SEGNUM"], head["SEGNAM"], name, value, sep="\t")


if __name__ == "__main__":
    main(sys.argv)
