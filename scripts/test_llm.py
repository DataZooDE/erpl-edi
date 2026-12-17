# /// script
# requires-python = ">=3.10"
# dependencies = ["duckdb==2.0.1"]
# ///
"""LLM extraction end to end (ADR 0010) against the loopback replay server (scripts/llm_replay.py).

The replay server answers from real provider responses recorded with `make llm-record`; nothing here
mocks our own code. Expected values come from the original invoice's factur-x.xml, read by hand
(test/data/committed/llm/README.md), never from our output.

    uv run --script scripts/test_llm.py [extension path]
"""
import json
import os
import subprocess
import sys
import urllib.request

import duckdb

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
EXT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
    ROOT, "build/release/extension/erpl_edi/erpl_edi.duckdb_extension")
STRIPPED = os.path.join(ROOT, "test/data/committed/llm/invoice_EN16931-stripped.pdf")
ORIGINAL = os.path.join(ROOT, "test/data/committed/akretion/pdf/invoice_EN16931.pdf")
DUMMY_KEY = "erpl-edi-replay-dummy-key"

failures = []


def check(name, cond, detail: object = ""):
    print(("PASS " if cond else "FAIL ") + name + ("" if cond else f": {detail}"))
    if not cond:
        failures.append(name)


def start_replay():
    p = subprocess.Popen([sys.executable, "-I", os.path.join(ROOT, "scripts/llm_replay.py"),
                          "--dir", os.path.join(ROOT, "test/data/llm")],
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    line = p.stdout.readline().strip()
    if not line.startswith("LLM_REPLAY_PORT="):
        p.kill()
        raise SystemExit(f"FAIL replay server did not start: {line!r} {p.stderr.read()}")
    return p, int(line.split("=", 1)[1])


def requests(port):
    with urllib.request.urlopen(f"http://127.0.0.1:{port}/__requests") as r:
        return json.load(r)["count"]


def reset(port):
    urllib.request.urlopen(urllib.request.Request(f"http://127.0.0.1:{port}/__reset", data=b"", method="POST"))


def connect(port, secret=True):
    con = duckdb.connect(config={"allow_unsigned_extensions": "true"})
    con.execute(f"LOAD '{EXT}'")
    if secret:
        con.execute(f"CREATE TEMPORARY SECRET llm_test (TYPE datazoo_ai, SERVICE 'gemini', API_KEY '{DUMMY_KEY}', "
                    f"SCOPE 'http://127.0.0.1:{port}')")
    return con


def main():
    server, port = start_replay()
    seen_text = []
    try:
        # Story 1: an accounts-payable clerk reads a PDF invoice that carries no XML. With an llm secret and
        # llm := 'fallback' it comes back as one row, status 'extracted', with the printed values.
        con = connect(port)
        try:
            row = con.execute(
                "SELECT format, container, status, number, issue_date::VARCHAR, seller.name, buyer.name, currency, "
                "totals.payable::VARCHAR, totals.tax::VARCHAR, len(lines), extraction.provider "
                "FROM read_invoice(?, llm := 'fallback')", [STRIPPED]).fetchall()
            seen_text.append(repr(row))
            check("story 1: one row", len(row) == 1, row)
            if row:
                r = row[0]
                check("story 1: format none, container pdf, status extracted", r[0:3] == ("none", "pdf", "extracted"), r[0:3])
                check("story 1: number, date, parties, currency as printed",
                      r[3:8] == ("F20260023", "2026-01-31", "LE FOURNISSEUR", "LE CLIENT", "EUR"), r[3:8])
                # totals are DECIMAL(19,4): 104.90 reads back as '104.9000'
                check("story 1: payable 104.90, tax 4.90", (r[8], r[9]) == ("104.9000", "4.9000"), r[8:10])
                check("story 1: three lines", r[10] == 3, r[10])
                check("story 1: provider gemini", r[11] == "gemini", r[11])
        except Exception as e:
            seen_text.append(str(e))
            check("story 1: extracted row", False, f"{type(e).__name__}: {e}")

        # Story 2: without llm := 'fallback' nothing leaves the machine and the row stays unrecognised.
        reset(port)
        row = con.execute("SELECT status FROM read_invoice(?)", [STRIPPED]).fetchall()
        check("story 2: no llm argument -> unrecognised, zero requests",
              row == [("unrecognised",)] and requests(port) == 0, (row, requests(port)))

        # Story 3: an invoice that has XML is never sent, also with llm := 'fallback'.
        reset(port)
        try:
            row = con.execute("SELECT status, extraction FROM read_invoice(?, llm := 'fallback')", [ORIGINAL]).fetchall()
            check("story 3: XML invoice read as ok, extraction NULL, zero requests",
                  row == [("ok", None)] and requests(port) == 0, (row, requests(port)))
        except Exception as e:
            check("story 3: XML invoice with llm", False, f"{type(e).__name__}: {e}")

        # Story 4: a mixed inbox booked with WHERE status = 'ok' never books an LLM row.
        reset(port)
        try:
            n = con.execute("SELECT count(*) FROM read_invoice(?, llm := 'fallback') WHERE status = 'ok'",
                            [[ORIGINAL, STRIPPED]]).fetchone()[0]
            check("story 4: status = 'ok' returns only the XML invoice", n == 1, n)
        except Exception as e:
            check("story 4: mixed inbox", False, f"{type(e).__name__}: {e}")
        con.close()

        # Story 5: llm := 'fallback' without an llm secret fails at bind with llm.config; zero requests.
        reset(port)
        con = connect(port, secret=False)
        try:
            con.execute("SELECT * FROM read_invoice(?, llm := 'fallback')", [STRIPPED]).fetchall()
            check("story 5: no secret is a bind error", False, "query succeeded")
        except Exception as e:
            seen_text.append(str(e))
            check("story 5: no secret is a bind error naming llm.config", "llm.config" in str(e), str(e))
        check("story 5: zero requests", requests(port) == 0, requests(port))
        con.close()
    finally:
        server.terminate()
        _, err = server.communicate(timeout=10)
        seen_text.append(err)

    check("the key appears in no result, error or server log", not any(DUMMY_KEY in t for t in seen_text))
    if failures:
        print(f"FAIL test_llm: {len(failures)} failed")
        sys.exit(1)
    print("ok   test_llm")


if __name__ == "__main__":
    main()
