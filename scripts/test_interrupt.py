# /// script
# requires-python = ">=3.10"
# dependencies = ["duckdb==2.0.1"]
# ///
"""Cancellation end to end (crew review R-F6): Connection.interrupt() during a long read_document
stops the query promptly with DuckDB's interrupt error. It never turns into error rows, also not
under ignore_errors := true, and the scan does not go on to the next files. The same for
xades_verify over large signed documents (ADR 0009 crew F8): the canonicaliser polls the interrupt.

    uv run --script scripts/test_interrupt.py [extension path]
"""
import os
import sys
import tempfile
import threading
import time

import duckdb

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
EXT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
    ROOT, "build/release/extension/erpl_edi/erpl_edi.duckdb_extension")
# A legitimate but slow workload: the 1.1 MB invoice with 10,000 namespaced elements, many times.
FILE = os.path.join(ROOT, "test/data/hostile/xml/long_ns_uri.xml")
COPIES = 20000


def run(ignore_errors: bool, files: list) -> str:
    con = duckdb.connect(config={"allow_unsigned_extensions": "true"})
    con.execute(f"LOAD '{EXT}'")
    con.execute("LOAD json")
    con.execute("SET threads = 2")
    outcome = {}

    def query():
        t0 = time.monotonic()
        try:
            rows = con.execute(
                "SELECT count(*), count(error) FROM read_document(?, ignore_errors := ?, include_raw := false)",
                [files, ignore_errors]).fetchone()
            outcome["result"] = rows
        except duckdb.InterruptException:
            outcome["interrupted"] = True
        except Exception as e:  # anything else is a failure of this test
            outcome["error"] = f"{type(e).__name__}: {e}"
        outcome["seconds"] = time.monotonic() - t0

    t = threading.Thread(target=query)
    t.start()
    time.sleep(1.0)
    t_interrupt = time.monotonic()
    con.interrupt()
    t.join(timeout=30)
    if t.is_alive():
        return "query still running 30 s after interrupt()"
    stop = time.monotonic() - t_interrupt
    if "result" in outcome:
        return f"query finished instead of being interrupted: {outcome['result']} (workload too small?)"
    if "error" in outcome:
        return f"wrong error: {outcome['error']}"
    if stop > 5.0:
        return f"interrupt took {stop:.1f} s to stop the scan"
    return ""


def run_xades() -> str:
    """xades_verify on 2 000 rows of a 4 MB signed request: minutes of work in one chunk."""
    with open(os.path.join(ROOT, "test/data/xades/positive/xmlsec-rsa.xml"), encoding="utf-8") as f:
        signed = f.read()
    at = signed.index("<Challenge>")
    big = signed[:at] + "<a x=\"1\">text</a>" * 200000 + signed[at:]
    con = duckdb.connect(config={"allow_unsigned_extensions": "true"})
    con.execute(f"LOAD '{EXT}'")
    con.execute("SET threads = 2")
    con.execute("CREATE TABLE docs AS SELECT ?::VARCHAR AS doc", [big])
    outcome = {}

    def query():
        try:
            outcome["result"] = con.execute(
                "SELECT count(*) FROM docs, range(2000) WHERE xades_verify(doc || repeat(' ', range::INT % 2)).intact"
            ).fetchone()
        except duckdb.InterruptException:
            outcome["interrupted"] = True
        except Exception as e:
            outcome["error"] = f"{type(e).__name__}: {e}"

    t = threading.Thread(target=query)
    t.start()
    time.sleep(1.0)
    t_interrupt = time.monotonic()
    con.interrupt()
    t.join(timeout=60)
    if t.is_alive():
        return "query still running 60 s after interrupt()"
    stop = time.monotonic() - t_interrupt
    if "result" in outcome:
        return f"query finished instead of being interrupted: {outcome['result']}"
    if "error" in outcome:
        return f"wrong error: {outcome['error']}"
    if stop > 5.0:
        return f"interrupt took {stop:.1f} s to stop xades_verify"
    return ""


def main() -> int:
    # distinct paths (the reader de-duplicates a list): symlinks to the same file
    tmp = tempfile.mkdtemp(prefix="edi-interrupt-")
    files = []
    for i in range(COPIES):
        path = os.path.join(tmp, f"{i:05d}.xml")
        os.symlink(FILE, path)
        files.append(path)
    for ignore in (False, True):
        problem = run(ignore, files)
        label = f"ignore_errors := {str(ignore).lower()}"
        if problem:
            print(f"FAIL interrupt ({label}): {problem}")
            return 1
        print(f"ok   interrupt stops read_document ({label})")
    for f in files:
        os.unlink(f)
    os.rmdir(tmp)
    problem = run_xades()
    if problem:
        print(f"FAIL interrupt (xades_verify): {problem}")
        return 1
    print("ok   interrupt stops xades_verify")
    return 0


if __name__ == "__main__":
    sys.exit(main())
