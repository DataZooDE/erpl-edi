#!/usr/bin/env bash
# W1 (crew F16): COPY into an existing directory whose parent is read-only, as on a shared export
# folder. The files are staged inside the target, so the parent is never written; nothing is left
# behind. Root ignores file modes, so the check is skipped there.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
DUCKDB="${DUCKDB:-build/release/duckdb}"
EXT="${ERPL_EDI_EXTENSION:-build/release/extension/erpl_edi/erpl_edi.duckdb_extension}"
if [ "$(id -u)" = 0 ]; then echo "SKIP copy permissions: running as root"; exit 0; fi
dir=$(mktemp -d)
trap 'chmod -R u+w "$dir"; rm -rf "$dir"' EXIT
mkdir -p "$dir/parent/out"
chmod a-w "$dir/parent"
out=$("$DUCKDB" -unsigned -csv -noheader :memory: <<SQL 2>&1
LOAD '$EXT';
COPY (SELECT * EXCLUDE (filename, format, container, syntax, specification_id, status, error, warnings)
      FROM read_invoice('test/data/committed/kosit/standard/01.01a-INVOICE_ubl.xml'))
  TO '$dir/parent/out' (FORMAT xrechnung, allow_lossy true);
SQL
) || { echo "FAIL copy into a directory with a read-only parent:"; echo "$out"; exit 1; }
listing=$(ls -A "$dir/parent/out"; ls -A "$dir/parent")
if [ "$listing" = "$(printf '123456XX.xml\nout')" ]; then
	echo "ok   copy into a directory with a read-only parent, nothing left behind"
else
	echo "FAIL copy into a directory with a read-only parent, files:"; echo "$listing"; exit 1
fi
