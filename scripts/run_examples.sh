#!/usr/bin/env bash
# Runs every example like a test: each examples/*.sql from the repository root with erpl_edi
# loaded and -bail, so the first failing check (error('FAIL ...')) stops it. Every check prints
# a 'PASS ...' line; a file passes when all its checks printed one.
#
#   scripts/run_examples.sh            all examples
#   scripts/run_examples.sh FILE...    just these
set -uo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
DUCKDB="${DUCKDB:-build/release/duckdb}"
EXT="${ERPL_EDI_EXTENSION:-build/release/extension/erpl_edi/erpl_edi.duckdb_extension}"
files=("$@")
[ -x "$DUCKDB" ] && [ -f "$EXT" ] || { echo "build first: GEN=ninja make release" >&2; exit 2; }
[ ${#files[@]} -eq 0 ] && mapfile -t files < <(ls examples/[0-9]*.sql | sort)
preamble="LOAD '$EXT'; LOAD json;"
failed=0
for f in "${files[@]}"; do
	out=$({ echo ".output /dev/null"; echo "$preamble"; echo ".output"; cat "$f"; } | "$DUCKDB" -unsigned -bail -list -noheader :memory: 2>&1)
	rc=$?
	n=$(grep -c '^PASS ' <<<"$out")
	want=$(grep -c "THEN 'PASS " "$f")
	if [ $rc -ne 0 ] || grep -qE '^(FAIL|[A-Za-z ]*Error:)' <<<"$out" || [ "$n" -lt "$want" ]; then
		echo "FAIL $f ($n of $want checks passed)"; grep -E 'FAIL|Error' <<<"$out" | head -5 | sed 's/^/     /'
		failed=1
	else
		echo "ok   $f ($n checks)"
	fi
done
exit $failed
