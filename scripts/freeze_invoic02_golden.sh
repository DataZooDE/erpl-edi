#!/usr/bin/env bash
# Freezes the records of the current invoice_to_invoic02 (ADR 0011 decision 11) under
# test/data/golden/invoic02_records/: one CSV per committed e-invoice that encodes, all of the macro's columns,
# ordered by document_key and record_index. The refactored macro (ADR 0011 step 9) must reproduce them byte for
# byte, so they are frozen from the build BEFORE the refactor and never regenerated from a later one.
#
# Inputs: every file under test/data/committed/ that read_invoice reads with status ok or warning. Each one is
# encoded on its own (invoices := [path]) with
#   - the mapping: invoic02_default_mapping(), its rows replaced by (kind, source) from mapping.csv next to the
#     goldens (the customer mapping of test/sql/invoic02_records.test plus pass-through rows for other vendors,
#     PO numbers and units; the shipped not_carried refusals stay);
#   - a fixed control record (below), so nothing depends on the date.
# A file the macro rejects is listed in INDEX.csv with its rejection codes, and gets no CSV.
#
#   DUCKDB=... ERPL_EDI_EXT=... ERPL_EDI_IDOC_EXT_DIR=... scripts/freeze_invoic02_golden.sh [--check]
# Defaults: build/release/duckdb, build/release/extension/erpl_edi/erpl_edi.duckdb_extension, build/erpl_idoc_ext.
# ERPL_EDI_IDOC_EXT=<file> loads that erpl_idoc build instead of the one in the extension directory (a local build).
#
# --check writes nothing under test/data/golden: it runs the same freeze into a temporary directory and compares
# every file (INDEX.csv and each records CSV) byte for byte with the frozen ones. Exit 1 on any difference, naming
# the files. This is how the forward is held to the goldens while ADR 0011 changes the mapping and the macro.
set -euo pipefail
cd "$(dirname "$0")/.."
CHECK=""
case "${1:-}" in --check) CHECK=1 ;; "") ;; *) echo "usage: $0 [--check]" >&2; exit 2 ;; esac

DUCKDB="${DUCKDB:-build/release/duckdb}"
ERPL_EDI_EXT="${ERPL_EDI_EXT:-build/release/extension/erpl_edi/erpl_edi.duckdb_extension}"
IDOC_DIR="${ERPL_EDI_IDOC_EXT_DIR:-build/erpl_idoc_ext}"
OUT=test/data/golden/invoic02_records
DICT=test/data/committed/idoc/invoic02.dict.csv
STRUCT=test/data/committed/idoc/invoic02.structure.csv
CONTROL="{mandt: '001', sndpor: 'SAPEDI', sndprt: 'LS', sndprn: 'EINVOICE', rcvpor: 'SAPA4H', rcvprt: 'LS',
          rcvprn: 'A4HCLNT001', credat: DATE '2026-12-11', cretim: '093005'}"

for f in "$DUCKDB" "$ERPL_EDI_EXT"; do [ -f "$f" ] || { echo "missing: $f" >&2; exit 1; }; done
if [ -n "${ERPL_EDI_IDOC_EXT:-}" ]; then
  [ -f "$ERPL_EDI_IDOC_EXT" ] || { echo "missing: $ERPL_EDI_IDOC_EXT" >&2; exit 1; }
  load_idoc="LOAD '$ERPL_EDI_IDOC_EXT';"
else
  [ -n "$(find "$IDOC_DIR" -path '*v2.0.1*' -name erpl_idoc.duckdb_extension 2>/dev/null)" ] \
      || { echo "missing erpl_idoc for v2.0.1 under $IDOC_DIR (make idoc_extension)" >&2; exit 1; }
  load_idoc="SET extension_directory = '$IDOC_DIR'; LOAD erpl_idoc;"
fi

work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
GOLDEN=$OUT
[ -n "$CHECK" ] && { OUT="$work/out"; mkdir -p "$OUT"; cp "$GOLDEN/mapping.csv" "$OUT/"; }
# the shipped mapping's own columns: the direction column (ADR 0011) is left to the overlay rules, which give every
# shipped row its shipped direction and every overlay row without one 'out', as before the column existed
setup="LOAD '$ERPL_EDI_EXT';
$load_idoc
CREATE TABLE overlay AS FROM read_csv('$OUT/mapping.csv', all_varchar := true, header := true);
CREATE TABLE freeze_map AS
  SELECT d.kind, d.source, d.target, d.note FROM invoic02_default_mapping() d WHERE NOT EXISTS (SELECT 1 FROM overlay o WHERE o.kind = d.kind AND o.source = d.source)
  UNION ALL SELECT kind, source, coalesce(target, ''), note FROM overlay;
CREATE TABLE inv AS FROM read_invoice('test/data/committed/**/*', ignore_errors := true) WHERE status IN ('ok', 'warning');
CREATE TABLE rej AS FROM invoice_to_invoic02_rejections('inv', '$DICT', mapping := 'freeze_map');"

# 1. which files encode; INDEX.csv says why the others do not
"$DUCKDB" -no-agent -unsigned :memory: >/dev/null 2>"$work/err" <<SQL || { cat "$work/err" >&2; exit 1; }
$setup
COPY (SELECT i.filename AS file, count(DISTINCT i.document_index) AS documents,
             coalesce((SELECT string_agg(DISTINCT r.code || coalesce(' ' || r.kind || ':' || r.source, ''), '; ' ORDER BY r.code || coalesce(' ' || r.kind || ':' || r.source, ''))
                       FROM rej r WHERE r.filename = i.filename), 'frozen') AS result
      FROM inv i GROUP BY i.filename ORDER BY i.filename) TO '$work/index.csv' (HEADER);
SQL

rm -f "$OUT"/*.records.csv
{
  echo "$setup"
  tail -n +2 "$work/index.csv" | while IFS= read -r line; do
    case "$line" in *,frozen) ;; *) continue ;; esac
    file="${line%%,*}"
    name="${file#test/data/committed/}"; name="${name//\//__}.records.csv"
    echo "COPY (SELECT * FROM invoice_to_invoic02(['$file'], '$DICT', '$STRUCT', mapping := 'freeze_map', control := $CONTROL) ORDER BY document_key, record_index) TO '$OUT/$name' (HEADER);"
  done
} > "$work/freeze.sql"
"$DUCKDB" -no-agent -unsigned :memory: < "$work/freeze.sql" >/dev/null 2>"$work/err" || { cat "$work/err" >&2; exit 1; }
cp "$work/index.csv" "$OUT/INDEX.csv"

if [ -n "$CHECK" ]; then
  bad=0
  for f in "$GOLDEN"/INDEX.csv "$GOLDEN"/*.records.csv; do
    n=$(basename "$f")
    if [ ! -f "$OUT/$n" ]; then echo "FAIL $n: not written any more" >&2; bad=1
    elif ! cmp -s "$f" "$OUT/$n"; then echo "FAIL $n differs:" >&2; diff "$f" "$OUT/$n" | head -n 8 >&2; bad=1; fi
  done
  for f in "$OUT"/*.records.csv; do
    [ -f "$GOLDEN/$(basename "$f")" ] || { echo "FAIL $(basename "$f"): written, but not frozen" >&2; bad=1; }
  done
  [ "$bad" = 0 ] || exit 1
  echo "invoic02 goldens: $(ls "$GOLDEN"/*.records.csv | wc -l) records files and INDEX.csv byte-identical"
  exit 0
fi

ver=$("$DUCKDB" -no-agent -unsigned -csv -noheader :memory: -c "LOAD '$ERPL_EDI_EXT'; $load_idoc
  SELECT string_agg(extension_name || ' ' || extension_version, ', ' ORDER BY extension_name) FROM duckdb_extensions() WHERE extension_name IN ('erpl_edi', 'erpl_idoc');" 2>/dev/null | grep 'erpl_edi ' | sed 's/.*erpl_edi /erpl_edi /; s/"//g')
echo "frozen $(ls "$OUT"/*.records.csv | wc -l) of $(($(wc -l < "$OUT/INDEX.csv") - 1)) files with $ver"
