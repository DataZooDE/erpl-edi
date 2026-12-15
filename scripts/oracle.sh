#!/usr/bin/env bash
# make oracle (ADR 0005): every invoice erpl_edi writes must pass the official validators.
#   1. Every committed sample invoice that check_invoice accepts is written as xrechnung (UBL and CII), peppol, ubl
#      and cii, and so are the example billing tables (examples/05_billing_to_xrechnung.sql). For Peppol the parties
#      get GLN participant ids, as the German samples address them by email, which Peppol does not allow.
#   2. KoSIT validator 1.6.3 checks the XRechnung files (configuration 2026-08-31) and the Peppol files (3.0.21),
#      Mustang 2.27.0 the plain CII files. Every file must be accepted; the script fails and lists the others.
#   3. The lxml oracle reads every business term of each sample and of the lossless file written from it; they must be
#      equal but for what ADR 0005 names (scripts/golden_write.py).
# Plain UBL has no official validator outside XRechnung and Peppol; it is checked against the XSD when written.
set -euo pipefail
cd "$(dirname "$0")/.."
EXT=${EXT:-build/release/extension/erpl_edi/erpl_edi.duckdb_extension}
DUCKDB=${DUCKDB:-build/release/duckdb}
[ -f build/oracle/kosit-validator.jar ] || scripts/oracle_tools.sh
unset _JAVA_OPTIONS
RUN=build/oracle-run
rm -rf build/oracle-run
mkdir -p "$RUN"

"$DUCKDB" -unsigned -no-agent -c "
LOAD '$EXT';
CREATE TABLE samples AS
SELECT * FROM read_invoice('test/data/committed/**/*.xml', ignore_errors := true) WHERE status IN ('ok', 'warning');
CREATE MACRO target(f) AS regexp_replace(replace(f, 'test/data/committed/', ''), '[^A-Za-z0-9._-]', '_', 'g');
CREATE MACRO writable(s, f, syn) AS
    len(list_filter(check_invoice(s, f, syntax := syn, allow_lossy := true), lambda p: p.severity = 'error')) = 0;
COPY (SELECT *, target(filename) AS target FROM samples s WHERE writable(s, 'xrechnung', 'ubl')) TO '$RUN/xrechnung-ubl' (FORMAT xrechnung, file_column 'target', allow_lossy true);
COPY (SELECT *, target(filename) AS target FROM samples s WHERE writable(s, 'xrechnung', 'cii')) TO '$RUN/xrechnung-cii' (FORMAT xrechnung, syntax 'cii', file_column 'target', allow_lossy true);
-- the German samples address parties by email (EM), which Peppol does not allow: give them participant ids (GLN, 0088)
CREATE MACRO peppol_party(p, gln) AS struct_update(p, electronic_address := {'scheme': '0088', 'id': gln});
CREATE TABLE peppol_samples AS SELECT * REPLACE (peppol_party(seller, '4000001000005') AS seller,
    peppol_party(buyer, '4000001000012') AS buyer) FROM samples;
COPY (SELECT *, target(filename) AS target FROM peppol_samples s WHERE writable(s, 'peppol', NULL)) TO '$RUN/peppol' (FORMAT peppol, file_column 'target', allow_lossy true);
COPY (SELECT *, target(filename) AS target FROM samples s WHERE writable(s, 'ubl', NULL)) TO '$RUN/ubl' (FORMAT ubl, file_column 'target', allow_lossy true);
COPY (SELECT *, target(filename) AS target FROM samples s WHERE writable(s, 'cii', NULL)) TO '$RUN/cii' (FORMAT cii, file_column 'target', allow_lossy true);
-- lossless writes (no allow_lossy) for the term comparison of scripts/golden_write.py
CREATE MACRO lossless(s, f, syn) AS len(list_filter(check_invoice(s, f, syntax := syn),
    lambda p: p.severity = 'error' OR p.rule = 'write.not_carried')) = 0;
COPY (SELECT *, target(filename) AS target FROM samples s WHERE lossless(s, 'ubl', NULL)) TO '$RUN/lossless/ubl' (FORMAT ubl, file_column 'target');
COPY (SELECT *, target(filename) AS target FROM samples s WHERE lossless(s, 'cii', NULL)) TO '$RUN/lossless/cii' (FORMAT cii, file_column 'target');
COPY (SELECT *, target(filename) AS target FROM samples s WHERE lossless(s, 'xrechnung', 'ubl')) TO '$RUN/lossless/xrechnung-ubl' (FORMAT xrechnung, file_column 'target');
COPY (SELECT *, target(filename) AS target FROM samples s WHERE lossless(s, 'xrechnung', 'cii')) TO '$RUN/lossless/xrechnung-cii' (FORMAT xrechnung, syntax 'cii', file_column 'target');
COPY (SELECT filename, 'ubl/' || target(filename) FROM samples s WHERE lossless(s, 'ubl', NULL)
      UNION ALL SELECT filename, 'cii/' || target(filename) FROM samples s WHERE lossless(s, 'cii', NULL)
      UNION ALL SELECT filename, 'xrechnung-ubl/' || target(filename) FROM samples s WHERE lossless(s, 'xrechnung', 'ubl')
      UNION ALL SELECT filename, 'xrechnung-cii/' || target(filename) FROM samples s WHERE lossless(s, 'xrechnung', 'cii'))
TO '$RUN/lossless/manifest.csv' (HEADER false);
" >/dev/null
sed -i "s|,\([a-z-]*/\)|,$RUN/lossless/\1|" "$RUN/lossless/manifest.csv"

if [ -f examples/05_billing_to_xrechnung.sql ]; then
	mkdir -p "$RUN/example"
	(cd "$RUN/example" && "$OLDPWD/$DUCKDB" -unsigned -no-agent -c "LOAD '$OLDPWD/$EXT'; .read $OLDPWD/examples/05_billing_to_xrechnung.sql" >/dev/null)
fi

failed=0
kosit() { # scenario dir files...
	local config=$1 out=$2
	shift 2
	[ $# -gt 0 ] || return 0
	mkdir -p "$out"
	java -jar build/oracle/kosit-validator.jar -s "build/oracle/$config/scenarios.xml" -r "build/oracle/$config" -o "$out" "$@" >"$out/log.txt" 2>&1 || true
	local bad=0
	for f in "$@"; do
		local report="$out/$(basename "${f%.xml}")-report.xml"
		if ! grep -q '<rep:assessment><rep:accept>' "$report" 2>/dev/null; then
			echo "  REJECTED by KoSIT ($config): $f"
			bad=$((bad + 1))
		fi
	done
	echo "$config: $# files, $(($# - bad)) accepted"
	[ $bad -eq 0 ] || failed=1
}
shopt -s nullglob
# one report directory per input directory: the reports are named after the file
kosit xrechnung "$RUN/report-xrechnung-ubl" "$RUN"/xrechnung-ubl/*.xml
kosit xrechnung "$RUN/report-xrechnung-cii" "$RUN"/xrechnung-cii/*.xml
kosit xrechnung "$RUN/report-example" "$RUN"/example/out/*.xml
kosit peppol "$RUN/report-peppol" "$RUN"/peppol/*.xml
cii=("$RUN"/cii/*.xml)
if [ ${#cii[@]} -gt 0 ]; then
	if java -jar build/oracle/mustang.jar --action validateExpectValid --directory "$RUN/cii" --no-notices >"$RUN/mustang.txt" 2>&1; then
		echo "mustang (cii): ${#cii[@]} files, all valid"
	else
		grep -i "invalid" "$RUN/mustang.txt" | grep -o "([^)]*\.xml)" | sed 's/^/  REJECTED by Mustang: /' || true
		echo "mustang (cii): not all valid, see $RUN/mustang.txt"
		failed=1
	fi
fi
echo "ubl: $(ls "$RUN"/ubl/*.xml 2>/dev/null | wc -l) files written (XSD-checked by the writer)"
uv run --quiet --script scripts/golden_write.py "$RUN/lossless/manifest.csv" || failed=1
exit $failed
