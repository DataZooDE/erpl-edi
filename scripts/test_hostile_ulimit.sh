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
