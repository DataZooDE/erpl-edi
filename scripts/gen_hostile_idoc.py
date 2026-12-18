#!/usr/bin/env python3
"""Writes the damaged IDoc files of test/data/hostile/idoc (ADR 0011, Tests 4 "Mistakes, by hand").

Each one is cut from a committed sample, so it needs no upstream of its own:
- short_500.idoc: the first 500 bytes of the blueseer INVOIC02 sample (less than one 524-character control
  record: erpl_idoc cannot frame it);
- blueseer_cut_3000.txt: the first 3000 bytes of the same sample (LF framing), so the file ends inside a data
  record. erpl_idoc reads what is there without an error (ADR 0011 probe 7); the reader must not call it ok.

    python3 scripts/gen_hostile_idoc.py [--check]   # --check: exit 1 if a committed file differs
"""
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
SRC = ROOT / "test/data/committed/idoc/samples/blueseer/ACME_IDOC_INVOIC02out.txt"
OUT = ROOT / "test/data/hostile/idoc"
FILES = {"short_500.idoc": 500, "blueseer_cut_3000.txt": 3000}


def main(argv):
    check = argv[1:] == ["--check"]
    data = SRC.read_bytes()
    bad = 0
    for name, n in FILES.items():
        want = data[:n]
        path = OUT / name
        if check:
            if not path.exists() or path.read_bytes() != want:
                print(f"FAIL {path} differs from the first {n} bytes of {SRC.name}", file=sys.stderr)
                bad = 1
        else:
            OUT.mkdir(parents=True, exist_ok=True)
            path.write_bytes(want)
    sys.exit(bad)


if __name__ == "__main__":
    main(sys.argv)
