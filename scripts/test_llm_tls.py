# /// script
# requires-python = ">=3.10"
# dependencies = ["duckdb==2.0.1", "cryptography>=42"]
# ///
"""The HTTPS path of LLM extraction, offline (ADR 0010 "CI replay", F16), through the real extension.

A throw-away CA and server certificates are made at test time; the replay server (scripts/llm_replay.py
--tls-cert) answers over TLS on a loopback port, with the fault file valid_answer.json. The extension is
used exactly as shipped: a datazoo_ai secret without SCOPE, so the endpoint is Gemini's official origin
https://generativelanguage.googleapis.com:443, and SSL_CERT_FILE names the throw-away CA.

How the official origin reaches loopback, without any hook in the extension: the DuckDB process runs with
LD_PRELOAD of a small resolver shim compiled here (Linux, glibc). It resolves that one host name to
127.0.0.1:<replay port>, refuses every other name, and refuses connections to any address that is not
loopback, so nothing can leave the machine. Before each query the child process checks that the shim is
active and stops otherwise. The endpoint validator of the extension is untouched: a user cannot point a
key at https://127.0.0.1, and nothing in the shipped binary can be switched on to do so.

Cases (SSL_CERT_FILE = the trusted CA in all of them):
  trusted     certificate for the official host name from the trusted CA -> extracted row, the server saw the
              request with the dummy key in its header;
  untrusted   the same name from another CA -> llm.http (TLS), the server saw no request (no key sent);
  wrong_host  a certificate from the trusted CA for another host name -> llm.http (TLS), no request;
  expired     the official name from the trusted CA, expired yesterday -> llm.http (TLS), no request.

    uv run --script scripts/test_llm_tls.py [extension path]
"""
import datetime
import ipaddress
import json
import os
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import urllib.request

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
HOST = "generativelanguage.googleapis.com"
DUMMY_KEY = "erpl-edi-replay-dummy-key"
STRIPPED = os.path.join(ROOT, "test/data/committed/llm/invoice_EN16931-stripped.pdf")

SHIM = r"""
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

/* Test-only resolver: ERPL_TLS_TEST_HOST -> 127.0.0.1:ERPL_TLS_TEST_PORT; numeric addresses as they are; every
   other name fails. connect() to anything but loopback fails. Never part of the extension. */
int getaddrinfo(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **res) {
	static int (*real)(const char *, const char *, const struct addrinfo *, struct addrinfo **);
	if (!real) real = dlsym(RTLD_NEXT, "getaddrinfo");
	const char *host = getenv("ERPL_TLS_TEST_HOST"), *port = getenv("ERPL_TLS_TEST_PORT");
	struct addrinfo h;
	memset(&h, 0, sizeof h);
	if (hints) h = *hints;
	if (node && host && port && strcmp(node, host) == 0) {
		h.ai_family = AF_INET;
		h.ai_flags |= AI_NUMERICHOST | AI_NUMERICSERV;
		return real("127.0.0.1", port, &h, res);
	}
	h.ai_flags |= AI_NUMERICHOST; /* no DNS: a name that is no address fails */
	return real(node, service, &h, res);
}

int connect(int fd, const struct sockaddr *addr, socklen_t len) {
	static int (*real)(int, const struct sockaddr *, socklen_t);
	if (!real) real = dlsym(RTLD_NEXT, "connect");
	if (addr && addr->sa_family == AF_INET) {
		const struct sockaddr_in *in = (const struct sockaddr_in *)addr;
		if ((ntohl(in->sin_addr.s_addr) >> 24) != 127) { errno = ECONNREFUSED; return -1; }
	} else if (addr && addr->sa_family == AF_INET6) {
		const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)addr;
		if (!IN6_IS_ADDR_LOOPBACK(&in6->sin6_addr)) { errno = ECONNREFUSED; return -1; }
	}
	return real(fd, addr, len);
}
"""


# ---- certificates -----------------------------------------------------------------------------------------------

def make_certs(d):
    from cryptography import x509
    from cryptography.hazmat.primitives import hashes, serialization
    from cryptography.hazmat.primitives.asymmetric import ec
    from cryptography.x509.oid import NameOID

    now = datetime.datetime.now(datetime.timezone.utc)

    def key():
        return ec.generate_private_key(ec.SECP256R1())

    def name(cn):
        return x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, cn)])

    def ca(cn):
        k = key()
        c = (x509.CertificateBuilder().subject_name(name(cn)).issuer_name(name(cn)).public_key(k.public_key())
             .serial_number(x509.random_serial_number())
             .not_valid_before(now - datetime.timedelta(days=1)).not_valid_after(now + datetime.timedelta(days=30))
             .add_extension(x509.BasicConstraints(ca=True, path_length=0), critical=True)
             .add_extension(x509.KeyUsage(digital_signature=True, key_cert_sign=True, crl_sign=True,
                                          content_commitment=False, key_encipherment=False, data_encipherment=False,
                                          key_agreement=False, encipher_only=False, decipher_only=False), critical=True)
             .add_extension(x509.SubjectKeyIdentifier.from_public_key(k.public_key()), critical=False)
             .sign(k, hashes.SHA256()))
        return k, c

    def leaf(issuer, dns, before, after):
        ik, ic = issuer
        k = key()
        c = (x509.CertificateBuilder().subject_name(name(dns)).issuer_name(ic.subject).public_key(k.public_key())
             .serial_number(x509.random_serial_number()).not_valid_before(before).not_valid_after(after)
             .add_extension(x509.SubjectAlternativeName([x509.DNSName(dns),
                                                         x509.IPAddress(ipaddress.ip_address("127.0.0.1"))]),
                            critical=False)
             .add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
             .add_extension(x509.ExtendedKeyUsage([x509.oid.ExtendedKeyUsageOID.SERVER_AUTH]), critical=False)
             .add_extension(x509.AuthorityKeyIdentifier.from_issuer_public_key(ik.public_key()), critical=False)
             .sign(ik, hashes.SHA256()))
        return k, c

    def write(path, *objs):
        with open(path, "wb") as f:
            for o in objs:
                if isinstance(o, x509.Certificate):
                    f.write(o.public_bytes(serialization.Encoding.PEM))
                else:
                    f.write(o.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                            serialization.NoEncryption()))
        return path

    trusted, other = ca("erpl_edi test CA (throw-away)"), ca("erpl_edi other CA (throw-away)")
    valid = (now - datetime.timedelta(days=1), now + datetime.timedelta(days=30))
    leaves = {
        "trusted": leaf(trusted, HOST, *valid),
        "untrusted": leaf(other, HOST, *valid),
        "wrong_host": leaf(trusted, "wrong-host.example.com", *valid),
        "expired": leaf(trusted, HOST, now - datetime.timedelta(days=30), now - datetime.timedelta(days=1)),
    }
    files = {"ca": write(os.path.join(d, "ca.pem"), trusted[1])}
    for case, (k, c) in leaves.items():
        files[case] = (write(os.path.join(d, f"{case}.crt"), c), write(os.path.join(d, f"{case}.key"), k))
    return files


# ---- the DuckDB side (a child process under LD_PRELOAD) ------------------------------------------------------------

def child(ext, port):
    """Runs one read through the official origin; prints one JSON line."""
    import duckdb
    infos = socket.getaddrinfo(HOST, 443, type=socket.SOCK_STREAM)
    if not infos or any(i[4][0] != "127.0.0.1" or i[4][1] != port for i in infos):
        print(json.dumps({"abort": f"resolver shim not active: {infos}"}))
        return 2
    try:
        socket.getaddrinfo("example.com", 443)
        print(json.dumps({"abort": "resolver shim lets other names through"}))
        return 2
    except socket.gaierror:
        pass
    con = duckdb.connect(config={"allow_unsigned_extensions": "true"})
    con.execute(f"LOAD '{ext}'")
    con.execute(f"CREATE TEMPORARY SECRET gem (TYPE datazoo_ai, SERVICE 'gemini', API_KEY '{DUMMY_KEY}')")
    scope = con.execute("SELECT scope[1] FROM duckdb_secrets() WHERE name = 'gem'").fetchone()[0]
    row = con.execute("SELECT status, error.rule, error.message, number FROM read_invoice(?, llm := 'fallback', "
                      "llm_model := 'erpl-edi-replay-valid', llm_timeout := 20, ignore_errors := true)",
                      [STRIPPED]).fetchone()
    print(json.dumps({"scope": scope, "row": row}))
    return 0


# ---- driver ------------------------------------------------------------------------------------------------------

failures = []


def check(name, cond, detail=""):
    print(("PASS " if cond else "FAIL ") + name + ("" if cond else f": {detail}"))
    if not cond:
        failures.append(name)


def replay_log(port):
    ctx = ssl._create_unverified_context()  # the control route of the loopback test server
    with urllib.request.urlopen(f"https://127.0.0.1:{port}/__requests", context=ctx, timeout=10) as r:
        return json.load(r)["requests"]


def run_case(ext, case, files, shim, tmp):
    cert, key = files[case]
    server = subprocess.Popen([sys.executable, "-I", os.path.join(ROOT, "scripts/llm_replay.py"), "--dir",
                               os.path.join(ROOT, "test/data/llm"), "--tls-cert", cert, "--tls-key", key],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        line = server.stdout.readline().strip()
        if not line.startswith("LLM_REPLAY_PORT="):
            raise SystemExit(f"FAIL replay server did not start: {line!r}")
        port = int(line.split("=", 1)[1])
        env = {k: v for k, v in os.environ.items() if not k.lower().endswith("_proxy")}
        env.update({"LD_PRELOAD": shim, "ERPL_TLS_TEST_HOST": HOST, "ERPL_TLS_TEST_PORT": str(port),
                    "SSL_CERT_FILE": files["ca"], "DATAZOO_DISABLE_TELEMETRY": "1",
                    "XDG_CACHE_HOME": os.path.join(tmp, "cache")})
        p = subprocess.run([sys.executable, os.path.abspath(__file__), "--child", ext, str(port)], env=env,
                           capture_output=True, text=True, timeout=120)
        out = p.stdout.strip().splitlines()
        result = json.loads(out[-1]) if out else {"abort": f"no output; stderr: {p.stderr[-500:]}"}
        log = replay_log(port)
    finally:
        server.terminate()
        server.wait(timeout=10)
    return result, log


def main():
    if len(sys.argv) >= 2 and sys.argv[1] == "--child":
        return child(sys.argv[2], int(sys.argv[3]))
    ext = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
        ROOT, "build/release/extension/erpl_edi/erpl_edi.duckdb_extension")
    if not sys.platform.startswith("linux"):
        print("SKIP llm-tls: the resolver shim needs Linux (glibc LD_PRELOAD)")
        return 0
    cc = shutil.which("cc") or shutil.which("gcc")
    if not cc:
        print("FAIL llm-tls: no C compiler for the resolver shim")
        return 1
    tmp = tempfile.mkdtemp(prefix="erpl-llm-tls-")
    try:
        files = make_certs(tmp)
        src, shim = os.path.join(tmp, "shim.c"), os.path.join(tmp, "shim.so")
        with open(src, "w") as f:
            f.write(SHIM)
        subprocess.run([cc, "-shared", "-fPIC", "-O1", "-o", shim, src, "-ldl"], check=True)

        for case in ("trusted", "untrusted", "wrong_host", "expired"):
            result, log = run_case(ext, case, files, shim, tmp)
            if "abort" in result:
                check(f"{case}: the resolver shim is active (nothing may leave the machine)", False, result["abort"])
                continue
            status, rule, message, number = result["row"]
            check(f"{case}: the secret's endpoint is the official origin",
                  result["scope"] == f"https://{HOST}", result["scope"])
            if case == "trusted":
                check("trusted: extracted over TLS", (status, number) == ("extracted", "F20260023"), result["row"])
                check("trusted: the server saw one request, with the dummy key in its header (no guard)",
                      len(log) == 1 and log[0].get("outcome") == "fault:valid_answer#1" and "guard" not in log[0],
                      log)
            else:
                check(f"{case}: error row llm.http naming the TLS certificate",
                      status == "error" and rule == "llm.http" and "TLS certificate" in (message or "") and
                      HOST in (message or ""), result["row"])
                check(f"{case}: the server saw no request (no key was sent)", log == [], log)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    if failures:
        print(f"FAIL test_llm_tls: {len(failures)} failed")
        return 1
    print("ok   test_llm_tls")
    return 0


if __name__ == "__main__":
    sys.exit(main())
