# /// script
# requires-python = ">=3.10"
# dependencies = ["duckdb==2.0.1"]
# ///
"""Record real provider responses for CI replay (ADR 0010, "CI replay"; `make llm-record`).

    GEMINI_API_KEY=… uv run --script scripts/llm_record.py <extension> [file.pdf …]

Starts scripts/llm_replay.py in record mode (it forwards to the provider's fixed https origin and writes
test/data/llm/recordings/gemini/<key>.json) and reads each file once with read_invoice(…, llm := 'fallback')
through it. Only files under test/data/committed or test/data/external are accepted: nothing else may be sent
to a provider from here. The key is read from the environment inside this process, handed to DuckDB in the
CREATE SECRET statement and to nobody else; it is never printed (every line printed is scrubbed of it).
"""
import json
import os
import subprocess
import sys

import duckdb

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
ALLOWED = [os.path.join(ROOT, "test", "data", "committed"), os.path.join(ROOT, "test", "data", "external")]
DEFAULT_INPUT = os.path.join(ROOT, "test/data/committed/llm/invoice_EN16931-stripped.pdf")
PROVIDER = "gemini"
KEY_ENV = "GEMINI_API_KEY"


def allowed(path):
    real = os.path.realpath(path)
    return os.path.isfile(real) and any(os.path.commonpath([real, a]) == a for a in ALLOWED)


def main():
    if len(sys.argv) < 2:
        raise SystemExit("usage: llm_record.py <extension> [file.pdf …]")
    ext, inputs = sys.argv[1], [os.path.abspath(p) for p in sys.argv[2:]] or [DEFAULT_INPUT]
    bad = [p for p in inputs if not allowed(p)]
    if bad:
        raise SystemExit(f"FAIL llm-record sends only files under test/data/committed or test/data/external; refused: {bad}")
    key = os.environ.get(KEY_ENV, "")
    if not key:
        raise SystemExit(f"FAIL llm-record needs {KEY_ENV} in the environment")

    def say(text):
        print(str(text).replace(key, "***"), flush=True)

    env = dict(os.environ, LLM_RECORD_ALLOW="1")
    env.pop(KEY_ENV, None)  # the recorder takes the key from the request header only
    server = subprocess.Popen([sys.executable, "-I", os.path.join(ROOT, "scripts/llm_replay.py"),
                               "--dir", os.path.join(ROOT, "test/data/llm"), "--record", "--upstream", PROVIDER],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
    failed = 0
    err = ""
    try:
        line = server.stdout.readline().strip()
        if not line.startswith("LLM_REPLAY_PORT="):
            raise SystemExit(f"FAIL recorder did not start: {line!r}")
        port = int(line.split("=", 1)[1])
        con = duckdb.connect(config={"allow_unsigned_extensions": "true"})
        con.execute(f"LOAD '{ext}'")
        quoted = key.replace("'", "''")
        try:
            con.execute(f"CREATE TEMPORARY SECRET llm_record (TYPE datazoo_ai, SERVICE '{PROVIDER}', "
                        f"API_KEY '{quoted}', SCOPE 'http://127.0.0.1:{port}')")
        except Exception as e:  # never echo the statement
            raise SystemExit("FAIL CREATE SECRET: " + str(e).replace(key, "***"))
        for path in inputs:
            row = con.execute(
                "SELECT status, error.rule, error.message, number, issue_date::VARCHAR, seller.name, buyer.name, "
                "currency, totals.payable::VARCHAR, totals.tax::VARCHAR, len(lines), "
                "list_transform(warnings, lambda w: w.rule) "
                "FROM read_invoice(?, llm := 'fallback', ignore_errors := true)", [path]).fetchone()
            failed += row[0] != "extracted"
            say(f"{os.path.relpath(path, ROOT)}: {row}")
        con.close()
    finally:
        server.terminate()
        _, err = server.communicate(timeout=10)
        for line in err.splitlines():
            say(line)
    # Only status 200 may be kept (the recorder refuses the rest; this is the second line of defence): a recording
    # with any other status is deleted, and the run fails loudly, so a spending-cap 429 is never committed.
    refused = [line for line in err.splitlines() if "REFUSED recording" in line]
    rec_dir = os.path.join(ROOT, "test", "data", "llm", "recordings", PROVIDER)
    for name in sorted(os.listdir(rec_dir)) if os.path.isdir(rec_dir) else []:
        path = os.path.join(rec_dir, name)
        try:
            with open(path, encoding="utf-8") as f:
                status = json.load(f).get("status")
        except (OSError, ValueError, AttributeError):
            status = None
        if status != 200:
            os.unlink(path)
            refused.append(f"recordings/{PROVIDER}/{name}: status {status}, deleted")
    if refused:
        for line in refused:
            say("FAIL " + line)
        raise SystemExit(f"FAIL llm-record: {len(refused)} answer(s) were not HTTP 200 and are not kept; nothing to "
                         f"commit from them (a 429 is often the provider's spending cap)")
    if failed:
        raise SystemExit(f"FAIL llm-record: {failed} file(s) not extracted")
    say("ok   llm-record")


if __name__ == "__main__":
    main()
