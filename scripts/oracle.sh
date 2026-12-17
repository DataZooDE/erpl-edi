#!/usr/bin/env bash
# make oracle (ADR 0005): every invoice erpl_edi writes must pass the official validators.
#   1. Every committed sample invoice that check_invoice accepts is written as xrechnung (UBL and CII), peppol, ubl
#      and cii, and so are the example billing tables (examples/05_billing_to_xrechnung.sql). For Peppol the parties
#      get GLN participant ids, as the German samples address them by email, which Peppol does not allow.
#   2. KoSIT validator 1.6.3 checks the XRechnung files (configuration 2026-08-31) and the Peppol files (3.0.21),
#      Mustang 2.27.0 the plain CII files. Every file must be accepted; the script fails and lists the others.
#   3. The lxml oracle reads every business term of each sample and of the lossless file written from it; they must be
#      equal but for what ADR 0005 names (scripts/golden_write.py).
#   4. ZUGFeRD (ADR 0007): the same samples as PDFs in the en16931 and xrechnung profiles; veraPDF 1.30.4 (PDF/A-3b)
#      and Mustang check every PDF, KoSIT the xrechnung.xml extracted from each xrechnung PDF (pdfdetach, poppler).
#   5. EDI (ADR 0006, decision 17): the samples EDIFACT can carry (allow_lossy) as D96A and D01B, the committed EDI
#      invoices in their own syntax, example 08 and every interchange the core tests write go to Smooks 2.1.0 (EDIFACT
#      D96A/D01B schemas, Apache Daffodil) and stupidedi 1.5.2 (X12 004010 810); the mutants in
#      test/data/edi_oracle_mutants must be rejected, or the checks prove nothing.
#   6. KSeF (ADR 0009): the FA(3) samples written back, example 10 and the core writer tests' files go to xmllint
#      against the official FA(3) schema (scripts/oracle_ksef.sh).
#   7. SAP billing IDoc -> XRechnung (ADR 0011): the synthetic German SD billing INVOIC02 read with
#      invoic02_to_invoice, completed from master data as guide 04 section 6 shows, written as XRechnung; KoSIT checks
#      it. Then every committed XRechnung sample that encodes goes invoice_to_invoic02 -> IDoc file ->
#      invoic02_to_invoice, completed from its original file, written in its own syntax; KoSIT checks each, and
#      scripts/golden_idoc_xrechnung.py compares every term INVOIC02 carries with the original's (lxml oracle).
#      Needs an erpl_idoc with R1/R2 (skipped without one).
# Plain UBL has no official validator outside XRechnung and Peppol; it is checked against the XSD when written.
set -euo pipefail
cd "$(dirname "$0")/.."
EXT=${EXT:-build/release/extension/erpl_edi/erpl_edi.duckdb_extension}
DUCKDB=${DUCKDB:-build/release/duckdb}
[ -f build/oracle/kosit-validator.jar ] && [ -f build/oracle/smooks-edi/classes/oracle/Check.class ] &&
	[ -d build/oracle/gems/gems/stupidedi-1.5.2 ] || scripts/oracle_tools.sh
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
COPY (SELECT *, target(filename) AS target FROM samples s WHERE writable(s, 'zugferd', NULL)) TO '$RUN/zugferd' (FORMAT zugferd, file_column 'target', allow_lossy true);
COPY (SELECT *, target(filename) AS target FROM samples s WHERE writable(s, 'xrechnung', 'cii')) TO '$RUN/zugferd-xrechnung' (FORMAT zugferd, profile 'xrechnung', language 'en', file_column 'target', allow_lossy true);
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

# the example writes build/example-out/xrechnung/*.xml (and checks its own values)
scripts/run_examples.sh examples/05_billing_to_xrechnung.sql >/dev/null || { echo "example 05 failed"; exit 1; }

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
kosit xrechnung "$RUN/report-example" build/example-out/xrechnung/*.xml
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

# ZUGFeRD PDFs: PDF/A-3b (veraPDF), the whole PDF (Mustang), the XRechnung inside (KoSIT)
pdfs=("$RUN"/zugferd/*.pdf "$RUN"/zugferd-xrechnung/*.pdf)
if [ ${#pdfs[@]} -gt 0 ]; then
	build/oracle/verapdf/verapdf --flavour 3b --format text "${pdfs[@]}" >"$RUN/verapdf.txt" 2>&1 || true
	pass=$(grep -c '^PASS ' "$RUN/verapdf.txt" || true)
	echo "verapdf (3b): ${#pdfs[@]} PDFs, $pass pass"
	if [ "$pass" -ne ${#pdfs[@]} ]; then
		grep -v '^PASS ' "$RUN/verapdf.txt" | head -20 | sed 's/^/  /'
		failed=1
	fi
	# Mustang has no scenario for the XRechnung extension: its code lists (XR01, XR03 ...) break Mustang's EN 16931
	# BR-CL-10/21, on KoSIT's own extension samples as much as on ours. KoSIT, below, checks those files.
	mkdir -p "$RUN/mustang-zugferd-xrechnung"
	for f in "$RUN"/zugferd-xrechnung/*.pdf; do
		case "$(basename "$f")" in kosit_extension_*) ;; *) ln -sf "$(realpath "$f")" "$RUN/mustang-zugferd-xrechnung/" ;; esac
	done
	for dir in zugferd mustang-zugferd-xrechnung; do
		n=$(ls "$RUN/$dir"/*.pdf 2>/dev/null | wc -l)
		[ "$n" -gt 0 ] || continue
		if java -jar build/oracle/mustang.jar --action validateExpectValid --directory "$RUN/$dir" --no-notices >"$RUN/mustang-$dir.txt" 2>&1; then
			echo "mustang ($dir): $n PDFs, all valid"
		else
			echo "mustang ($dir): not all valid, see $RUN/mustang-$dir.txt"
			failed=1
		fi
	done
	mkdir -p "$RUN/zugferd-xrechnung-xml"
	for f in "$RUN"/zugferd-xrechnung/*.pdf; do
		b=$(basename "$f" .pdf) # the file_column target keeps its .xml: KoSIT names a report after the name without it
		pdfdetach -save 1 -o "$RUN/zugferd-xrechnung-xml/${b%.xml}.xml" "$f"
	done
	kosit xrechnung "$RUN/report-zugferd-xrechnung" "$RUN"/zugferd-xrechnung-xml/*.xml
fi
uv run --quiet --script scripts/golden_write.py "$RUN/lossless/manifest.csv" || failed=1

# ---- EDI ----
"$DUCKDB" -unsigned -no-agent -c "
LOAD '$EXT';
-- prepared_at is local time in the session zone; stupidedi refuses an ISA time ahead of its UTC clock
SET TimeZone = 'UTC';
CREATE MACRO target(f, i) AS regexp_replace(replace(f, 'test/data/committed/', ''), '[^A-Za-z0-9._-]', '_', 'g') || '_' || i;
CREATE MACRO writable(s, f) AS len(list_filter(check_invoice(s, f, allow_lossy := true), lambda p: p.severity = 'error')) = 0;
CREATE TABLE xml AS SELECT * FROM read_invoice('test/data/committed/**/*.xml', ignore_errors := true) WHERE status IN ('ok', 'warning');
CREATE TABLE edi AS SELECT * FROM read_invoice(['test/data/committed/staedi/*', 'test/data/committed/smooks/*',
    'test/data/committed/stupidedi/*', 'test/data/committed/edinet/*'], ignore_errors := true)
WHERE format IN ('edifact', 'x12') AND status <> 'not_an_invoice';
COPY (SELECT *, target(filename, document_index) AS target, row_number() OVER (ORDER BY filename) AS ctl FROM xml s WHERE writable(s, 'edifact'))
TO '$RUN/edifact' (FORMAT edifact, sender 'ORACLE', receiver 'PARTNER', control_column 'ctl', file_column 'target', allow_lossy true);
COPY (SELECT *, target(filename, document_index) AS target, row_number() OVER (ORDER BY filename) AS ctl FROM xml s WHERE writable(s, 'edifact'))
TO '$RUN/edifact-d01b' (FORMAT edifact, version 'D01B', sender 'ORACLE', receiver 'PARTNER', control_column 'ctl', file_column 'target', allow_lossy true);
COPY (SELECT *, 'edi_' || target(filename, document_index) AS target, row_number() OVER (ORDER BY filename) AS ctl FROM edi s WHERE format = 'edifact' AND writable(s, 'edifact'))
TO '$RUN/edifact-edi' (FORMAT edifact, sender 'ORACLE', receiver 'PARTNER', control_column 'ctl', file_column 'target', allow_lossy true);
COPY (SELECT *, 'edi_' || target(filename, document_index) AS target, row_number() OVER (ORDER BY filename) AS ctl FROM edi s WHERE format = 'x12' AND writable(s, 'x12'))
TO '$RUN/x12' (FORMAT x12, sender 'ORACLE', receiver 'PARTNER', sender_scheme 'ZZ', receiver_scheme 'ZZ', control_column 'ctl', file_column 'target', allow_lossy true);
" >/dev/null
scripts/run_examples.sh examples/08_billing_to_edi.sql >/dev/null || { echo "example 08 failed"; exit 1; }
# every interchange the core tests write; built each time, so a stale binary cannot leave the directory empty
make -f make/edi.mk core_tests >/dev/null
mkdir -p "$RUN/core"
ERPL_EDI_ORACLE_DIR="$RUN/core" build/core/core_tests "[write_edi]" >/dev/null
core=("$RUN"/core/*)
echo "core tests: ${#core[@]} interchanges kept"
[ ${#core[@]} -ge 8 ] || { echo "  expected at least 8 (Keep() in test/cpp/test_write_edi.cpp)"; failed=1; }
edi_check() { # label expect(OK|FAIL) command... files...; prints a summary, sets failed on any surprise
	local label=$1 expect=$2
	shift 2
	local out
	out=$("$@" 2>&1 || true)
	local ok fail
	ok=$(grep -c '^OK ' <<<"$out" || true)
	fail=$(grep -c '^FAIL ' <<<"$out" || true)
	echo "$label: $ok OK, $fail rejected (expected: all $expect)"
	if [ "$expect" = OK ]; then
		[ "$fail" -eq 0 ] && [ "$ok" -gt 0 ] || { grep '^FAIL ' <<<"$out" | head -10 | sed 's/^/  /'; failed=1; }
	else
		[ "$ok" -eq 0 ] && [ "$fail" -gt 0 ] || { grep '^OK ' <<<"$out" | sed 's/^/  ACCEPTED (a mutant): /'; failed=1; }
	fi
}
smooks() { java -cp "build/oracle/smooks-edi/classes:build/oracle/smooks-edi/lib/*" oracle.Check "$@"; }
stupidedi() { GEM_HOME=build/oracle/gems GEM_PATH=build/oracle/gems ruby scripts/oracle_edi/x12/check.rb "$@"; }
d96a=("$RUN"/edifact/*.edi "$RUN"/edifact-edi/*.edi build/example-out/edifact/*.edi test/data/edi_golden/*.edi)
for f in "$RUN"/core/*.edi; do case "$f" in *d01b*) ;; *) d96a+=("$f") ;; esac; done
edi_check "smooks (d96a)" OK smooks d96a "${d96a[@]}"
edi_check "smooks (d01b)" OK smooks d01b "$RUN"/edifact-d01b/*.edi "$RUN"/core/*d01b*.edi
x12=("$RUN"/x12/*.x12 build/example-out/x12/*.x12 test/data/edi_golden/*.x12 "$RUN"/core/*.x12)
edi_check "stupidedi (004010 810)" OK stupidedi "${x12[@]}"
edi_check "smooks mutants" FAIL smooks d96a test/data/edi_oracle_mutants/edifact_*
edi_check "stupidedi mutants" FAIL stupidedi test/data/edi_oracle_mutants/x12_*

# ---- SAP billing IDoc -> XRechnung (ADR 0011, Tests 2 b) ----
# The story of guide 04 section 6 on the synthetic German SD billing sample: invoic02_to_invoice with the SD mapping,
# the terms INVOIC02 does not carry from master data, check_invoice [], COPY (FORMAT xrechnung), KoSIT.
# test/sql/invoic02_xrechnung.test reads the same file back against samples/synthetic/HAND-READ.md. The reverse needs
# erpl_idoc with R1/R2 (no community release yet): a local build in ERPL_EDI_IDOC_R1_EXT_DIR or build/erpl_idoc_local;
# without one the step is skipped, and fails with ERPL_EDI_REQUIRE_IDOC=1.
IDOC_R1_DIR=${ERPL_EDI_IDOC_R1_EXT_DIR:-}
[ -z "$IDOC_R1_DIR" ] && [ -d build/erpl_idoc_local ] && IDOC_R1_DIR=build/erpl_idoc_local
if [ -n "$IDOC_R1_DIR" ]; then
	mkdir -p "$RUN/idoc-xrechnung"
	"$DUCKDB" -unsigned -no-agent -c "
LOAD '$EXT';
SET extension_directory = '$IDOC_R1_DIR';
LOAD erpl_idoc;
CREATE TABLE sd_billing_map (kind VARCHAR, source VARCHAR, target VARCHAR, direction VARCHAR, note VARCHAR);
INSERT INTO sd_billing_map VALUES
  ('tax_code', 'S/19', 'A1', 'in', 'output tax, 19 %'),
  ('tax_code', 'S/7', 'A2', 'in', 'output tax, 7 %'),
  ('payment_means', '*', '58', NULL, 'SEPA credit transfer to the accounts in E1EDK28');
CREATE TABLE customers (kunnr VARCHAR, leitweg_id VARCHAR, einvoice_mail VARCHAR);
INSERT INTO customers VALUES ('0000200100', '04011000-12345-03', 'eingangsrechnungen@stadtwerke.example');
CREATE TABLE billing AS
SELECT i.* REPLACE (
         c.leitweg_id AS buyer_reference,
         struct_update(i.buyer, electronic_address := {'scheme': 'EM', 'id': c.einvoice_mail}) AS buyer,
         struct_update(i.seller, electronic_address := {'scheme': 'EM', 'id': 'rechnung@pumpenwerk.example'},
                       contact := {'name': 'Debitorenbuchhaltung', 'phone': i.seller.contact.phone,
                                   'email': 'rechnung@pumpenwerk.example'}) AS seller,
         NULL AS envelope,
         list_transform(i.lines, lambda l: struct_update(l, despatch_advice_reference := NULL)) AS lines)
FROM invoic02_to_invoice('test/data/committed/idoc/samples/synthetic/invoic02_de_sd_billing.idoc',
                         'test/data/committed/idoc/invoic02.dict.csv', mapping := 'sd_billing_map') i
LEFT JOIN customers c ON c.kunnr = list_filter(i.buyer.ids, lambda x: x.scheme IS NULL)[1].id;
SELECT CASE WHEN count(*) = 1 AND bool_and(len(check_invoice(b, 'xrechnung')) = 0) THEN 'ok'
            ELSE error('the SAP billing IDoc is not complete for XRechnung') END FROM billing b;
COPY (FROM billing) TO '$RUN/idoc-xrechnung' (FORMAT xrechnung);
" >/dev/null
	idoc_xr=("$RUN"/idoc-xrechnung/*.xml)
	[ ${#idoc_xr[@]} -eq 1 ] || { echo "idoc-xrechnung: expected 1 file, got ${#idoc_xr[@]}"; failed=1; }
	echo "SAP billing IDoc -> XRechnung (${idoc_xr[*]}):"
	kosit xrechnung "$RUN/report-idoc-xrechnung" "${idoc_xr[@]}"

	# Tests 2 (a), derived: every committed XRechnung sample that encodes (the frozen records' INDEX.csv) goes
	# invoice_to_invoic02 -> IDoc file -> invoic02_to_invoice, completed from the original file with what check_invoice
	# names (test/sql/invoic02_xrechnung_derived.test, which also asserts the three that do not pass and why), written
	# in the original's syntax. KoSIT checks every file; the lxml oracle compares each with its original on every term
	# INVOIC02 carries (scripts/golden_idoc_xrechnung.py).
	mkdir -p "$RUN/idoc-derived/ubl" "$RUN/idoc-derived/cii"
	"$DUCKDB" -unsigned -no-agent -c "
LOAD '$EXT';
SET extension_directory = '$IDOC_R1_DIR';
LOAD erpl_idoc;
CREATE TABLE overlay AS
SELECT kind, source, coalesce(target, '') AS target, note, CASE WHEN kind = 'vendor' AND source <> '*' THEN 'both' END AS direction
FROM read_csv('test/data/golden/invoic02_records/mapping.csv', all_varchar := true, header := true)
UNION ALL SELECT 'not_carried', 'reader_warning', 'accept', 'round trip', NULL;
CREATE TABLE rt_map AS
SELECT d.kind, d.source, d.target, d.direction, d.note FROM invoic02_default_mapping() d
WHERE NOT EXISTS (SELECT 1 FROM overlay o WHERE o.kind = d.kind AND o.source = d.source)
UNION ALL BY NAME SELECT * FROM overlay;
SET VARIABLE frozen = (SELECT list(file ORDER BY file) FROM read_csv('test/data/golden/invoic02_records/INDEX.csv', all_varchar := true, header := true) WHERE result = 'frozen');
CREATE TABLE orig AS FROM read_invoice(getvariable('frozen')) WHERE format = 'xrechnung';
CREATE TABLE recs AS FROM invoice_to_invoic02('orig', 'test/data/committed/idoc/invoic02.dict.csv', 'test/data/committed/idoc/invoic02.structure.csv', mapping := 'rt_map');
COPY (SELECT raw_record FROM recs ORDER BY document_key, record_index) TO '$RUN/idoc-derived/derived.idoc' (FORMAT sap_idoc, framing 'lf', dict 'test/data/committed/idoc/invoic02.dict.csv');
CREATE TABLE done AS
SELECT b.* REPLACE (
         o.filename AS filename, o.buyer_reference AS buyer_reference,
         struct_update(b.buyer, electronic_address := o.buyer.electronic_address) AS buyer,
         struct_update(b.seller, electronic_address := o.seller.electronic_address, contact := o.seller.contact) AS seller,
         struct_update(b.payment, means_code := o.payment.means_code, accounts := o.payment.accounts,
                       terms := coalesce(b.payment.terms, o.payment.terms)) AS payment,
         list_transform(b.lines, lambda l: struct_update(l, purchase_order_reference := NULL,
                        price := CASE WHEN o.syntax = 'cii' THEN struct_update(l.price, base_unit := NULL) ELSE l.price END)) AS lines)
FROM invoic02_to_invoice('$RUN/idoc-derived/derived.idoc', 'test/data/committed/idoc/invoic02.dict.csv', mapping := 'rt_map') b
JOIN (SELECT *, row_number() OVER (ORDER BY filename) AS k FROM orig) o ON o.k = b.document_index + 1 AND o.number = b.number;
CREATE TABLE syn AS SELECT filename, syntax AS __syn FROM orig;
CREATE MACRO target(f) AS regexp_replace(replace(f, 'test/data/committed/', ''), '[^A-Za-z0-9._-]', '_', 'g');
CREATE TABLE ready AS
SELECT d.*, 'ubl' AS __syntax, target(d.filename) AS __target FROM (SELECT d.* FROM done d JOIN syn USING (filename) WHERE __syn = 'ubl') d
WHERE len(check_invoice(d, 'xrechnung', syntax := 'ubl')) = 0
UNION ALL
SELECT d.*, 'cii', target(d.filename) FROM (SELECT d.* FROM done d JOIN syn USING (filename) WHERE __syn = 'cii') d
WHERE len(check_invoice(d, 'xrechnung', syntax := 'cii')) = 0;
SELECT CASE WHEN count(*) = 24 THEN 'ok' ELSE error('idoc-derived: ' || count(*) || ' files pass check_invoice, expected 24') END FROM ready;
COPY (SELECT * EXCLUDE (__syntax) FROM ready WHERE __syntax = 'ubl') TO '$RUN/idoc-derived/ubl' (FORMAT xrechnung, file_column '__target', OVERWRITE);
COPY (SELECT * EXCLUDE (__syntax) FROM ready WHERE __syntax = 'cii') TO '$RUN/idoc-derived/cii' (FORMAT xrechnung, syntax 'cii', file_column '__target', OVERWRITE);
COPY (SELECT filename, '$RUN/idoc-derived/' || __syntax || '/' || __target FROM ready ORDER BY ALL) TO '$RUN/idoc-derived/manifest.csv' (HEADER false);
" >/dev/null || { echo "idoc-derived: FAIL (the SQL stopped)"; failed=1; }
	echo "SAP billing IDoc -> XRechnung, derived samples:"
	kosit xrechnung "$RUN/report-idoc-derived-ubl" "$RUN"/idoc-derived/ubl/*.xml
	kosit xrechnung "$RUN/report-idoc-derived-cii" "$RUN"/idoc-derived/cii/*.xml
	uv run --quiet --script scripts/golden_idoc_xrechnung.py "$RUN/idoc-derived/manifest.csv" \
		test/data/golden/invoic02_records/mapping.csv || failed=1
elif [ -n "${ERPL_EDI_REQUIRE_IDOC:-}" ]; then
	echo "idoc-xrechnung: FAIL no erpl_idoc with R1/R2 (ERPL_EDI_IDOC_R1_EXT_DIR, build/erpl_idoc_local)"
	failed=1
else
	echo "idoc-xrechnung: SKIP no erpl_idoc with R1/R2 (ERPL_EDI_IDOC_R1_EXT_DIR, build/erpl_idoc_local)"
fi

# ---- KSeF FA(3) ----
EXT="$EXT" DUCKDB="$DUCKDB" scripts/oracle_ksef.sh build || failed=1
exit $failed
