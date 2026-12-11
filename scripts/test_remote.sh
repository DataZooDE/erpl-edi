#!/usr/bin/env bash
# P1 story 3: read_invoice over http:// through DuckDB's file system. Serves test/data/committed
# from a loopback python http.server and reads a PDF, a CII and a UBL invoice from it with httpfs.
# Needs network once for INSTALL httpfs (the official extension for this DuckDB version).
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
DUCKDB="${DUCKDB:-build/release/duckdb}"
EXT="${ERPL_EDI_EXTENSION:-build/release/extension/erpl_edi/erpl_edi.duckdb_extension}"
PORT="${PORT:-$((20000 + RANDOM % 20000))}"
python3 -m http.server "$PORT" --bind 127.0.0.1 --directory test/data/committed >/dev/null 2>&1 &
srv=$!
trap 'kill $srv 2>/dev/null || true' EXIT
for _ in $(seq 50); do curl -fs "http://127.0.0.1:$PORT/" >/dev/null && break; sleep 0.1; done
base="http://127.0.0.1:$PORT"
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
