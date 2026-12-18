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
#   scripts/run_examples.sh              all examples, one ok/FAIL/SKIP-IDOC-R1 line each, then a count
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
# The reverse (invoic02_to_invoice, ADR 0011) needs erpl_idoc with R1/R2, not yet in a community release. As in
# scripts/check_doc_snippets.py: a local build in ERPL_EDI_IDOC_R1_EXT_DIR (default build/erpl_idoc_local, make/edi.mk)
# serves every IDoc example; without one, an example that calls the reverse is reported SKIP-IDOC-R1 (never ok).
IDOC_R1_EXT_DIR="${ERPL_EDI_IDOC_R1_EXT_DIR:-}"
[ -z "$IDOC_R1_EXT_DIR" ] && [ -d build/erpl_idoc_local ] && IDOC_R1_EXT_DIR=build/erpl_idoc_local
IDOC_REVERSE_RE='\binvoic02_to_invoice(_fields)?[[:space:]]*\('
IDOC_EXT_DIR="${IDOC_R1_EXT_DIR:-${ERPL_EDI_IDOC_EXT_DIR:-build/erpl_idoc_ext}}"
mkdir -p build/example-out/idoc # the IDoc example writes its file here; COPY does not create folders
# only the build for DuckDB v2.0.1 (the DuckDB the examples run on); exactly one is expected
mapfile -t idoc_found < <(find "$IDOC_EXT_DIR" -path '*v2.0.1*' -name erpl_idoc.duckdb_extension 2>/dev/null)
IDOC_EXT=""; IDOC_ERR=""
if [ ${#idoc_found[@]} -eq 1 ]; then IDOC_EXT="${idoc_found[0]}"
elif [ ${#idoc_found[@]} -eq 0 ]; then IDOC_ERR="erpl_idoc missing: run make idoc_extension"
else IDOC_ERR="erpl_idoc ambiguous: ${#idoc_found[@]} builds for v2.0.1 under $IDOC_EXT_DIR"; fi
IDOC_R1_OK=0; [ -n "$IDOC_R1_EXT_DIR" ] && [ -n "$IDOC_EXT" ] && IDOC_R1_OK=1
failed=0; n_ok=0; n_fail=0; n_skip=0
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
	if grep -qE -- "$IDOC_REVERSE_RE" "$f" && [ $IDOC_R1_OK -eq 0 ]; then
		echo "SKIP-IDOC-R1 $f (needs erpl_idoc with R1/R2: ERPL_EDI_IDOC_R1_EXT_DIR or build/erpl_idoc_local)"
		n_skip=$((n_skip + 1)); continue
	fi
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
		echo "ok   $f ($n checks)"; n_ok=$((n_ok + 1))
	fi
	if [ $verbose -eq 1 ]; then
		echo "---- $f: output"
		echo "$out"
		echo
	fi
done
n_fail=$((${#files[@]} - n_ok - n_skip))
echo "run_examples: $n_ok ok, $n_fail FAIL, $n_skip SKIP-IDOC-R1"
exit $failed
