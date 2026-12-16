#!/usr/bin/env bash
# KSeF FA(3) oracle (ADR 0009, Tests: make oracle): xmllint validates every FA(3) file erpl_edi writes against the
# official schema (test/data/committed/ksef/schemy, resolved offline through its catalog):
#   1. every FA(3) sample read (test/data/committed/ksef/fa3, test/data/ksef) and written back with COPY (FORMAT ksef);
#   2. the files example 09 writes (build/example-out/ksef, and ksef-kinds: a KOR, a ZAL, a ROZ and a EUR KOR);
#   3. every file the core writer tests write (test/cpp/test_write_ksef.cpp, ERPL_EDI_ORACLE_DIR).
# Every file must validate; the script fails and lists the others. Run from scripts/oracle.sh, or alone:
#   scripts/oracle_ksef.sh [build dir]   (files under <build dir>/oracle-run/ksef)
set -euo pipefail
cd "$(dirname "$0")/.."
EXT=${EXT:-build/release/extension/erpl_edi/erpl_edi.duckdb_extension}
DUCKDB=${DUCKDB:-build/release/duckdb}
RUN=${1:-build}/oracle-run/ksef
rm -rf "$RUN"
mkdir -p "$RUN/samples" "$RUN/core"
command -v xmllint >/dev/null || { echo "xmllint is needed (libxml2)"; exit 1; }

"$DUCKDB" -unsigned -no-agent -c "
LOAD '$EXT';
CREATE MACRO target(f) AS regexp_replace(replace(f, 'test/data/', ''), '[^A-Za-z0-9._-]', '_', 'g');
COPY (SELECT *, target(filename) AS target FROM read_invoice(['test/data/committed/ksef/fa3/*.xml', 'test/data/ksef/*.xml']))
TO '$RUN/samples' (FORMAT ksef, file_column 'target', prepared_at TIMESTAMPTZ '2026-12-16 09:00:00+00');
" >/dev/null
scripts/run_examples.sh examples/09_billing_to_ksef.sql >/dev/null || { echo "example 09 failed"; exit 1; }
# the core tests' files; built each time, so a stale binary cannot leave the directory empty
make -f make/edi.mk core_tests >/dev/null
ERPL_EDI_ORACLE_DIR="$RUN/core" build/core/core_tests "[ksef][write]" >/dev/null

shopt -s nullglob
files=("$RUN"/samples/*.xml build/example-out/ksef/*.xml build/example-out/ksef-kinds/*.xml "$RUN"/core/*.xml)
kinds=(build/example-out/ksef-kinds/*.xml)
samples=("$RUN"/samples/*.xml)
core=("$RUN"/core/*.xml)
failed=0
[ ${#samples[@]} -ge 23 ] || { echo "ksef: expected the 23 FA(3) samples written back, got ${#samples[@]}"; failed=1; }
[ ${#kinds[@]} -ge 4 ] || { echo "ksef: expected example 09's KOR, ZAL, ROZ and EUR KOR, got ${#kinds[@]}"; failed=1; }
[ ${#core[@]} -ge 20 ] || { echo "ksef: expected at least 20 files from the core tests, got ${#core[@]}"; failed=1; }
out=$(XML_CATALOG_FILES=test/data/committed/ksef/schemy/FA/catalog.xmlcat xmllint --noout --nonet \
	--schema 'test/data/committed/ksef/schemy/FA/schemat_FA(3)_v1-0E.xsd' "${files[@]}" 2>&1 || true)
valid=$(grep -c ' validates$' <<<"$out" || true)
echo "xmllint (FA(3)): ${#files[@]} files, $valid valid (samples ${#samples[@]}, core tests ${#core[@]})"
if [ "$valid" -ne ${#files[@]} ]; then
	grep -v ' validates$' <<<"$out" | head -20 | sed 's/^/  /'
	failed=1
fi
exit $failed
