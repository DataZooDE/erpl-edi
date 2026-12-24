# /// script
# requires-python = ">=3.10"
# dependencies = ["cryptography>=42"]
# ///
"""A TLS connection to the LLM provider that breaks must not end the DuckDB process, offline.

OpenSSL writes without MSG_NOSIGNAL (the request, close_notify), so writing to a connection that is gone raises
SIGPIPE, which the DuckDB CLI does not ignore: it ends without a word. llm_timeout and Ctrl-C shut the connection
down themselves before the request is over, so they are the same case.

The DuckDB side is the CLI (the Python client ignores SIGPIPE and would hide the fault) with the extension loaded,
under the resolver shim and throw-away CA of test_llm_tls.py: the official origin resolves to a loopback server,
nothing can leave the machine. After each case the CLI must answer the next statement.

    uv run --script scripts/test_llm_broken_tls.py [extension path [duckdb CLI]]
"""
import os
import pty
import select
import shutil
import signal
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_llm_tls import DUMMY_KEY, HOST, ROOT, SHIM, STRIPPED, make_certs  # noqa: E402


class Peer:
    """Takes TLS connections and then breaks them as `kind` says:
    sending resets the connection while the client is still sending the request;
    reset   reads the request, resets the connection while the client waits for the answer;
    early   resets right after the handshake;
    silent  reads the request and never answers."""

    def __init__(self, cert, key, kind):
        self.kind = kind
        self.context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self.context.load_cert_chain(cert, key)
        self.handshakes = 0
        self.asked = threading.Event()
        self.asked_at = 0.0
        self.held = []
        self.listener = socket.create_server(("127.0.0.1", 0))
        self.port = self.listener.getsockname()[1]
        threading.Thread(target=self._accept, daemon=True).start()

    def _accept(self):
        while True:
            try:
                raw, _ = self.listener.accept()
            except OSError:
                return
            threading.Thread(target=self._serve, args=(raw,), daemon=True).start()

    @staticmethod
    def _reset(tls):
        tls.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
        tls.close()

    @staticmethod
    def _read_request(tls):
        data = b""
        while b"\r\n\r\n" not in data:
            chunk = tls.recv(65536)
            if not chunk:
                return
            data += chunk
        head, _, body = data.partition(b"\r\n\r\n")
        length = 0
        for line in head.split(b"\r\n"):
            if line.lower().startswith(b"content-length:"):
                length = int(line.split(b":")[1])
        have = len(body)
        while have < length:
            chunk = tls.recv(65536)
            if not chunk:
                return
            have += len(chunk)

    def _serve(self, raw):
        try:
            tls = self.context.wrap_socket(raw, server_side=True)
            self.held.append(tls)
            self.handshakes += 1
            if self.kind == "early":
                self._reset(tls)
                return
            if self.kind == "sending":
                tls.recv(1)
                self._reset(tls)
                return
            self._read_request(tls)
            if not self.asked.is_set():
                self.asked_at = time.monotonic()
                self.asked.set()
            if self.kind == "reset":
                time.sleep(0.2)
                self._reset(tls)
        except OSError:
            pass

    def close(self):
        self.listener.close()
        for s in self.held:
            s.close()


failures = []


def check(name, cond, detail=""):
    print(("PASS " if cond else "FAIL ") + name + ("" if cond else f": {detail}"), flush=True)
    if not cond:
        failures.append(name)


# the text of the last statement's answer differs from the statement, which a terminal echoes
NEXT = "SELECT 'still ' || 'here';"


def pipe(argv, env, cwd, sql, peer):
    """`duckdb < script`: (exit code, output, seconds from the server having the request to the end)."""
    try:
        p = subprocess.run(argv, input="\n".join(sql + [NEXT, ""]), stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           text=True, env=env, cwd=cwd, timeout=60)
    except subprocess.TimeoutExpired as e:
        return 1, f"still running after 60 s: {e.output!r}", None
    return p.returncode, p.stdout, time.monotonic() - peer.asked_at if peer.asked_at else None


def type_and_interrupt(argv, env, cwd, sql, peer):
    """An interactive CLI on a terminal, Ctrl-C while the request is running: (exit code, output, seconds from Ctrl-C
    to the answer of the next statement). (With piped input the CLI stops at any interrupt.)"""
    terminal, its_end = pty.openpty()
    p = subprocess.Popen(argv, stdin=its_end, stdout=its_end, stderr=its_end, env=dict(env, TERM="dumb"), cwd=cwd,
                         start_new_session=True)
    os.close(its_end)
    out = bytearray()

    def read_until(done, seconds):
        end = time.monotonic() + seconds
        while not done() and time.monotonic() < end:
            if select.select([terminal], [], [], 0.05)[0]:
                try:
                    out.extend(os.read(terminal, 65536))
                except OSError:  # the CLI is gone
                    break
        return done()

    took = None
    try:
        for line in sql:
            read_until(lambda: False, 0.5)
            os.write(terminal, line.encode() + b"\r")
        if read_until(peer.asked.is_set, 30):
            read_until(lambda: False, 0.5)
            start = time.monotonic()
            p.send_signal(signal.SIGINT)
            os.write(terminal, NEXT.encode() + b"\r")
            if read_until(lambda: b"still here" in out, 30):
                took = time.monotonic() - start
            os.write(terminal, b".quit\r")
        read_until(lambda: p.poll() is not None, 10)
    finally:
        if p.poll() is None:
            p.kill()
        p.wait()
        os.close(terminal)
    return p.returncode, out.decode(errors="replace"), took


def run_case(tools, name, kind, options, expect, interrupt=False, within=None, once=True):
    """One read against a broken connection, then SELECT 'still here'. `expect`: texts the output must hold."""
    cli, ext, files, shim, tmp = tools
    peer = Peer(*files["trusted"], kind)
    env = {k: v for k, v in os.environ.items() if not k.lower().endswith("_proxy")}
    env.update({"LD_PRELOAD": shim, "ERPL_TLS_TEST_HOST": HOST, "ERPL_TLS_TEST_PORT": str(peer.port),
                "SSL_CERT_FILE": files["ca"], "DATAZOO_DISABLE_TELEMETRY": "1", "HOME": tmp,
                "XDG_CACHE_HOME": os.path.join(tmp, "cache")})
    sql = [f"LOAD '{ext}';",
           f"CREATE TEMPORARY SECRET gem (TYPE datazoo_ai, SERVICE 'gemini', API_KEY '{DUMMY_KEY}');",
           f"SELECT status, error.rule, error.message FROM read_invoice('{STRIPPED}', llm := 'fallback', {options});"]
    argv = [cli, "-unsigned", "-no-init", "-no-agent", "-csv"]
    try:
        run = type_and_interrupt if interrupt else pipe
        returncode, text, stopped_after = run(argv, env, tmp, sql, peer)
    finally:
        peer.close()
    died = signal.Signals(-returncode).name if returncode < 0 else ""
    check(f"{name}: DuckDB is not ended by a signal", not died, f"killed by {died}; output: {text[-300:]!r}")
    if died:
        return
    check(f"{name}: the server was reached", peer.handshakes > 0, text[-500:])
    if once:  # the request had left, so it may be billed
        check(f"{name}: sent once", peer.handshakes == 1, peer.handshakes)
    check(f"{name}: the next statement is answered", "still here" in text, text[-500:])
    for fragment in expect:
        check(f"{name}: the output says {fragment!r}", fragment in text, text[-500:])
    if within is not None:
        check(f"{name}: over within {within} s", stopped_after is not None and stopped_after < within,
              f"{stopped_after} s")


def main():
    ext = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
        ROOT, "build/release/extension/erpl_edi/erpl_edi.duckdb_extension")
    cli = sys.argv[2] if len(sys.argv) > 2 else os.path.join(ROOT, "build/release/duckdb")
    if not sys.platform.startswith("linux"):
        print("SKIP llm-broken-tls: the resolver shim needs Linux (glibc LD_PRELOAD)")
        return 0
    cc = shutil.which("cc") or shutil.which("gcc")
    if not cc:
        print("FAIL llm-broken-tls: no C compiler for the resolver shim")
        return 1
    tmp = tempfile.mkdtemp(prefix="erpl-llm-broken-tls-")
    try:
        files = make_certs(tmp)
        src, shim = os.path.join(tmp, "shim.c"), os.path.join(tmp, "shim.so")
        with open(src, "w") as f:
            f.write(SHIM)
        subprocess.run([cc, "-shared", "-fPIC", "-O1", "-o", shim, src, "-ldl"], check=True)
        tools = (os.path.abspath(cli), os.path.abspath(ext), files, shim, tmp)
        rows = "llm_timeout := 30, ignore_errors := true"
        run_case(tools, "reset while the answer is awaited", "reset", rows,
                 ["error,llm.http", f"the request to https://{HOST}:443 failed", "may bill it"])
        run_case(tools, "reset while the request is sent", "sending", rows,
                 ["error,llm.http", f"the request to https://{HOST}:443 failed", "may bill it"])
        run_case(tools, "reset right after the handshake", "early", rows,
                 ["error,llm.http", f"the request to https://{HOST}:443 failed"], once=False)
        run_case(tools, "reset, errors not ignored", "reset", "llm_timeout := 30",
                 ["[llm.http]" , f"the request to https://{HOST}:443 failed"])
        run_case(tools, "silent server, llm_timeout", "silent", "llm_timeout := 2, ignore_errors := true",
                 ["error,llm.timeout", "no complete answer within llm_timeout = 2 s"], within=3.5)
        run_case(tools, "silent server, Ctrl-C", "silent", rows, [], interrupt=True, within=3.0)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    if failures:
        print(f"FAIL test_llm_broken_tls: {len(failures)} failed")
        return 1
    print("ok   test_llm_broken_tls")
    return 0


if __name__ == "__main__":
    sys.exit(main())
