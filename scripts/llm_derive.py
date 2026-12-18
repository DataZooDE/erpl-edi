# /// script
# requires-python = ">=3.10"
# dependencies = ["duckdb==2.0.1", "pillow==11.3.0", "img2pdf==0.6.1", "numpy"]
# ///
"""Derivatives of the pilot's originals of one part (ADR 0010, "Stripping and scans"): the tuning groups, or for the
held-back run (owner's go, 2026-12-18) the held-back groups.

    uv run --script scripts/llm_derive.py [--part tuning|held] [--kinds stripped,scan] [--split ...] [--out DIR]

--out defaults to build/llm-pilot/derived (tuning) or build/llm-pilot/derived-held (held). Held-back derivatives stay
under build/ and are never added to split_v1.csv (its invariant: no derivative of a held-back group).

For every original of the part in split_v1.csv:
- stripped: `rust/target/release/erpl-edi-llmtools strip` (byte-reproducible). Checked independently: no e-invoice
  attachment left (`qpdf --list-attachments`; other attachments, e.g. a delivery-note PDF, stay and are listed),
  read_invoice gives format 'none', `pdftotext` text unchanged.
- scan: the guarded helper (erpl-edi-render-helper, `pages` request, 150 dpi, long edge at most 2000 px) renders
  the original's pages; then, seeded per file: grey, Gaussian noise (sigma 8), a rotation of at most +-1 degree,
  JPEG quality 60, one image per page in an image-only PDF (img2pdf, 150 dpi). Checked: read_invoice gives format
  'none', `pdftotext` finds no text, the page count is the original's.
Files: <out>/<derivative>/<source sha256[:16]>.pdf; <out>/derived.csv lists (path, source_sha256, derivative, sha256)
for scripts/llm_split.py, which adds them to split_v1.csv in their group's split. Failures are listed and skipped.
"""
import argparse
import csv
import hashlib
import io
import os
import struct
import subprocess
import sys

import duckdb
import img2pdf
import numpy as np
from PIL import Image

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
EXT = os.path.join(ROOT, "build/release/extension/erpl_edi/erpl_edi.duckdb_extension")
TOOL = os.path.join(ROOT, "rust/target/release/erpl-edi-llmtools")
HELPER_GLOB = "build/release/cargo"
SEED = 20261217
INVOICE_ATTACHMENTS = {"factur-x.xml", "zugferd-invoice.xml", "xrechnung.xml", "order-x.xml"}


def sha256_bytes(b):
    return hashlib.sha256(b).hexdigest()


def find_helper():
    for dp, _, fn in os.walk(os.path.join(ROOT, HELPER_GLOB)):
        if "erpl-edi-render-helper" in fn and os.access(os.path.join(dp, "erpl-edi-render-helper"), os.X_OK):
            return os.path.join(dp, "erpl-edi-render-helper")
    raise SystemExit("FAIL erpl-edi-render-helper not found under build/release/cargo (GEN=ninja make release)")


def record(tag, payload):
    return bytes([tag]) + struct.pack("<Q", len(payload)) + payload


def helper_pages(helper, pdf):
    """PNG pages of a PDF from the guarded helper's `pages` kind (frame.rs: ERPLH1 request, ERPLP1 answer)."""
    req = b"ERPLH1\n" + record(6, b"pages") + record(8, b"dpi=150\nmax_edge_px=2000\n") + record(7, pdf) + record(0, b"")
    p = subprocess.run([helper], input=req, capture_output=True, timeout=60)
    if p.returncode != 0:
        raise RuntimeError(f"helper exit {p.returncode}: {p.stderr.decode(errors='replace').strip()[:200]}")
    out = p.stdout
    if out[:7] != b"ERPLP1\n":
        raise RuntimeError("helper answer is not a page list")
    (n,), pos, pages = struct.unpack_from("<I", out, 7), 11, []
    for _ in range(n):
        (ln,) = struct.unpack_from("<Q", out, pos)
        pages.append(out[pos + 8:pos + 8 + ln])
        pos += 8 + ln
    return pages


def scan(helper, pdf, seed):
    rng = np.random.default_rng(seed)
    jpegs = []
    for png in helper_pages(helper, pdf):
        im = Image.open(io.BytesIO(png)).convert("L")
        a = np.asarray(im, dtype=np.float32) + rng.normal(0.0, 8.0, size=(im.height, im.width))
        im = Image.fromarray(np.clip(a, 0, 255).astype(np.uint8))
        angle = float(rng.uniform(-1.0, 1.0))
        im = im.rotate(angle, resample=Image.BICUBIC, expand=False, fillcolor=255)
        buf = io.BytesIO()
        im.save(buf, "JPEG", quality=60, dpi=(150, 150))
        jpegs.append(buf.getvalue())
    layout = img2pdf.get_fixed_dpi_layout_fun((150, 150))
    return img2pdf.convert(jpegs, layout_fun=layout, nodate=True, engine=img2pdf.Engine.internal), len(jpegs)


def pdftotext(path):
    return subprocess.run(["pdftotext", "-q", path, "-"], capture_output=True).stdout


def attachments(path):
    out = subprocess.run(["qpdf", "--list-attachments", path], capture_output=True, text=True).stdout
    names = []
    for line in out.splitlines():
        line = line.strip()
        if line and not line.startswith("No embedded files") and " -> " in line:
            names.append(line.split(" -> ")[0].strip())
    return names


def pages_of(path):
    out = subprocess.run(["qpdf", "--show-npages", path], capture_output=True, text=True)
    return int(out.stdout.strip()) if out.returncode in (0, 3) and out.stdout.strip().isdigit() else -1


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--split", default="test/data/llm/split_v1.csv")
    ap.add_argument("--part", choices=("tuning", "held"), default="tuning")
    ap.add_argument("--kinds", default="stripped,scan", help="comma list of stripped, scan")
    ap.add_argument("--out")
    a = ap.parse_args()
    a.out = a.out or ("build/llm-pilot/derived" if a.part == "tuning" else "build/llm-pilot/derived-held")
    kinds = set(a.kinds.split(","))
    if not kinds or not kinds <= {"stripped", "scan"}:
        raise SystemExit(f"FAIL --kinds {a.kinds}: a comma list of stripped, scan")
    out = os.path.join(ROOT, a.out)
    helper = find_helper()
    if not os.access(TOOL, os.X_OK):
        raise SystemExit("FAIL erpl-edi-llmtools missing: (cd rust && cargo build -p erpl-edi-llmtools --release)")
    with open(os.path.join(ROOT, a.split), newline="", encoding="utf-8") as f:
        rows = [r for r in csv.DictReader(f) if r["split"] == a.part and r["derivative"] == "original"]
    con = duckdb.connect(config={"allow_unsigned_extensions": "true"})
    con.execute(f"LOAD '{EXT}'")

    def fmt(path):
        return con.execute("SELECT format, status FROM read_invoice(?, ignore_errors := true)", [path]).fetchone()

    derived, problems, kept = [], [], []
    for kind in kinds:
        os.makedirs(os.path.join(out, kind), exist_ok=True)
    for r in rows:
        src = os.path.join(ROOT, r["path"])
        name = r["sha256"][:16] + ".pdf"
        if "stripped" in kinds:
            # stripped
            dst = os.path.join(out, "stripped", name)
            p = subprocess.run([TOOL, "strip", src, dst], capture_output=True, text=True)
            if p.returncode != 0:
                problems.append((r["path"], "stripped", p.stderr.strip()[:200]))
            else:
                left = attachments(dst)
                bad = [n for n in left if n.replace("\\", "/").rsplit("/", 1)[-1].lower() in INVOICE_ATTACHMENTS]
                f_ = fmt(dst)
                why = []
                if bad:
                    why.append(f"e-invoice attachment left: {bad}")
                if f_[0] != "none":
                    why.append(f"read_invoice format {f_[0]!r}")
                if pdftotext(src) != pdftotext(dst):
                    why.append("pdftotext text differs")
                if why:
                    problems.append((r["path"], "stripped", "; ".join(why)))
                    os.unlink(dst)
                else:
                    if left:
                        kept.append((r["path"], left))
                    derived.append({"path": os.path.relpath(dst, ROOT), "source_sha256": r["sha256"],
                                    "derivative": "stripped", "sha256": sha256_bytes(open(dst, "rb").read())})
        if "scan" in kinds:
            # scan
            dst = os.path.join(out, "scan", name)
            try:
                seed = int(hashlib.sha256(f"{SEED}:{r['sha256']}".encode()).hexdigest()[:16], 16)
                pdf, n = scan(helper, open(src, "rb").read(), seed)
                with open(dst, "wb") as f:
                    f.write(pdf)
                f_ = fmt(dst)
                why = []
                if f_[0] != "none":
                    why.append(f"read_invoice format {f_[0]!r}")
                if pdftotext(dst).strip():
                    why.append("pdftotext finds text")
                if n != pages_of(src):
                    why.append(f"{n} pages, original {pages_of(src)}")
                if why:
                    problems.append((r["path"], "scan", "; ".join(why)))
                    os.unlink(dst)
                else:
                    derived.append({"path": os.path.relpath(dst, ROOT), "source_sha256": r["sha256"],
                                    "derivative": "scan", "sha256": sha256_bytes(pdf)})
            except Exception as e:  # noqa: BLE001 - one failed file is reported, not fatal
                problems.append((r["path"], "scan", str(e)[:200]))
    derived.sort(key=lambda d: (d["derivative"], d["path"]))
    with open(os.path.join(out, "derived.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=["path", "source_sha256", "derivative", "sha256"], lineterminator="\n")
        w.writeheader()
        w.writerows(derived)
    n_s = sum(d["derivative"] == "stripped" for d in derived)
    n_c = sum(d["derivative"] == "scan" for d in derived)
    print(f"{a.part} originals {len(rows)}: stripped {n_s}, scan {n_c}, problems {len(problems)}")
    for path, kind, why in problems:
        print(f"  FAIL {kind} {path}: {why}")
    for path, left in kept:
        print(f"  NOTE stripped {path}: non-invoice attachments kept (sent with llm_input 'pdf'): {left}")


if __name__ == "__main__":
    sys.exit(main())
