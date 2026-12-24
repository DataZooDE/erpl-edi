# /// script
# requires-python = ">=3.10"
# dependencies = ["duckdb==2.0.1"]
# ///
"""How often a file is sent to the LLM provider, when, and what the user is told (ADR 0010 decision 8), offline.

Every request may cost money, so a loopback server counts them. It speaks plain HTTP over raw sockets, because most
cases are answers that no well-behaved server gives: a connection closed without an answer, half an answer, an answer
before the request was read. The two valid answers are those of scripts/llm_replay.py (test/data/llm).

    uv run --script scripts/test_llm_requests.py [extension path]
"""
import email.utils
import json
import os
import shutil
import socket
import sys
import tempfile
import threading
import time
from concurrent.futures import ThreadPoolExecutor

import duckdb

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
EXT = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.join(
    ROOT, "build/release/extension/erpl_edi/erpl_edi.duckdb_extension")
STRIPPED = os.path.join(ROOT, "test/data/committed/llm/invoice_EN16931-stripped.pdf")
DUMMY_KEY = "erpl-edi-replay-dummy-key"
NUMBER = "F20260023"  # printed on the invoice (test/data/committed/llm/README.md)


def valid_answers():
    with open(os.path.join(ROOT, "test/data/llm/faults/gemini/valid_answer.json")) as f:
        gemini = json.dumps(json.load(f)["responses"][0]["body"]).encode()
    recordings = os.path.join(ROOT, "test/data/llm/recordings/openai")
    with open(os.path.join(recordings, sorted(os.listdir(recordings))[0])) as f:
        openai = json.load(f)["body_text"].encode()
    return {"gemini": gemini, "openai": openai}


VALID = valid_answers()


# ---- the provider ------------------------------------------------------------------------------------------------

def answer(status, body=b"{}", headers=()):
    """A complete answer, after the whole request was read."""
    def act(site, sock, asked):
        site.read_body(sock, asked)
        lines = [f"HTTP/1.1 {status} X", f"Content-Length: {len(body)}", "Content-Type: application/json", "Connection: close"]
        asked["answered"] = time.monotonic()
        sock.sendall("\r\n".join(lines + [f"{k}: {v}" for k, v in headers] + ["", ""]).encode() + body)
    return act


def valid(provider="gemini", after=0.0):
    def act(site, sock, asked):
        site.read_body(sock, asked)
        time.sleep(after)
        answer(200, VALID[provider])(site, sock, asked)
    return act


def closes(site, sock, asked):
    """The whole request was read, and the connection ends without an answer."""
    site.read_body(sock, asked)


def half(site, sock, asked):
    site.read_body(sock, asked)
    sock.sendall(b"HTTP/1.1 200 OK\r\nContent-Length: 5000\r\n\r\n{\"candidates\"")


def silent(site, sock, asked):
    site.read_body(sock, asked)
    site.over.wait(60)


def endless(site, sock, asked):
    """More than any limit, without saying how much."""
    site.read_body(sock, asked)
    sock.sendall(b"HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n")
    for _ in range(20):
        sock.sendall(b" " * (1 << 20))


class Site:
    """`plan`: what to do with each request, in the order they come; the last one repeats."""

    def __init__(self, *plan, start=True):
        self.plan = list(plan)
        self.asked = []
        self.lock = threading.Lock()
        self.over = threading.Event()
        self.listener = socket.socket()
        self.listener.bind(("127.0.0.1", 0))
        self.port = self.listener.getsockname()[1]
        if start:
            self.start()

    def start(self):
        self.listener.listen(64)
        threading.Thread(target=self._accept, daemon=True).start()

    def _accept(self):
        while True:
            try:
                sock, _ = self.listener.accept()
            except OSError:
                return
            threading.Thread(target=self._serve, args=(sock,), daemon=True).start()

    def _serve(self, sock):
        try:
            with sock:
                data = b""
                while b"\r\n\r\n" not in data:
                    chunk = sock.recv(65536)
                    if not chunk:
                        return
                    data += chunk
                head, _, rest = data.partition(b"\r\n\r\n")
                lines = head.decode().split("\r\n")
                headers = {k.strip().lower(): v.strip() for k, v in (x.split(":", 1) for x in lines[1:])}
                asked = {"line": lines[0], "headers": headers, "have": len(rest), "at": time.monotonic()}
                with self.lock:
                    act = self.plan[min(len(self.asked), len(self.plan) - 1)]
                    self.asked.append(asked)
                act(self, sock, asked)
        except OSError:
            pass

    @staticmethod
    def read_body(sock, asked):
        while asked["have"] < int(asked["headers"].get("content-length", 0)):
            chunk = sock.recv(1 << 20)
            if not chunk:
                raise OSError("the client left")
            asked["have"] += len(chunk)

    @property
    def count(self):
        return len(self.asked)

    def gaps(self):
        at = [a["at"] for a in self.asked]
        return [round(b - a, 2) for a, b in zip(at, at[1:])]

    def close(self):
        self.over.set()
        self.listener.close()


# ---- the user ----------------------------------------------------------------------------------------------------

def connect(port, service="gemini", before=()):
    con = duckdb.connect(config={"allow_unsigned_extensions": "true"})
    con.execute(f"LOAD '{EXT}'")
    con.execute(f"CREATE TEMPORARY SECRET inbox (TYPE datazoo_ai, SERVICE '{service}', API_KEY '{DUMMY_KEY}', "
                f"SCOPE 'http://127.0.0.1:{port}')")
    for sql in before:
        con.execute(sql)
    return con


READ = ("SELECT status, error.rule AS rule, error.message AS message, number FROM read_invoice({files}, llm := 'fallback', "
        "ignore_errors := {ignore}, llm_timeout := {timeout}, llm_concurrency := {concurrency})")


def read_sql(files=(STRIPPED,), timeout=30, concurrency=4, ignore="true"):
    # ORDER BY: DuckDB collects the rows of a plain SELECT, whose order it keeps, on one thread, so one file at a time
    return READ.format(files=list(files), timeout=timeout, concurrency=concurrency, ignore=ignore) + " ORDER BY filename"


class Read:
    """One statement on a connection of its own: rows or error, and the seconds it took."""

    def __init__(self, con, sql, interrupt_after=None):
        self.rows, self.error = [], ""
        timer = threading.Timer(interrupt_after, con.interrupt) if interrupt_after else None
        start = time.monotonic()
        if timer:
            timer.start()
        try:
            self.rows = con.execute(sql).fetchall()
        except Exception as e:
            self.error = f"{type(e).__name__}: {e}"
        self.seconds = time.monotonic() - start
        if timer:
            timer.cancel()

    @property
    def status(self):
        return self.rows[0][0] if self.rows else None

    @property
    def rule(self):
        return self.rows[0][1] if self.rows else None

    @property
    def message(self):
        return (self.rows[0][2] or "") if self.rows else ""

    def __repr__(self):
        return f"{self.rows or self.error} after {self.seconds:.1f} s"


def read(site, service="gemini", before=(), interrupt_after=None, **options):
    con = connect(site.port, service, before)
    try:
        return Read(con, read_sql(**options), interrupt_after)
    finally:
        con.close()


failures = []
SAID = threading.Lock()


def check(name, cond, detail: object = ""):
    with SAID:
        print(("PASS " if cond else "FAIL ") + name + ("" if cond else f": {detail}"), flush=True)
        if not cond:
            failures.append(name)


CASES = []


def case(f):
    CASES.append(f)
    return f


# ---- what is sent again, and what is not --------------------------------------------------------------------------

def sent_again(service, status):
    site = Site(answer(status), valid(service))
    r = read(site, service)
    check(f"{service} {status}: sent again after 1 s, then extracted",
          r.status == "extracted" and r.rows[0][3] == NUMBER and site.count == 2 and 0.9 <= site.gaps()[0] < 3,
          (r, site.count, site.gaps()))
    site.close()


for _service, _status in [("gemini", 429), ("gemini", 500), ("gemini", 502), ("gemini", 503), ("gemini", 504),
                          ("openai", 429), ("openai", 503)]:
    CASES.append(lambda service=_service, status=_status: sent_again(service, status))


@case
def gives_up_after_three_repeats():
    for service, status, rule, text in [
            ("gemini", 500, "llm.http", "the provider failed (HTTP 500) 4 times; try later or lower llm_concurrency"),
            ("openai", 429, "llm.rate_limit", "the provider limits the rate (HTTP 429) 4 times; try later or lower llm_concurrency")]:
        site = Site(answer(status))
        r = read(site, service)
        check(f"{service} {status} every time: 4 requests after 1, 2 and 4 s, then {rule}",
              (r.rule, r.message, site.count) == (rule, text, 4) and
              all(want <= got < want + 1.5 for want, got in zip((0.9, 1.9, 3.9), site.gaps())), (r, site.count, site.gaps()))
        site.close()


@case
def final_answers():
    quota = json.dumps({"error": {"type": "insufficient_quota", "code": "insufficient_quota", "message": "x"}}).encode()
    cap = json.dumps({"error": {"code": 429, "status": "RESOURCE_EXHAUSTED",
                                "message": "Your project has exceeded its monthly spending cap."}}).encode()
    for service, status, body, headers, rule, text in [
            ("openai", 429, quota, (), "llm.quota", "HTTP 429 insufficient_quota"),
            ("gemini", 429, cap, (), "llm.quota", "HTTP 429"),
            ("gemini", 402, b"{}", (), "llm.quota", "HTTP 402"),
            ("gemini", 400, b"{}", (), "llm.http", "the provider rejected the request (HTTP 400)"),
            ("gemini", 403, b"{}", (), "llm.auth", "may not use this API or model (HTTP 403)"),
            ("gemini", 413, b"{}", (), "llm.limit", "the request is larger than the provider accepts (HTTP 413)"),
            ("gemini", 501, b"{}", (), "llm.http", "unexpected answer from the provider (HTTP 501)"),
            ("gemini", 302, b"", (("Location", "/elsewhere"),), "llm.http", "redirects are never followed")]:
        site = Site(answer(status, body, headers))
        r = read(site, service)
        check(f"{service} {status}: one request, {rule}", r.rule == rule and text in r.message and site.count == 1, (r, site.count))
        site.close()


@case
def provider_not_there_yet():
    site = Site(valid(), start=False)  # nobody listens for the first 1.5 s
    threading.Timer(1.5, site.start).start()
    r = read(site)
    check("connection refused, then the provider is there: tried again, one request", r.status == "extracted" and site.count == 1,
          (r, site.count))
    site.close()


@case
def half_an_answer():
    site = Site(half)
    r = read(site)
    check("half an answer: one request, llm.http", r.rule == "llm.http" and site.count == 1, (r, site.count))
    site.close()


@case
def too_large_an_answer():
    for name, act in [("Content-Length: 9 MiB", answer(200, b" " * (9 << 20))), ("20 MiB without a length", endless)]:
        site = Site(act)
        r = read(site)
        check(f"{name}: one request, llm.limit", r.rule == "llm.limit" and site.count == 1 and
              r.message == "the provider's answer is larger than 8 MiB", (r, site.count))
        site.close()


# ---- waits, turns, the end of a query -----------------------------------------------------------------------------

@case
def retry_after():
    site = Site(answer(429, headers=[("Retry-After", "3")]), valid())
    r = read(site)
    check("Retry-After: 3 is waited for", r.status == "extracted" and site.count == 2 and 2.9 <= site.gaps()[0] < 4.5,
          (r, site.gaps()))
    site.close()
    site = Site(answer(429, headers=[("Retry-After", "60")]))
    r = read(site, timeout=5)
    check("Retry-After: 60 passes llm_timeout := 5: over at once", r.rule == "llm.rate_limit" and site.count == 1 and
          r.seconds < 3 and r.message == "the provider limits the rate (HTTP 429), and the wait it asks for (Retry-After 60 s) "
          "passes llm_timeout = 5 s; raise llm_timeout or lower llm_concurrency", (r, site.count))
    site.close()


@case
def turns():
    files = copies(9)
    site = Site(valid(after=0.5))
    r = read(site, files=files, concurrency=4, before=["SET threads = 8"])
    begun = sorted(a["at"] for a in site.asked)
    at_once = max(sum(1 for b in begun if a <= b < a + 0.4) for a in begun)
    check("nine files, llm_concurrency := 4: the first goes alone, then up to four at a time, each file once",
          len(r.rows) == 9 and all(x[0] == "extracted" for x in r.rows) and site.count == 9 and
          begun[1] - begun[0] >= 0.5 and at_once == 4, (r, site.count, at_once, site.gaps()))
    site.close()


@case
def ctrl_c():
    site = Site(silent)
    r = read(site, interrupt_after=1.5)
    check("Ctrl-C while the answer is awaited: over at once, DuckDB's own error, no error row",
          "InterruptException" in r.error and r.seconds < 2.3 and site.count == 1, (r, site.count))
    site.close()


def copies(n):
    folder = tempfile.mkdtemp(dir=TMP)
    out = [os.path.join(folder, f"invoice{i}.pdf") for i in range(n)]
    for path in out:
        shutil.copy(STRIPPED, path)
    return out


def main():
    global TMP
    TMP = tempfile.mkdtemp(prefix="erpl-llm-requests-")
    try:
        with ThreadPoolExecutor(8) as pool:
            for f in [pool.submit(c) for c in CASES]:
                f.result()
    finally:
        shutil.rmtree(TMP, ignore_errors=True)
    if failures:
        print(f"FAIL test_llm_requests: {len(failures)} failed")
        return 1
    print("ok   test_llm_requests")
    return 0


if __name__ == "__main__":
    sys.exit(main())
