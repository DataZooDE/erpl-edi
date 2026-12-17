#!/usr/bin/env bash
# Runs every example like a test: each examples/*.sql from the repository root with erpl_edi
# loaded and -bail, so the first failing check (error('FAIL ...')) stops it.
#
# An example has two parts. The user part (readable queries whose results you read) comes first.
# The tail starts with the line "-- checks (run by scripts/run_examples.sh)" and holds the
# checks: each prints a 'PASS ...' line or stops with error('FAIL ...'). The header says how many:
# "-- checks: N". A file passes only when exactly N PASS lines appear, no FAIL or Error line, exit 0,
# and the file itself holds exactly N "THEN 'PASS " checks (so a header that was not updated fails).
#
#   scripts/run_examples.sh              all examples, one ok/FAIL line each
#   scripts/run_examples.sh FILE...      just these
#   scripts/run_examples.sh -v [FILE...] also print each example's output (user part as boxes), from the same single run
set -uo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
DUCKDB="${DUCKDB:-build/release/duckdb}"
EXT="${ERPL_EDI_EXTENSION:-build/release/extension/erpl_edi/erpl_edi.duckdb_extension}"
MARK='-- checks (run by scripts/run_examples.sh)'
verbose=0
if [ "${1:-}" = "-v" ]; then verbose=1; shift; fi
files=("$@")
[ -x "$DUCKDB" ] && [ -f "$EXT" ] || { echo "build first: GEN=ninja make release" >&2; exit 2; }
[ ${#files[@]} -eq 0 ] && mapfile -t files < <(ls examples/[0-9]*.sql | sort)
preamble="LOAD '$EXT'; LOAD json;"
# An example for a reader of the docs says "INSTALL erpl_idoc FROM community; LOAD erpl_idoc;". Here that line is
# replaced by a LOAD of the locally built erpl_idoc (like scripts/check_doc_snippets.py): never skipped silently.
IDOC_INSTALL="INSTALL erpl_idoc FROM community; LOAD erpl_idoc;"
IDOC_EXT_DIR="${ERPL_EDI_IDOC_EXT_DIR:-build/erpl_idoc_ext}"
mkdir -p build/example-out/idoc # the IDoc example writes its file here; COPY does not create folders
# only the build for DuckDB v2.0.1 (the DuckDB the examples run on); exactly one is expected
mapfile -t idoc_found < <(find "$IDOC_EXT_DIR" -path '*v2.0.1*' -name erpl_idoc.duckdb_extension 2>/dev/null)
IDOC_EXT=""; IDOC_ERR=""
if [ ${#idoc_found[@]} -eq 1 ]; then IDOC_EXT="${idoc_found[0]}"
elif [ ${#idoc_found[@]} -eq 0 ]; then IDOC_ERR="erpl_idoc missing: run make idoc_extension"
else IDOC_ERR="erpl_idoc ambiguous: ${#idoc_found[@]} builds for v2.0.1 under $IDOC_EXT_DIR"; fi
failed=0
for f in "${files[@]}"; do
	want=$(sed -n 's/^-- checks: \([0-9][0-9]*\) *$/\1/p' "$f" | head -1)
	if [ -z "$want" ]; then
		echo "FAIL $f (no '-- checks: N' line in the header)"; failed=1; continue
	fi
	if ! grep -qxF -- "$MARK" "$f"; then
		echo "FAIL $f (no tail marker line: $MARK)"; failed=1; continue
	fi
	have=$(grep -c "THEN 'PASS " "$f")
	if [ "$have" -ne "$want" ]; then
		echo "FAIL $f (header says -- checks: $want, the file holds $have THEN 'PASS ' checks)"; failed=1; continue
	fi
	# one run per example. -v shows the user part as boxes with headers; the tail switches to list mode itself
	mode="-list -noheader"; [ $verbose -eq 1 ] && mode="-box"
	script=$(cat "$f")
	if grep -qF -- "$IDOC_INSTALL" "$f"; then
		if [ -z "$IDOC_EXT" ]; then
			echo "FAIL $f ($IDOC_ERR)"; failed=1; continue
		fi
		[ $verbose -eq 1 ] && echo "erpl_idoc: $IDOC_EXT"
		script=${script//"$IDOC_INSTALL"/"LOAD '$IDOC_EXT';"}
	fi
	out=$({ echo ".output /dev/null"; echo "$preamble"; echo ".output"; printf '%s\n' "$script"; } | "$DUCKDB" -unsigned -bail $mode :memory: 2>&1)
	rc=$?
	n=$(grep -c '^PASS ' <<<"$out")
	if [ $rc -ne 0 ] || grep -qE '^(FAIL|[A-Za-z ]*Error:)' <<<"$out" || [ "$n" -ne "$want" ]; then
		echo "FAIL $f ($n of $want checks passed)"; grep -E 'FAIL|Error' <<<"$out" | head -5 | sed 's/^/     /'
		failed=1
	else
		echo "ok   $f ($n checks)"
	fi
	if [ $verbose -eq 1 ]; then
		echo "---- $f: output"
		echo "$out"
		echo
	fi
done
exit $failed
