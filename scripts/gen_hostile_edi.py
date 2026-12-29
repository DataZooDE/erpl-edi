#!/usr/bin/env python3
"""Writes the hostile EDIFACT files of test/data/hostile/edi, which test/sql/segments_hostile.test reads through the
`segments` column (ADR 0012): empty positions by the thousand, floods of components, elements and repetitions, a
qualifier far longer than any code list has, with many segments below it, and a message that is cut off.

    python3 scripts/gen_hostile_edi.py            # write the files
    python3 scripts/gen_hostile_edi.py --check    # fail if a committed file is not what this script writes
"""
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
OUT = ROOT / "test/data/hostile/edi"


def message(ref, body, number="H-1"):
    """One EDIFACT INVOIC D96A message; UNT counts its segments."""
    segments = ["UNH+%s+INVOIC:D:96A:UN" % ref, "BGM+380+%s+9" % number] + body
    segments.append("UNT+%d+%s" % (len(segments) + 1, ref))
    return "".join(s + "'" for s in segments)


def interchange(messages, syntax="UNOC:3", una=""):
    return "%sUNB+%s+SENDER+RECEIVER+260101:1200+1'%sUNZ+%d+1'" % (una, syntax, "".join(messages), len(messages))


def files():
    good = message("2", ["DTM+137:20260101:102"], "AFTER-1")
    yield "empty_elements.edi", interchange([message("1", ["FTX" + "+" * 99 + "x"] * 500)])
    yield "empty_components.edi", interchange([message("1", ["FTX+" + ":" * 98 + "x"] * 500)])
    yield "too_many_elements.edi", interchange([message("1", ["FTX" + "+" * 5000 + "x"]), good])
    yield "too_many_components.edi", interchange([message("1", ["FTX+" + ":" * 5000 + "x"]), good])
    version4 = {"syntax": "UNOC:4", "una": "UNA:+.?*'"}
    yield "repetitions.edi", interchange([message("1", ["FTX+" + "*" * 998 + "x"] * 50)], **version4)
    yield "repetition_flood.edi", interchange([message("1", ["FTX+" + "*" * 5000 + "x"]), good], **version4)
    # 500 characters where NAD 3035 has 3, and 200 segments two groups below it
    yield "long_qualifier.edi", interchange([message("1", ["NAD+" + "Q" * 500, "CTA+IC"] + ["COM+1:TE"] * 200)])
    # bytes that are no UTF-8, in UNOC: ISO 8859-1, so two bytes each once decoded
    yield "long_qualifier_latin1.edi", interchange([message("1", ["NAD+" + "\xdc" * 100, "RFF+ON:1"])])
    yield "cut_off.edi", interchange([message("1", [])])[:-len("UNT+3+1'UNZ+1+1'")] + "FTX+AAI+++cut"


def main(argv):
    if argv[1:] not in ([], ["--check"]):
        sys.exit(__doc__)
    OUT.mkdir(parents=True, exist_ok=True)
    for name, text in files():
        data = text.encode("latin-1")
        path = OUT / name
        if not argv[1:]:
            path.write_bytes(data)
        elif not path.is_file() or path.read_bytes() != data:
            sys.exit("%s is not current: run python3 scripts/gen_hostile_edi.py" % path.relative_to(ROOT))


if __name__ == "__main__":
    main(sys.argv)
