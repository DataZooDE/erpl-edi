#!/usr/bin/env bash
# XAdES oracle run (ADR 0009 decision 16): EU DSS 6.3 and xmlsec1 verify every vector under test/data/xades, including
# the signatures erpl_edi makes itself (test/data/xades/ours, regenerated here by the core test binary).
#
#   XADES_DSS_ORACLE=<dir with classes/ and lib/ of the DSS oracle> scripts/oracle_xades.sh [core_tests binary]
#
# Writes test/data/xades/oracle/{DSS,XMLSEC1}-RESULTS.tsv (file, verdict, detail) and fails when
#  - the two oracles disagree on a vector's cryptographic validity, or
#  - a vector's crypto_valid in expected.tsv differs from the oracles, or
#  - any of our own signatures (ours/) is not valid for both.
# Not wired into make yet (Order of work, step 6). Needs java 17+ and xmlsec1 1.3.
set -euo pipefail
cd "$(dirname "$0")/.."
X=test/data/xades
CORE=${1:-build/inc/core_tests}
DSS=${XADES_DSS_ORACLE:?set XADES_DSS_ORACLE to the DSS oracle directory (classes/, lib/)}

# 1. our own signatures, deterministic (fixed signing time, PKCS#1 v1.5, RFC 6979 ECDSA); RSA-PSS is randomised
#    and written to a scratch file only
mkdir -p "$X/ours"
if [ -z "${XADES_SKIP_OURS:-}" ]; then
	ERPL_XADES_EMIT_DIR="$PWD/$X/ours" "$CORE" "[.xades_emit]" >/dev/null
fi

mapfile -t files < <(cd "$X" && ls positive/*.xml attacks/*.xml policy/*.xml; ls ours/*.xml 2>/dev/null || true)

# 2. xmlsec1: the key comes from KeyInfo (no chain check); only same-document references may be dereferenced
: >"$X/oracle/XMLSEC1-RESULTS.tsv"
for f in "${files[@]}"; do
	out=$(xmlsec1 --verify --insecure --lax-key-search --enabled-reference-uris empty,same-doc \
		--id-attr:Id "http://uri.etsi.org/01903/v1.3.2#:SignedProperties" "$X/$f" 2>&1 || true)
	if grep -q "Verification status: OK" <<<"$out"; then v=valid
	elif grep -q "Verification status: FAILED" <<<"$out"; then v=invalid
	else v=error; fi
	printf '%s\t%s\t%s\n' "$f" "$v" "$(grep -m1 -E 'Error|status' <<<"$out" | tr '\t' ' ' | cut -c1-120)" >>"$X/oracle/XMLSEC1-RESULTS.tsv"
done

# 3. EU DSS 6.3 (valid = signature value and every reference intact; no trust anchor, so the indication is
#    INDETERMINATE/NO_CERTIFICATE_CHAIN_FOUND for good signatures)
(unset _JAVA_OPTIONS; cd "$DSS" && java -cp "classes:lib/*" oracle.Main verify "${files[@]/#/$OLDPWD/$X/}" 2>/dev/null) \
	| python3 -I -c '
import re, sys
blocks = []
for line in sys.stdin:
    line = line.rstrip("\n")
    if re.match(r"^[^ ].*\.xml: ", line):
        blocks.append(line)
    elif blocks:
        blocks[-1] += " " + line.strip()
for b in blocks:
    name, rest = b.split(": ", 1)
    sigs = re.findall(r"intact=(\w+) valid=(\w+)", rest)
    if not sigs:
        v = "error"
    else:
        v = "valid" if all(i == "true" and va == "true" for i, va in sigs) else "invalid"
    print(f"{name}\t{v}\t{len(sigs)} signature(s): {rest[:200]}")
' >"$X/oracle/DSS-RESULTS.raw"
# DSS prints base names: map them back to the relative paths (base names are unique across the directories)
python3 -I - "$X" <<'EOF'
import sys, pathlib
x = pathlib.Path(sys.argv[1])
raw = {}
for l in (x / "oracle/DSS-RESULTS.raw").read_text().splitlines():
    n, v, r = l.split("\t", 2)
    raw.setdefault(n, []).append((v, r))
rows = []
xs = {}
for l in (x / "oracle/XMLSEC1-RESULTS.tsv").read_text().splitlines():
    f, v, d = l.split("\t", 2)
    xs[f] = v
    hits = raw.get(pathlib.Path(f).name, [])
    if len(hits) > 1:  # two signatures in one file: valid only if every one is valid
        dv = "valid" if all(h[0] == "valid" for h in hits) else "invalid"
        dd = " | ".join(h[1] for h in hits)
    elif hits:
        dv, dd = hits[0]
    else:
        dv, dd = "error", "no output"
    rows.append((f, dv, dd))
(x / "oracle/DSS-RESULTS.tsv").write_text("".join(f"{f}\t{v}\t{d}\n" for f, v, d in rows))
(x / "oracle/DSS-RESULTS.raw").unlink()
exp = {}
for l in (x / "expected.tsv").read_text().splitlines():
    if l.startswith("#") or l.startswith("file\t") or not l.strip():
        continue
    c = l.split("\t")
    exp[c[0]] = c[1]
bad = 0
for f, dv, _ in rows:
    crypto = lambda v: "true" if v == "valid" else "false"
    if f not in exp:
        print(f"MISSING {f}: no row in expected.tsv (DSS {dv}, xmlsec1 {xs[f]})"); bad += 1
    elif crypto(dv) != crypto(xs[f]):
        if exp[f] != "disputed":
            print(f"DISAGREE {f}: DSS {dv}, xmlsec1 {xs[f]}"); bad += 1
    elif exp[f] != crypto(dv):
        print(f"EXPECTED {f}: crypto_valid {exp[f]}, oracles {crypto(dv)}"); bad += 1
    if f.startswith("ours/") and dv != "valid":
        print(f"OURS {f}: not valid for the oracles"); bad += 1
print(f"{len(rows)} vectors, {bad} problems")
sys.exit(1 if bad else 0)
EOF
