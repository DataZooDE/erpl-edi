# /// script
# requires-python = ">=3.10"
# dependencies = ["duckdb==2.0.1"]
# ///
"""Cancellation end to end (crew review R-F6): Connection.interrupt() during a long read_document
stops the query promptly with DuckDB's interrupt error. It never turns into error rows, also not
under ignore_errors := true, and the scan does not go on to the next files. The same for
xades_verify over large signed documents (ADR 0009 crew F8): the canonicaliser polls the interrupt.

LLM extraction (ADR 0010, "CI replay"), against the loopback replay server with the fault files in
test/data/llm/faults/gemini (selected by llm_model): a stalled answer, a 429 asking for Retry-After: 60,
llm_concurrency := 1 over four stalled files, and a long page render in the guarded helper
(llm_input := 'images'). Each must end within 2 s of interrupt() with DuckDB's interrupt error and no
error row. The deadline variants (llm_timeout := 2) end as llm.timeout / llm.rate_limit error rows.

    uv run --script scripts/test_interrupt.py [extension path]
"""
import os
import subprocess
import sys
import tempfile
import threading
import time
import zlib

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


# ---- LLM extraction (ADR 0010) --------------------------------------------------------------------------------------

STRIPPED = os.path.join(ROOT, "test/data/committed/llm/invoice_EN16931-stripped.pdf")
DUMMY_KEY = "erpl-edi-replay-dummy-key"
LLM_STOP_LIMIT = 2.0  # seconds from interrupt() to the error (ADR 0010 "Interrupt")


def start_replay():
    p = subprocess.Popen([sys.executable, "-I", os.path.join(ROOT, "scripts/llm_replay.py"),
                          "--dir", os.path.join(ROOT, "test/data/llm")],
                         stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    line = p.stdout.readline().strip()
    if not line.startswith("LLM_REPLAY_PORT="):
        p.kill()
        raise SystemExit(f"FAIL replay server did not start: {line!r}")
    return p, int(line.split("=", 1)[1])


def llm_connection(port):
    con = duckdb.connect(config={"allow_unsigned_extensions": "true"})
    con.execute(f"LOAD '{EXT}'")
    con.execute(f"CREATE TEMPORARY SECRET llm_replay (TYPE datazoo_ai, SERVICE 'gemini', API_KEY '{DUMMY_KEY}', "
                f"SCOPE 'http://127.0.0.1:{port}')")
    return con


def slow_render_pdf(path):
    """A clean PDF without an e-invoice whose page images take far longer than a second in the helper: 20 pages, each
    filled with 9 000 overlapping page-sized curved shapes (5 operations each: 900 000 drawing operations in all, under
    the helper's limit of 1 000 000). Deterministic."""
    ops = []
    for i in range(9000):
        x, y = (i * 37) % 595, (i * 53) % 842
        ops.append(f"{x} 0 m 0 {y} 595 {842 - y} {595 - x} 842 c 595 {y} l h f")
    content = ("0.5 g\n" + "\n".join(ops) + "\n0 g BT /F1 12 Tf 72 72 Td (SLOW RENDER) Tj ET").encode()
    data = zlib.compress(content, 9)
    pages = 20
    objs = {1: b"<< /Type /Catalog /Pages 2 0 R >>",
            2: b"<< /Type /Pages /Kids [" + b" ".join(b"%d 0 R" % (10 + p) for p in range(pages)) +
               b"] /Count %d >>" % pages,
            3: b"<< /Length %d /Filter /FlateDecode >>\nstream\n" % len(data) + data + b"\nendstream",
            4: b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"}
    for p in range(pages):
        objs[10 + p] = (b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] "
                        b"/Resources << /Font << /F1 4 0 R >> >> /Contents 3 0 R >>")
    out = bytearray(b"%PDF-1.7\n%\xe2\xe3\xcf\xd3\n")
    offs = {}
    for n in sorted(objs):
        offs[n] = len(out)
        out += b"%d 0 obj\n" % n + objs[n] + b"\nendobj\n"
    xref = len(out)
    size = max(objs) + 1
    out += b"xref\n0 %d\n" % size
    for i in range(size):
        out += b"%010d 00000 n \n" % offs[i] if i in offs else b"0000000000 65535 f \n"
    out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (size, xref)
    with open(path, "wb") as f:
        f.write(bytes(out))


def run_llm_interrupt(port, sql, params, threads=4) -> str:
    """interrupt() after 1 s: DuckDB's interrupt error within LLM_STOP_LIMIT, never a result or an error row."""
    con = llm_connection(port)
    con.execute(f"SET threads = {threads}")
    outcome = {}

    def query():
        try:
            outcome["result"] = con.execute(sql, params).fetchall()
        except duckdb.InterruptException:
            outcome["interrupted"] = True
        except Exception as e:
            outcome["error"] = f"{type(e).__name__}: {e}"

    t = threading.Thread(target=query)
    t.start()
    time.sleep(1.0)
    if not t.is_alive():
        return f"query ended before the interrupt: {outcome}"
    t_interrupt = time.monotonic()
    con.interrupt()
    t.join(timeout=30)
    if t.is_alive():
        return "query still running 30 s after interrupt()"
    stop = time.monotonic() - t_interrupt
    con.close()
    if "result" in outcome:
        return f"query finished instead of being interrupted: {outcome['result']}"
    if "error" in outcome:
        return f"wrong error: {outcome['error']}"
    if stop > LLM_STOP_LIMIT:
        return f"interrupt took {stop:.2f} s (limit {LLM_STOP_LIMIT} s)"
    return ""


def run_llm_deadline(port, sql, params, rule, limit) -> str:
    """A deadline case: one error row with `rule` under ignore_errors, within `limit` seconds."""
    con = llm_connection(port)
    t0 = time.monotonic()
    try:
        rows = con.execute(sql, params).fetchall()
    except Exception as e:
        return f"query failed: {type(e).__name__}: {e}"
    took = time.monotonic() - t0
    con.close()
    if rows != [("error", rule)]:
        return f"rows {rows}, expected [('error', '{rule}')]"
    if took > limit:
        return f"took {took:.2f} s (limit {limit} s)"
    return ""


def llm_cases(tmp):
    server, port = start_replay()
    problems = []
    try:
        stalled = []
        for i in range(4):  # distinct paths, the same stripped invoice (the fault matches any document)
            path = os.path.join(tmp, f"stalled-{i}.pdf")
            os.symlink(STRIPPED, path)
            stalled.append(path)
        slow = os.path.join(tmp, "slow-render.pdf")
        slow_render_pdf(slow)
        q = "SELECT status, error.rule FROM read_invoice(?, llm := 'fallback', ignore_errors := true, llm_model := ?"
        cases = [
            ("a stalled answer", q + ")", [STRIPPED, "erpl-edi-replay-stall"], 4),
            ("a 429 with Retry-After: 60", q + ")", [STRIPPED, "erpl-edi-replay-429-wait60"], 4),
            ("llm_concurrency := 1 over four stalled files", q + ", llm_concurrency := 1)",
             [stalled, "erpl-edi-replay-stall"], 4),
            ("a long page render in the helper (llm_input := 'images')", q + ", llm_input := 'images')",
             [slow, "erpl-edi-replay-valid"], 4),
        ]
        for label, sql, params, threads in cases:
            problem = run_llm_interrupt(port, sql, params, threads)
            print(("FAIL" if problem else "ok  ") + f" interrupt stops read_invoice llm: {label}" +
                  (f": {problem}" if problem else ""))
            if problem:
                problems.append(label)
        deadlines = [
            ("stall, llm_timeout := 2 -> llm.timeout", q + ", llm_timeout := 2)",
             [STRIPPED, "erpl-edi-replay-stall"], "llm.timeout", 3.5),
            ("429 Retry-After: 1 on every attempt, llm_timeout := 2 -> llm.rate_limit", q + ", llm_timeout := 2)",
             [STRIPPED, "erpl-edi-replay-429-wait1"], "llm.rate_limit", 3.5),
            ("429 Retry-After: 60, llm_timeout := 2 -> llm.rate_limit at once", q + ", llm_timeout := 2)",
             [STRIPPED, "erpl-edi-replay-429-wait60"], "llm.rate_limit", 1.5),
            ("long page render, llm_timeout := 2 -> llm.timeout", q + ", llm_timeout := 2, llm_input := 'images')",
             [slow, "erpl-edi-replay-valid"], "llm.timeout", 3.5),
        ]
        for label, sql, params, rule, limit in deadlines:
            problem = run_llm_deadline(port, sql, params, rule, limit)
            print(("FAIL" if problem else "ok  ") + f" deadline: {label}" + (f": {problem}" if problem else ""))
            if problem:
                problems.append(label)
    finally:
        server.terminate()
        server.wait(timeout=10)
    return problems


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
    tmp = tempfile.mkdtemp(prefix="edi-interrupt-llm-")
    try:
        problems = llm_cases(tmp)
    finally:
        for n in os.listdir(tmp):
            os.unlink(os.path.join(tmp, n))
        os.rmdir(tmp)
    if problems:
        print(f"FAIL interrupt (llm): {len(problems)} case(s)")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
