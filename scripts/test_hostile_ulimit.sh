#!/usr/bin/env bash
# The hostile battery under a hard address-space cap: the whole scan must finish with error rows,
# not be killed. The core's allocations are not tracked by DuckDB's memory_limit, so this is the
# check that the ParseContext budgets really bound memory.
#   scripts/test_hostile_ulimit.sh [cap-in-MiB, default 4096]
# DuckDB alone needs 3-4 GiB of address space (thread stacks, allocator arenas), so 4096 leaves
# under 1 GiB of headroom: an unbounded flate bomb (> 1 GiB inflated) dies here.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
DUCKDB="${DUCKDB:-build/release/duckdb}"
EXT="${ERPL_EDI_EXTENSION:-build/release/extension/erpl_edi/erpl_edi.duckdb_extension}"
CAP_MB="${1:-4096}"
# glibc's per-thread malloc arenas reserve address space per thread; bound them so the cap measures
# the parser's memory, not the allocator's reservations on this particular host.
export MALLOC_ARENA_MAX=2
# What must come back: every hostile file is a row, and exactly the files test/sql/hostile.test
# expects to fail are error rows.
want_files=$(find test/data/hostile -type f \( -name '*.pdf' -o -name '*.xml' \) | wc -l)
want_errors=$(grep -cE "^\s*\('[a-z]+/[^']+', '[a-z_.]+'\)" test/sql/hostile.test)
out=$( (ulimit -v $((CAP_MB * 1024)); "$DUCKDB" -unsigned -csv -noheader :memory: <<SQL
LOAD '$EXT'; LOAD json;
SET threads = 4;
SELECT count(*), count(error) FROM read_document('test/data/hostile/**/*.{pdf,xml}', ignore_errors := true, include_raw := false);
SQL
) 2>&1) || { echo "FAIL: scan died under ulimit -v ${CAP_MB} MiB:"; echo "$out" | tail -5; exit 1; }
[ "$out" = "$want_files,$want_errors" ] || {
	echo "FAIL: hostile battery under ulimit -v ${CAP_MB} MiB: files,errors = $out, expected $want_files,$want_errors"
	exit 1
}
echo "ok   hostile battery under ulimit -v ${CAP_MB} MiB: files,errors = $out"

# The same battery with llm := 'fallback' (ADR 0010 decision 7), against the loopback replay server: every clean PDF
# without an e-invoice goes to the guarded helper for its text layer ('pdf') or its page images ('images') and to the
# replay server, whose fault file valid_answer.json answers for llm_model 'erpl-edi-replay-valid'. Nothing may die:
# - 'pdf': the text layer is read before sending; a PDF the helper refuses for a limit (no pages, too many pages, an
#   image or drawing bomb) is the error row llm.limit and is never sent; never llm.render (another failure of the text
#   layer is the info llm.no_text and the file is still sent);
# - 'images': a page set the helper refuses is an error row llm.limit / llm.render.
# In both, the other error rows are exactly those without llm, and every PDF that read as unrecognised is now either
# extracted or one of these llm error rows.
none_count=$("$DUCKDB" -unsigned -csv -noheader :memory: <<SQL
LOAD '$EXT';
SELECT count(*) FROM read_document('test/data/hostile/**/*.{pdf,xml}', ignore_errors := true, include_raw := false)
WHERE format = 'none' AND container = 'pdf' AND status = 'unrecognised';
SQL
)
tmp=$(mktemp -d)
python3 -I scripts/llm_replay.py --dir test/data/llm >"$tmp/port" 2>"$tmp/replay.err" &
replay=$!
trap 'kill $replay 2>/dev/null || true; rm -rf "$tmp"' EXIT
for _ in $(seq 100); do grep -q '^LLM_REPLAY_PORT=' "$tmp/port" && break; sleep 0.1; done
port=$(sed -n 's/^LLM_REPLAY_PORT=//p' "$tmp/port")
[ -n "$port" ] || { echo "FAIL: the replay server did not start"; cat "$tmp/replay.err"; exit 1; }
for input in pdf images; do
	out=$( (ulimit -v $((CAP_MB * 1024)); "$DUCKDB" -unsigned -csv -noheader :memory: <<SQL
LOAD '$EXT'; LOAD json;
SET threads = 4;
CREATE TEMPORARY SECRET replay (TYPE datazoo_ai, SERVICE 'gemini', API_KEY 'erpl-edi-replay-dummy-key',
                                SCOPE 'http://127.0.0.1:$port');
SELECT count(*), count(error),
       count(*) FILTER (WHERE status = 'extracted'),
       count(*) FILTER (WHERE error.rule IN ('llm.limit', 'llm.render')),
       count(*) FILTER (WHERE error.rule = 'llm.render'),
       count(*) FILTER (WHERE error.rule LIKE 'llm.%' AND error.rule NOT IN ('llm.limit', 'llm.render')
                              OR error.rule = 'internal'),
       count(*) FILTER (WHERE list_contains(list_transform(warnings, lambda w: w.rule), 'llm.no_text')),
       count(*) FILTER (WHERE len(list_filter(warnings, lambda w: w.rule = 'llm.no_text' AND regexp_matches(w.message,
           'cause: (pages|pixels|output|text|image|operations|page_size|pdf_size)\\)'))) > 0)
FROM read_document('test/data/hostile/**/*.{pdf,xml}', ignore_errors := true, include_raw := false,
                   llm := 'fallback', llm_input := '$input', llm_model := 'erpl-edi-replay-valid', llm_timeout := 60);
SQL
) 2>&1) || { echo "FAIL: llm := 'fallback', llm_input := '$input' died under ulimit -v ${CAP_MB} MiB:"; echo "$out" | tail -5; exit 1; }
	out=$(printf "%s\n" "$out" | tail -1) # CREATE SECRET prints "true" first
	IFS=, read -r files errors extracted refused render other no_text sent_over_limit <<<"$out"
	[ "$files" = "$want_files" ] && [ "$other" = 0 ] && [ "$sent_over_limit" = 0 ] && [ $((errors - refused)) = "$want_errors" ] &&
		[ $((extracted + refused)) = "$none_count" ] && { [ "$input" = images ] || [ "$render" = 0 ]; } || {
		echo "FAIL: hostile battery with llm := 'fallback', llm_input := '$input' under ulimit -v ${CAP_MB} MiB:" \
			"files,errors,extracted,llm.limit/render,llm.render,other llm errors,llm.no_text,sent past a limit = $out;" \
			"expected $want_files files, $want_errors errors besides llm.limit/render, $none_count extracted or refused"
		exit 1
	}
	echo "ok   hostile battery with llm := 'fallback', llm_input := '$input' under ulimit -v ${CAP_MB} MiB:" \
		"$files files, $errors errors ($refused llm.limit/llm.render), $extracted extracted ($no_text llm.no_text)"
done
kill $replay 2>/dev/null

# The segments column of a large EDI file (ADR 0012): one message of just under 16 MiB, the default
# maximum_object_size, with 409,197 segments (with much shorter ones the file is over limit.nodes and nothing is read).
# The column repeats every segment as SQL values, outside the parser's budgets: a result or an error of DuckDB, never a
# crash.
python3 -I - "$tmp/big.edi" <<'PY'
import sys
head = "UNB+UNOC:3+S+R+260101:1200+1'UNH+1+INVOIC:D:96A:UN'BGM+380+BIG-1+9'"
segment = "FTX+AAI+++" + "x" * 30 + "'"
count = (16 * 1024 * 1024 - len(head) - 64) // len(segment)
open(sys.argv[1], "w").write(head + segment * count + "UNT+%d+1'UNZ+1+1'" % (count + 3))
PY
out=$( (ulimit -v $((CAP_MB * 1024)); "$DUCKDB" -unsigned -csv -noheader :memory: <<SQL
LOAD '$EXT'; LOAD json;
SET threads = 4;
SELECT count(*), count(error), coalesce(sum(len(segments)), 0)
FROM read_document('$tmp/big.edi', include_segments := true, ignore_errors := true);
SQL
) 2>&1) && status=0 || status=$?
if [ "$status" = 0 ]; then
	# 409197 FTX segments, UNH, BGM and UNT
	[ "$out" = "1,0,409200" ] || { echo "FAIL: segments of a 16 MiB file: $out"; exit 1; }
elif [ "$status" != 1 ] || ! grep -qE 'Out of Memory|limit\.' <<<"$out"; then
	echo "FAIL: segments of a 16 MiB file died under ulimit -v ${CAP_MB} MiB (status $status):"
	echo "$out" | tail -5
	exit 1
fi
echo "ok   segments of a 16 MiB EDI file under ulimit -v ${CAP_MB} MiB: $(tail -1 <<<"$out")"

# Many hostile files in parallel: memory grows with threads x per-file budget, so the per-file decode
# budget must stay small for small files. 32 threads read 32 copies of the flate bomb (1 MiB that
# inflates past any budget); peak RSS must stay under RSS_CAP_MB (it was 7.1 GiB with a flat 256 MiB
# budget per file).
RSS_CAP_MB="${RSS_CAP_MB:-2048}"
peak=$(python3 - "$DUCKDB" "$EXT" <<'PY'
import resource, subprocess, sys
duckdb, ext = sys.argv[1], sys.argv[2]
sql = f"""LOAD '{ext}'; SET threads = 32;
SELECT count(*) FILTER (WHERE error.rule = 'limit.decoded_bytes')
FROM read_invoice([repeat('./', i::INT) || 'test/data/hostile/pdf/flate_bomb.pdf' FOR i IN range(32)], ignore_errors := true);"""
r = subprocess.run([duckdb, '-unsigned', '-csv', '-noheader', ':memory:', '-c', sql], capture_output=True, text=True)
rows = r.stdout.strip()
print(f"{rows} {resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss // 1024}")
PY
)
set -- $peak
[ "${1:-}" = 32 ] || { echo "FAIL: 32 parallel flate bombs: expected 32 limit.decoded_bytes rows, got '${1:-}'"; exit 1; }
[ "$2" -le "$RSS_CAP_MB" ] || { echo "FAIL: 32 parallel flate bombs peaked at $2 MiB RSS (cap $RSS_CAP_MB MiB)"; exit 1; }
echo "ok   32 parallel flate bombs: 32 limit rows, peak RSS $2 MiB (cap $RSS_CAP_MB MiB)"
