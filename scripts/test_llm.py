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
import re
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
# test/data/llm/faults/gemini/valid_answer.json: a hand-written answer with the values printed on the stripped
# invoice's page, served for this model and any document (not a recording).
VALID = "erpl-edi-replay-valid"
HUGE = os.path.join(ROOT, "test/data/hostile/pdf_render/huge_mediabox.pdf")      # text "HUGE PAGE 4711"
MANY = os.path.join(ROOT, "test/data/hostile/pdf_render/many_pages.pdf")         # 1000 pages
BOMB = os.path.join(ROOT, "test/data/hostile/pdf_render/image_bomb.pdf")         # a 50 000 x 50 000 image
NO_PAGES = os.path.join(ROOT, "test/data/hostile/pdf/plain.pdf")                 # a clean PDF with /Count 0


def pdf_with_pages(path, n, text=True):
    """A plain PDF of n pages, each with the text "Page i" (no e-invoice); text=False: blank pages, no text layer."""
    objs = {1: b"<< /Type /Catalog /Pages 2 0 R >>",
            2: b"<< /Type /Pages /Kids [" + b" ".join(b"%d 0 R" % (10 + 2 * i) for i in range(n)) +
               b"] /Count %d >>" % n,
            3: b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"}
    for i in range(n):
        content = b"BT /F1 24 Tf 72 720 Td (Page %d) Tj ET" % (i + 1) if text else b"0 0 1 rg 72 72 200 200 re f"
        objs[10 + 2 * i] = (b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Resources << /Font << /F1 3 0 R"
                            b" >> >> /Contents %d 0 R >>" % (11 + 2 * i))
        objs[11 + 2 * i] = b"<< /Length %d >>\nstream\n" % len(content) + content + b"\nendstream"
    out = bytearray(b"%PDF-1.7\n")
    offs = {}
    for k in sorted(objs):
        offs[k] = len(out)
        out += b"%d 0 obj\n" % k + objs[k] + b"\nendobj\n"
    xref, size = len(out), max(objs) + 1
    out += b"xref\n0 %d\n" % size
    for i in range(size):
        out += b"%010d 00000 n \n" % offs[i] if i in offs else b"0000000000 65535 f \n"
    out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (size, xref)
    with open(path, "wb") as f:
        f.write(bytes(out))
# ADR 0010 decision 9: field_confidence keys are map.value locations, 1-based indexes
KEY_GRAMMAR = re.compile(r"^[a-z_]+(\[[1-9][0-9]*\])?(\.[a-z_]+(\[[1-9][0-9]*\])?)*$")
META_COLUMNS = {"filename", "document_index", "status", "format", "syntax", "container", "version", "profile",
                "warnings", "error", "extraction"}
BOOKING = ["number", "issue_date", "seller.name", "seller.vat_id", "currency", "totals.tax", "totals.payable"]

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


def request_log(port):
    with urllib.request.urlopen(f"http://127.0.0.1:{port}/__requests") as r:
        return json.load(r)["requests"]


def sha256_file(path):
    import hashlib
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def iban_valid(iban):
    """ISO 13616 mod 97, written here independently of the extension."""
    s = iban.replace(" ", "").upper()
    s = s[4:] + s[:4]
    return int("".join(str(int(c, 36)) for c in s)) % 97 == 1


def leaves(value, path, out):
    """Non-NULL leaves of a row's invoice columns as map.value locations (1-based list indexes)."""
    if value is None:
        return
    if isinstance(value, dict):
        for k, v in value.items():
            leaves(v, f"{path}.{k}" if path else k, out)
    elif isinstance(value, list):
        for i, v in enumerate(value, 1):
            leaves(v, f"{path}[{i}]", out)
    else:
        out.add(path)


def extracted_row(con, path, **args):
    extra = "".join(f", {k} := {v!r}" if isinstance(v, str) else f", {k} := {v}" for k, v in args.items())
    cur = con.execute(f"SELECT * FROM read_invoice(?, llm := 'fallback', ignore_errors := true{extra})", [path])
    names = [d[0] for d in cur.description]
    rows = cur.fetchall()
    return [dict(zip(names, r)) for r in rows]


def warnings_of(row, rule):
    return [w for w in (row["warnings"] or []) if w["rule"] == rule]


def connect(port, secret=True, services=("gemini",)):
    con = duckdb.connect(config={"allow_unsigned_extensions": "true"})
    con.execute(f"LOAD '{EXT}'")
    if secret:
        for service in services:
            name = "llm_test" if service == "gemini" else f"llm_{service}"
            con.execute(f"CREATE TEMPORARY SECRET {name} (TYPE datazoo_ai, SERVICE '{service}', API_KEY '{DUMMY_KEY}', "
                        f"SCOPE 'http://127.0.0.1:{port}')")
    return con


# Values printed on the stripped invoice's page, read by hand (test/data/committed/llm/README.md): number, issue date,
# seller, buyer, currency, amount due and VAT total (DECIMAL(19,4)), number of lines.
PRINTED = ("F20260023", "2026-01-31", "LE FOURNISSEUR", "LE CLIENT", "EUR", "104.9000", "4.9000", 3)
PRINTED_SQL = ("number, issue_date::VARCHAR, seller.name, buyer.name, currency, totals.payable::VARCHAR, "
               "totals.tax::VARCHAR, len(lines)")
FIELDS = ("number", "issue_date", "seller.name", "buyer.name", "currency", "totals.payable", "totals.tax", "lines")


def compare_printed(label, got):
    """One check per value, so a wrong value of the live model is named, never hidden by changing the expectation."""
    for field, want, have in zip(FIELDS, PRINTED, got):
        check(f"{label}: {field} as printed ({want!r})", have == want, have)


def openai_stories(port, seen_text):
    """ADR 0010 step 4: the same stories with SERVICE 'openai' (Responses API, gpt-6.1-terra), answered from
    test/data/llm/recordings/openai (live answers, `make llm-record PROVIDER=openai`) and faults/openai."""
    reset(port)
    con = connect(port, services=("openai",))
    # Story 10: the clerk's PDF without XML, read by OpenAI from the whole file.
    try:
        rows = con.execute(f"SELECT format, container, status, extraction.provider, extraction.model, {PRINTED_SQL}, "
                           "error FROM read_invoice(?, llm := 'fallback', ignore_errors := true)", [STRIPPED]).fetchall()
        seen_text.append(repr(rows))
        check("story 10 (openai, pdf): one row", len(rows) == 1, rows)
        r = rows[0]
        check("story 10 (openai, pdf): format none, container pdf, status extracted",
              r[0:3] == ("none", "pdf", "extracted"), (r[0:3], r[-1]))
        check("story 10 (openai, pdf): provider openai, model gpt-6.1-terra", r[3:5] == ("openai", "gpt-6.1-terra"),
              r[3:5])
        compare_printed("story 10 (openai, pdf)", r[5:13])
        log = request_log(port)
        check("story 10 (openai, pdf): one request to /v1/responses with the whole PDF",
              len(log) == 1 and log[0]["provider"] == "openai" and log[0]["path"] == "/v1/responses" and
              log[0]["parts"].get("input[0].content[0].input_file") == sha256_file(STRIPPED),
              [(e.get("provider"), e.get("path"), e.get("outcome")) for e in log])
    except Exception as e:
        seen_text.append(str(e))
        check("story 10 (openai, pdf): extracted row", False, f"{type(e).__name__}: {e}")

    # Story 11: llm_input := 'images': page images plus the text layer, never the PDF.
    reset(port)
    try:
        rows = con.execute(f"SELECT status, extraction.provider, extraction.model, {PRINTED_SQL}, error "
                           "FROM read_invoice(?, llm := 'fallback', llm_input := 'images', ignore_errors := true)",
                           [STRIPPED]).fetchall()
        seen_text.append(repr(rows))
        r = rows[0]
        check("story 11 (openai, images): status extracted, provider openai, model gpt-6.1-terra",
              r[0:3] == ("extracted", "openai", "gpt-6.1-terra"), (r[0:3], r[-1]))
        compare_printed("story 11 (openai, images)", r[3:11])
        log = request_log(port)
        parts = log[0]["parts"] if log else {}
        check("story 11 (openai, images): one request, one input_image, two input_text, no PDF",
              len(log) == 1 and sum(k.endswith(".input_image") for k in parts) == 1 and
              sum(k.endswith(".input_text") for k in parts) == 2 and sha256_file(STRIPPED) not in parts.values(),
              sorted(parts))
    except Exception as e:
        seen_text.append(str(e))
        check("story 11 (openai, images): extracted row", False, f"{type(e).__name__}: {e}")

    # Stories 12-15: what goes wrong at OpenAI, from hand-written fault files citing its documentation.
    for story, model, rule, text, n in [
        ("story 12 (openai): a refused key", "erpl-edi-replay-openai-401", "llm.auth", "HTTP 401 invalid_api_key", 1),
        ("story 13 (openai): no quota left is llm.quota, not retried", "erpl-edi-replay-openai-quota", "llm.quota",
         "insufficient_quota", 1),
        ("story 14 (openai): a refusal", "erpl-edi-replay-openai-refusal", "llm.refused", "refused", 1),
        ("story 15 (openai): cut off at the output limit", "erpl-edi-replay-openai-incomplete", "llm.truncated",
         "max_output_tokens", 1),
    ]:
        reset(port)
        try:
            r = extracted_row(con, STRIPPED, llm_model=model)[0]
            e = r["error"] or {}
            seen_text.append(repr(e))
            check(f"{story}: error row {rule}, '{text}' named, {n} request(s)",
                  r["status"] == "error" and e.get("rule") == rule and e.get("kind") == "llm" and
                  text in e.get("message", "") and requests(port) == n,
                  (r["status"], e, requests(port)))
        except Exception as ex:
            check(story, False, f"{type(ex).__name__}: {ex}")
    reset(port)
    r = extracted_row(con, STRIPPED, llm_model="erpl-edi-replay-openai-quota")[0]
    check("story 13 (openai): the quota message says what to do and never quotes the provider",
          "credit" in r["error"]["message"] and "billing details" not in r["error"]["message"], r["error"])
    con.close()

    # Story 16: secrets of both services and no llm_secret is a bind error (which provider receives the files is
    # never guessed); naming one picks it.
    reset(port)
    con = connect(port, services=("gemini", "openai"))
    try:
        con.execute("SELECT * FROM read_invoice(?, llm := 'fallback')", [STRIPPED]).fetchall()
        check("story 16: gemini and openai secrets without llm_secret is a bind error", False, "query succeeded")
    except Exception as e:
        seen_text.append(str(e))
        check("story 16: gemini and openai secrets without llm_secret is a bind error asking for llm_secret",
              "llm.config" in str(e) and "llm_secret" in str(e) and "llm_test" in str(e) and "llm_openai" in str(e),
              str(e))
    check("story 16: zero requests", requests(port) == 0, requests(port))
    try:
        r = con.execute("SELECT status, extraction.provider FROM read_invoice(?, llm := 'fallback', "
                        "llm_secret := 'llm_openai', ignore_errors := true)", [STRIPPED]).fetchall()
        check("story 16: llm_secret := 'llm_openai' sends to OpenAI only",
              r == [("extracted", "openai")] and [e["provider"] for e in request_log(port)] == ["openai"],
              (r, request_log(port)))
    except Exception as e:
        check("story 16: llm_secret picks openai", False, f"{type(e).__name__}: {e}")
    con.close()


def scan_stories(port, tmp, seen_text):
    """Crew review F3, F6, F7, F17: what stops a scan, what is quota, what is never 'extracted'."""
    third = os.path.join(tmp, "two-pages.pdf")
    pdf_with_pages(third, 2)
    files = [STRIPPED, HUGE, third]
    # Story 17: a configuration failure costs one request per query, not one per file (F6). Three PDFs against a
    # refused key: the first file's request is the only one; the others fail at once with the same rule.
    for story, services, model, rule in [
        ("story 17 (openai): a refused key", ("openai",), "erpl-edi-replay-openai-401", "llm.auth"),
        ("story 18 (gemini): an unknown model is llm.model", ("gemini",), "erpl-edi-replay-no-such-model", "llm.model"),
        ("story 19 (gemini): the spending cap is llm.quota", ("gemini",), "erpl-edi-replay-spend-cap", "llm.quota"),
        ("story 20 (openai): no quota left", ("openai",), "erpl-edi-replay-openai-quota", "llm.quota"),
    ]:
        reset(port)
        con = connect(port, services=services)
        try:
            rows = con.execute("SELECT filename, status, error FROM read_invoice(?, llm := 'fallback', "
                               "ignore_errors := true, llm_model := ?) ORDER BY filename", [files, model]).fetchall()
            seen_text.append(repr(rows))
            rules = [(r[1], (r[2] or {}).get("rule")) for r in rows]
            skipped = [r for r in rows if "(not sent: an earlier file got " + rule + ")" in (r[2] or {}).get("message", "")]
            check(f"{story}: three error rows {rule}", rules == [("error", rule)] * 3, rules)
            check(f"{story}: exactly one request", requests(port) == 1, requests(port))
            check(f"{story}: the two other files say they were not sent because of {rule}", len(skipped) == 2,
                  [(r[2] or {}).get("message") for r in rows])
        except Exception as e:
            check(story, False, f"{type(e).__name__}: {e}")
        con.close()
    # Story 21: the spending cap is not retried and its message says what to do (F7).
    reset(port)
    con = connect(port)
    r = extracted_row(con, STRIPPED, llm_model="erpl-edi-replay-spend-cap")[0]
    e = r["error"] or {}
    check("story 21: spending cap -> llm.quota after one request, names the secret, never quotes the provider",
          e.get("rule") == "llm.quota" and requests(port) == 1 and "credit" in e.get("message", "") and
          "llm_test" in e.get("message", "") and "spending cap" not in e.get("message", ""), (e, requests(port)))
    # Story 22: an answer without document_kind ({}) is llm.schema, never 'extracted' (F3).
    reset(port)
    r = extracted_row(con, STRIPPED, llm_model="erpl-edi-replay-empty")[0]
    e = r["error"] or {}
    check("story 22: the answer {} -> error row llm.schema, not extracted",
          r["status"] == "error" and e.get("rule") == "llm.schema" and "document_kind" in e.get("message", ""),
          (r["status"], e))
    # Story 23: a stalled provider: the timeout names the configured value and what to do (F17).
    reset(port)
    r = extracted_row(con, STRIPPED, llm_model="erpl-edi-replay-stall", llm_timeout=1)[0]
    e = r["error"] or {}
    check("story 23: llm_timeout := 1 -> llm.timeout naming 'llm_timeout = 1 s' and the next step",
          e.get("rule") == "llm.timeout" and "llm_timeout = 1 s (1 attempt)" in e.get("message", "") and
          "raise llm_timeout or lower llm_concurrency" in e.get("message", ""), e)
    con.close()


def schema_matches_catalogue():
    """F16: every leaf of the response schema the model is given (the reviewed snapshot, which the core tests pin to
    the code) is a column of edi_invoice in erpl_edi_model() with the same type."""
    with open(os.path.join(ROOT, "test/data/llm/snapshots/gemini_schema_invoice_v2.json")) as f:
        schema = json.load(f)
    found = {}

    def walk(node, path):
        if node.get("type") == "object":
            for k, v in node["properties"].items():
                walk(v, f"{path}.{k}" if path else k)
        elif node.get("type") == "array" and node["items"].get("type") == "object":
            walk(node["items"], path + "[]")
        elif node.get("type") == "array":
            found[path] = "VARCHAR[]"
        else:
            d = node.get("description", "")
            found[path] = ("DECIMAL" if "Plain decimal" in d else "DATE" if "As YYYY-MM-DD" in d
                           else "BOOLEAN" if '"true" or "false"' in d else "VARCHAR")
    walk(schema, "")
    found.pop("document_kind")
    found.pop("other_taxes")  # invoice-v2: an answer about the totals, no model field
    con = duckdb.connect(config={"allow_unsigned_extensions": "true"})
    con.execute(f"LOAD '{EXT}'")
    catalogue = dict(con.execute("SELECT path, type FROM erpl_edi_model() WHERE class = 'invoice'").fetchall())
    con.close()
    wrong = {p: (t, catalogue.get(p)) for p, t in found.items()
             if p not in catalogue or not (catalogue[p] == t or (t == "DECIMAL" and catalogue[p].startswith("DECIMAL(")))}
    check(f"the {len(found)} schema paths are edi_invoice columns of the same type (erpl_edi_model())",
          len(found) == 62 and not wrong, wrong)


def main():
    import tempfile
    tmp = tempfile.mkdtemp(prefix="erpl-llm-test-")
    global twenty_one
    twenty_one = os.path.join(tmp, "twenty-one-pages.pdf")
    pdf_with_pages(twenty_one, 21)
    global blank
    blank = os.path.join(tmp, "blank.pdf")
    pdf_with_pages(blank, 1, text=False)
    schema_matches_catalogue()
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

        # Story 6: the clerk sees how sure each value is. The stripped invoice with an answer that holds the printed
        # values: every value is found in the PDF's text layer (read in the guarded helper), the totals add up, so the
        # booking fields are 1.0; the BIC "BIC_MONCOMPTE" is printed but no BIC (ISO 9362), so it is halved and gets
        # llm.low_confidence. field_confidence has one key per non-NULL value, in the map.value grammar.
        reset(port)
        con = connect(port)
        try:
            rows = extracted_row(con, STRIPPED, llm_model=VALID)
            check("story 6: one extracted row", len(rows) == 1 and rows[0]["status"] == "extracted",
                  [(r["status"], r["error"]) for r in rows])
            r = rows[0]
            ex = r["extraction"]
            fc = ex["field_confidence"]
            check("story 6: values as printed", (r["number"], str(r["totals"]["payable"]), r["seller"]["name"]) ==
                  ("F20260023", "104.9000", "LE FOURNISSEUR"), (r["number"], r["totals"]["payable"]))
            check("story 6: document confidence 1.0 (every booking field on the page, totals consistent)",
                  ex["confidence"] == 1.0, ex["confidence"])
            check("story 6: booking fields 1.0", all(fc.get(k) == 1.0 for k in BOOKING),
                  {k: fc.get(k) for k in BOOKING})
            bad_keys = [k for k in fc if not KEY_GRAMMAR.match(k)]
            check("story 6: every key is a map.value location", not bad_keys and len(fc) > 50, (bad_keys, len(fc)))
            values = set()
            leaves({k: v for k, v in r.items() if k not in META_COLUMNS}, "", values)
            check("story 6: every non-NULL value has a confidence", values <= set(fc), sorted(values - set(fc)))
            check("story 6: every key is a non-NULL value or 0 (map.value rejected it)",
                  all(k in values or fc[k] == 0 for k in fc), sorted(k for k in fc if k not in values and fc[k] != 0))
            check("story 6: no llm.not_on_page (everything is printed)", warnings_of(r, "llm.not_on_page") == [],
                  warnings_of(r, "llm.not_on_page"))
            check("story 6: BIC_MONCOMPTE is no BIC: 0.5 and llm.low_confidence",
                  fc.get("payment.accounts[1].bic") == 0.5 and
                  [w["location"] for w in warnings_of(r, "llm.low_confidence")] ==
                  ["payment.accounts[1].bic"] + (["payment.accounts[1].iban"]
                                                 if not iban_valid("FR20 1254 2547 2569 8542 5874 698") else []),
                  (fc.get("payment.accounts[1].bic"), warnings_of(r, "llm.low_confidence")))
            low = [w for w in warnings_of(r, "llm.low_confidence")]
            check("story 6: llm.low_confidence is a warning of kind llm",
                  all((w["severity"], w["kind"]) == ("warning", "llm") for w in low), low)
            # llm_min_confidence := 0.4: the halved BIC is no longer reported
            r = extracted_row(con, STRIPPED, llm_model=VALID, llm_min_confidence=0.4)[0]
            check("story 6: llm_min_confidence := 0.4 drops the warning at 0.5",
                  warnings_of(r, "llm.low_confidence") == [], warnings_of(r, "llm.low_confidence"))
            log = request_log(port)
            check("story 6: llm_input 'pdf' sends the whole file", len(log) == 2 and all(
                  sha256_file(STRIPPED) in e["parts"].values() for e in log), [sorted(e["parts"]) for e in log])

            # Story 7: values that are not on the page. The same answer for a PDF whose only text is "HUGE PAGE 4711":
            # each printed value is capped at 0.5 with the info llm.not_on_page, and is below the threshold.
            r = extracted_row(con, HUGE, llm_model=VALID)[0]
            fc = r["extraction"]["field_confidence"] or {}
            nop = {w["location"] for w in warnings_of(r, "llm.not_on_page")}
            check("story 7: extracted, number not on the page: 0.5, llm.not_on_page (info) and llm.low_confidence",
                  r["status"] == "extracted" and fc.get("number") == 0.5 and "number" in nop and
                  all(w["severity"] == "info" for w in warnings_of(r, "llm.not_on_page")) and
                  "number" in {w["location"] for w in warnings_of(r, "llm.low_confidence")},
                  (r["status"], r["error"], fc.get("number"), sorted(nop)[:5]))
            check("story 7: coded values are not looked up on the page (currency 1.0)", fc.get("currency") == 1.0,
                  fc.get("currency"))
            check("story 7: document confidence 0.5", r["extraction"]["confidence"] == 0.5, r["extraction"]["confidence"])
            doc = [w for w in warnings_of(r, "llm.low_confidence") if w["location"] is None]
            check("story 7: one document-level llm.low_confidence (location NULL) naming the lowest booking field",
                  len(doc) == 1 and doc[0]["message"].startswith("document confidence 0.50 is below llm_min_confidence 0.80")
                  and "lowest booking field: number" in doc[0]["message"], doc)

            # Story 8: bounds before sending (ADR 0010 decision 6). With llm_input 'pdf' the text layer is read
            # first; a PDF the helper refuses for a limit is never sent: llm.limit with its cause, zero requests.
            reset(port)
            for label, path, args, cause, text in [
                ("a PDF without pages", NO_PAGES, {}, "pages", "the PDF has no pages"),
                ("21 pages, llm_max_pages 20", twenty_one, {}, "pages", "21 pages"),
                ("1000 pages", MANY, {}, "pages", "1000 pages"),
                ("an image bomb", BOMB, {}, "image", "50000 x 50000"),
                ("21 pages as images", twenty_one, {"llm_input": "images"}, "pages", "21 pages"),
                ("no pages as images", NO_PAGES, {"llm_input": "images"}, "pages", "the PDF has no pages"),
            ]:
                r = extracted_row(con, path, llm_model=VALID, **args)[0]
                e = r["error"] or {}
                check(f"story 8: {label} -> llm.limit (cause: {cause}) before any request",
                      r["status"] == "error" and e.get("rule") == "llm.limit" and f"cause: {cause}" in e.get("message", "")
                      and text in e.get("message", "") and requests(port) == 0, (r["status"], e, requests(port)))
            r = extracted_row(con, twenty_one, llm_model=VALID, llm_max_pages=21)[0]
            check("story 8: the same 21 pages with llm_max_pages := 21 are sent once and extracted",
                  r["status"] == "extracted" and requests(port) == 1 and warnings_of(r, "llm.no_text") == [],
                  (r["status"], r["error"], requests(port)))
        except Exception as e:
            check("stories 6-8: confidence", False, f"{type(e).__name__}: {e}")

        # Story 9: llm_input := 'images' sends page images and the text layer, nothing else of the file.
        reset(port)
        try:
            rows = extracted_row(con, STRIPPED, llm_model=VALID, llm_input="images")
            r = rows[0]
            log = request_log(port)
            parts = log[0]["parts"] if log else {}
            images = [k for k in parts if k.endswith(".inline_image")]
            documents = [k for k in parts if k.endswith(".inline_data")]
            texts = [k for k in parts if k.endswith(".text")]
            check("story 9: extracted from the page image, confidence 1.0",
                  r["status"] == "extracted" and r["extraction"]["confidence"] == 1.0 and r["number"] == "F20260023",
                  (r["status"], r["error"], r["extraction"]))
            check("story 9: one request with one page image and two text parts (text layer, instruction)",
                  len(log) == 1 and len(images) == 1 and not documents and len(texts) == 2, sorted(parts))
            check("story 9: the PDF itself is not sent", sha256_file(STRIPPED) not in parts.values(), sorted(parts))
            # More pages than llm_max_pages, an image bomb: error rows llm.limit with their cause; nothing is sent.
            reset(port)
            r = extracted_row(con, MANY, llm_model=VALID, llm_input="images")[0]
            check("story 9: 1000 pages -> llm.limit (cause: pages), nothing sent",
                  r["status"] == "error" and r["error"]["rule"] == "llm.limit" and
                  "cause: pages" in r["error"]["message"] and requests(port) == 0, (r["error"], requests(port)))
            r = extracted_row(con, MANY, llm_model=VALID, llm_input="images", llm_max_pages=1000)[0]
            check("story 9: llm_max_pages := 1000 -> the next limit (cause: pixels)",
                  r["status"] == "error" and r["error"]["rule"] == "llm.limit" and
                  "cause: pixels" in r["error"]["message"] and requests(port) == 0, (r["error"], requests(port)))
            r = extracted_row(con, BOMB, llm_model=VALID, llm_input="images")[0]
            check("story 9: image bomb -> llm.limit (cause: image), nothing sent",
                  r["status"] == "error" and r["error"]["rule"] == "llm.limit" and
                  "cause: image" in r["error"]["message"] and requests(port) == 0, (r["error"], requests(port)))
            # No helper (a directory it cannot be written to): images are llm.render, the text layer llm.no_text.
            con.execute("SET erpl_edi_helper_dir = '/proc/erpl-edi-no-helper'")
            r = extracted_row(con, STRIPPED, llm_model=VALID, llm_input="images")[0]
            check("story 9: no helper -> llm.render (cause: helper), nothing sent",
                  r["status"] == "error" and r["error"]["rule"] == "llm.render" and
                  "cause: helper" in r["error"]["message"] and requests(port) == 0, (r["error"], requests(port)))
            # Fail closed (crew review F1): a PDF the helper could not inspect is never sent, with llm_input 'pdf' too:
            # the error row llm.inspect names the cause, zero requests.
            r = extracted_row(con, STRIPPED, llm_model=VALID)[0]
            e = r["error"] or {}
            check("story 9: no helper with llm_input 'pdf' -> llm.inspect (cause: helper), nothing sent",
                  r["status"] == "error" and e.get("rule") == "llm.inspect" and e.get("kind") == "llm" and
                  "could not inspect the PDF (cause: helper)" in e.get("message", "") and
                  "nothing was sent" in e.get("message", "") and requests(port) == 0,
                  (r["status"], e, requests(port)))
            # The reviewer's case: no helper and more pages than llm_max_pages -> still nothing leaves the machine.
            r = extracted_row(con, twenty_one, llm_model=VALID)[0]
            check("story 9: no helper and 21 pages -> an error row, zero requests",
                  r["status"] == "error" and (r["error"] or {}).get("rule") == "llm.inspect" and requests(port) == 0,
                  (r["status"], r["error"], requests(port)))
            con.execute("RESET erpl_edi_helper_dir")
            # An inspected PDF without any text (a scan): the info llm.no_text, sent, rated without text evidence:
            # every printed value 0.8, operands of a relation that holds 0.9, so the document is 0.8.
            r = extracted_row(con, blank, llm_model=VALID)[0]
            nt = warnings_of(r, "llm.no_text")
            check("story 9: a PDF without a text layer -> sent once, extracted, llm.no_text (info), confidence 0.8",
                  r["status"] == "extracted" and len(nt) == 1 and nt[0]["severity"] == "info" and
                  "no text layer" in nt[0]["message"] and r["extraction"]["confidence"] == 0.8 and
                  warnings_of(r, "llm.not_on_page") == [] and requests(port) == 1,
                  (r["status"], r["error"], nt, r["extraction"]["confidence"], requests(port)))
        except Exception as e:
            check("story 9: images", False, f"{type(e).__name__}: {e}")
        con.close()

        openai_stories(port, seen_text)
        scan_stories(port, tmp, seen_text)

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
        import shutil
        shutil.rmtree(tmp, ignore_errors=True)
        seen_text.append(err)

    check("the key appears in no result, error or server log", not any(DUMMY_KEY in t for t in seen_text))
    if failures:
        print(f"FAIL test_llm: {len(failures)} failed")
        sys.exit(1)
    print("ok   test_llm")


if __name__ == "__main__":
    main()
