#!/usr/bin/env python3
"""Expected detection for committed e-invoice fixtures, derived ONLY from upstream
labels (repository, folder and file names), never from erpl_edi's output.

  python3 codegen/expected_detect.py > test/data/expected_detect.csv
"""
import pathlib, re, sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
C = ROOT / "test" / "data" / "committed"
rows = []  # path, format, syntax, container, profile, class


def add(p, fmt, syn, cont, prof, cls="invoice"):
    rows.append((p.relative_to(ROOT).as_posix(), fmt, syn, cont, prof, cls))


# KoSIT XRechnung testsuite: *_uncefact.xml = CII, *_ubl.xml = UBL; all XRechnung 3.0.
for p in sorted((C / "kosit").rglob("*.xml")):
    syn = "cii" if p.name.endswith("_uncefact.xml") else "ubl"
    add(p, "xrechnung", syn, "xml", "XRECHNUNG")

# ZUGFeRD corpus XML-Rechnung: folder = syntax/container, file prefix = profile.
for p in sorted((C / "corpus").rglob("*")):
    if p.suffix not in (".xml", ".pdf"):
        continue
    if p.name.startswith("not_validating"):
        continue  # upstream labels it a broken test file without a profile
    prof = "XRECHNUNG" if p.name.startswith("XRECHNUNG_") else "EN16931"
    if p.parent.name == "FX":
        add(p, "zugferd", "cii", "pdf", prof)
    elif p.parent.name == "CII":
        add(p, "xrechnung" if prof == "XRECHNUNG" else "zugferd", "cii", "xml", prof)
    elif p.parent.name == "UBL":
        # The corpus publishes its EN16931 UBL variants in the Peppol BIS Billing 3 flavour: all 22
        # EN16931_*.ubl.xml carry CustomizationID ...#compliant#urn:fdc:peppol.eu:2017:poacc:billing:3.0
        # (checked with grep, 2026-12-11). Peppol is the more specific label.
        if prof == "XRECHNUNG":
            add(p, "xrechnung", "ubl", "xml", prof)
        elif p.name.startswith("EN16931_"):
            add(p, "peppol", "ubl", "xml", "BIS Billing 3.0")
        else:  # ubl-tc434-creditnote1.xml: the CEN TC434 example, plain urn:cen.eu:en16931:2017
            add(p, "ubl", "ubl", "xml", "EN16931")

# akretion/factur-x fixtures: the file name states standard and profile.
ak = {
    "factur-x-minimum.xml": ("zugferd", "cii", "MINIMUM", "invoice"),
    "factur-x-basicwl.xml": ("zugferd", "cii", "BASIC WL", "invoice"),
    "factur-x-basic.xml": ("zugferd", "cii", "BASIC", "invoice"),
    "factur-x-en16931.xml": ("zugferd", "cii", "EN16931", "invoice"),
    "factur-x-extended.xml": ("zugferd", "cii", "EXTENDED", "invoice"),
    "zugferd-basic.xml": ("zugferd", "cii", "BASIC", "invoice"),
    "zugferd-comfort.xml": ("zugferd", "cii", "COMFORT", "invoice"),
    "zugferd-extended.xml": ("zugferd", "cii", "EXTENDED", "invoice"),
    "order-x-basic.xml": ("order-x", "cii", "BASIC", "order"),
    "order-x-comfort.xml": ("order-x", "cii", "COMFORT", "order"),
    "ubl-21-en16931.xml": ("ubl", "ubl", "EN16931", "invoice"),
    "ubl-21-extended-ctc-fr.xml": ("ubl", "ubl", "EXTENDED-CTC-FR", "invoice"),
}
for name, (fmt, syn, prof, cls) in ak.items():
    add(C / "akretion" / "xml" / name, fmt, syn, "xml", prof, cls)
add(C / "akretion" / "pdf" / "invoice_EN16931.pdf", "zugferd", "cii", "pdf", "EN16931")
# The same PDF with its factur-x.xml removed (test/data/committed/llm/README.md): a PDF with no e-invoice.
add(C / "llm" / "invoice_EN16931-stripped.pdf", "none", "", "pdf", "", "")

# KSeF client templates: the clients are KSeF's own (CIRFMF), the file names say FA(3) ("fa-3", "v3"). FA(3) has no
# profile (its version, FA(3), is not a column here), so the profile is empty (NULL).
for p in sorted((C / "ksef" / "fa3").glob("*.xml")):
    add(p, "ksef", "ksef", "xml", "")

w = sys.stdout
w.write("path,format,syntax,container,profile,class\n")
for r in rows:
    w.write(",".join(r) + "\n")
