# /// script
# requires-python = ">=3.10"
# dependencies = ["duckdb==2.0.1"]
# ///
"""The shared datazoo_ai secret's env provider (datazoo-ai-secret/include/datazoo_ai_secret.hpp).

PROVIDER env reads the service's variables once, at CREATE SECRET; its errors name the variable, never a value.
A process test because sqllogictest cannot set environment variables, and GEMINI_API_KEY may be set on a developer
machine (never in CI): every variable used here is set or removed explicitly, with dummy values.

    uv run --script scripts/test_datazoo_ai_secret.py [extension path]
"""
import os
import sys

import duckdb

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
EXT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
    ROOT, "build/release/extension/erpl_edi/erpl_edi.duckdb_extension")
DUMMY = "dzai-env-dummy-Q7w1"
failures = []


def check(name, cond, detail: object = ""):
    print(("PASS " if cond else "FAIL ") + name + ("" if cond else f": {detail}"))
    if not cond:
        failures.append(name)


def error_of(con, sql):
    try:
        con.execute(sql)
        return ""
    except Exception as e:
        return str(e)


def main():
    for var in ("GEMINI_API_KEY", "CLOUDFLARE_API_TOKEN", "CLOUDFLARE_ACCOUNT_ID"):
        os.environ.pop(var, None)
    con = duckdb.connect(config={"allow_unsigned_extensions": "true"})
    con.execute(f"LOAD '{EXT}'")

    e = error_of(con, "CREATE TEMPORARY SECRET g0 (TYPE datazoo_ai, PROVIDER env, SERVICE 'gemini')")
    check("env unset: CREATE fails naming GEMINI_API_KEY", "GEMINI_API_KEY" in e and "not set or empty" in e, e)

    os.environ["GEMINI_API_KEY"] = ""
    e = error_of(con, "CREATE TEMPORARY SECRET g0 (TYPE datazoo_ai, PROVIDER env, SERVICE 'gemini')")
    check("env empty: CREATE fails", "not set or empty" in e, e)

    os.environ["GEMINI_API_KEY"] = DUMMY
    e = error_of(con, "CREATE TEMPORARY SECRET g1 (TYPE datazoo_ai, PROVIDER env, SERVICE 'gemini')")
    check("env set: CREATE works", e == "", e)
    row = con.execute("SELECT provider, secret_string LIKE '%api_key=redacted%', secret_string LIKE ?, len(scope) || scope[1] "
                      "FROM duckdb_secrets() WHERE name = 'g1'", [f"%{DUMMY}%"]).fetchone()
    check("env secret: provider env, key redacted, default scope",
          row == ("env", True, False, "1https://generativelanguage.googleapis.com"), row)

    # read once at CREATE: changing the variable later does not change the secret; the secret serves llm := 'fallback'
    os.environ["GEMINI_API_KEY"] = "changed-later"
    n = con.execute("SELECT count(*) FROM read_invoice(?, llm := 'fallback')",
                    [os.path.join(ROOT, "test/data/committed/akretion/pdf/invoice_EN16931.pdf")]).fetchone()[0]
    check("env secret resolves for an LLM read (XML file: nothing sent)", n == 1, n)

    e = error_of(con, "CREATE TEMPORARY SECRET s1 (TYPE datazoo_ai, PROVIDER env, SERVICE 'systemone', "
                      "SCOPE 'http://127.0.0.1:9')")
    check("env provider for a service without variable fails", "has no environment variable" in e, e)

    os.environ["CLOUDFLARE_API_TOKEN"] = DUMMY
    e = error_of(con, "CREATE TEMPORARY SECRET c0 (TYPE datazoo_ai, PROVIDER env, SERVICE 'cloudflare')")
    check("cloudflare env needs CLOUDFLARE_ACCOUNT_ID too", "CLOUDFLARE_ACCOUNT_ID" in e, e)
    os.environ["CLOUDFLARE_ACCOUNT_ID"] = "acct-dummy-Z9"
    e = error_of(con, "CREATE TEMPORARY SECRET c1 (TYPE datazoo_ai, PROVIDER env, SERVICE 'cloudflare')")
    row = con.execute("SELECT secret_string LIKE '%account_id=redacted%', secret_string LIKE '%acct-dummy-Z9%' "
                      "FROM duckdb_secrets() WHERE name = 'c1'").fetchone()
    check("cloudflare env: key and account id redacted", e == "" and row == (True, False), (e, row))

    texts = [str(r) for r in con.execute("SELECT * FROM duckdb_secrets() WHERE name IN ('g1', 'c1')").fetchall()]
    check("no dummy value in duckdb_secrets()", not any(DUMMY in t or "acct-dummy-Z9" in t for t in texts))
    con.close()
    if failures:
        print(f"FAIL test_datazoo_ai_secret: {len(failures)} failed")
        sys.exit(1)
    print("ok   test_datazoo_ai_secret")


if __name__ == "__main__":
    main()
