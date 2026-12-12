#!/usr/bin/env bash
# P1 story 3: read_invoice over http:// through DuckDB's file system. Serves test/data/committed
# from a loopback python http.server and reads a PDF, a CII and a UBL invoice from it with httpfs.
# Needs network once for INSTALL httpfs (the official extension for this DuckDB version): without
# it the test is skipped, unless ERPL_EDI_REQUIRE_REMOTE=1 (CI, make gate) makes that a failure.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
DUCKDB="${DUCKDB:-build/release/duckdb}"
EXT="${ERPL_EDI_EXTENSION:-build/release/extension/erpl_edi/erpl_edi.duckdb_extension}"
PORT="${PORT:-$((20000 + RANDOM % 20000))}"
python3 -m http.server "$PORT" --bind 127.0.0.1 --directory test/data/committed >/dev/null 2>&1 &
srv=$!
trap 'kill $srv 2>/dev/null || true' EXIT
up=0
for _ in $(seq 50); do curl -fs "http://127.0.0.1:$PORT/" >/dev/null && { up=1; break; }; sleep 0.1; done
[ "$up" = 1 ] || { echo "FAIL remote read: the loopback http.server on port $PORT did not start"; exit 1; }
base="http://127.0.0.1:$PORT"
if ! "$DUCKDB" -unsigned :memory: -c "INSTALL httpfs;" >/dev/null 2>&1; then
	if [ "${ERPL_EDI_REQUIRE_REMOTE:-0}" = 1 ]; then
		echo "FAIL remote read: INSTALL httpfs failed (no network?)"; exit 1
	fi
	echo "SKIP remote read: INSTALL httpfs failed (no network); set ERPL_EDI_REQUIRE_REMOTE=1 to fail instead"
	exit 0
fi
out=$("$DUCKDB" -unsigned -csv -noheader :memory: <<SQL 2>&1
LOAD '$EXT'; LOAD json; INSTALL httpfs; LOAD httpfs;
SELECT format, container, number, totals.payable
FROM read_invoice(['$base/akretion/pdf/invoice_EN16931.pdf',
                   '$base/kosit/standard/01.01a-INVOICE_uncefact.xml',
                   '$base/kosit/standard/01.01a-INVOICE_ubl.xml'])
ORDER BY container, format;
SQL
)
expected="zugferd,pdf,F20260023,104.9000
xrechnung,xml,123456XX,336.9000
xrechnung,xml,123456XX,336.9000"
if [ "$out" = "$expected" ]; then
	echo "ok   remote read over http (3 invoices)"
else
	echo "FAIL remote read over http:"; echo "$out"; exit 1
fi

# A missing object (HTTP 404) in a list is an error row under ignore_errors, never a failed job, and a
# row with kind io in validate_document.
out=$("$DUCKDB" -unsigned -csv -noheader :memory: <<SQL 2>&1
LOAD '$EXT'; LOAD json; INSTALL httpfs; LOAD httpfs;
SELECT status, error.rule
FROM read_invoice(['$base/kosit/standard/01.01a-INVOICE_ubl.xml', '$base/kosit/no_such_invoice.xml'],
                  ignore_errors := true)
ORDER BY filename;
SELECT kind, rule, document_index IS NULL
FROM validate_document(['$base/kosit/standard/01.01a-INVOICE_ubl.xml', '$base/kosit/no_such_invoice.xml'])
WHERE kind = 'io';
SQL
) || true
expected="error,read.io
ok,NULL
io,read.io,true"
if [ "$out" = "$expected" ]; then
	echo "ok   remote 404 is an error row (read_invoice) and an io row (validate_document)"
else
	echo "FAIL remote 404:"; echo "$out"; exit 1
fi
