#!/usr/bin/env bash
# ADR 0010 "Stripping and scans": end-to-end check of `erpl-edi-llmtools strip` (dev-only, not in make gate).
# 1. cargo test of the crate (poppler pdfdetach/pdftotext and qpdf as independent oracles).
# 2. Each PDF below, stripped, reads with the extension as a plain PDF: format 'none', status 'unrecognised', no
#    error, warning read.not_an_invoice (the inputs read as an invoice first); qpdf --check passes; pdftotext gives the
#    same text; stripping twice gives the same bytes.
# 3. The committed stripped fixture is what the tool produces today.
# External fixtures (make fixtures) are skipped when absent, unless ERPL_EDI_REQUIRE_FIXTURES=1.
# With --sweep, every PDF under test/data/external/{corpus-zf1,corpus-zf2,mustang-zf252} and test/data/committed that
# the extension reads as an invoice is checked the same way; files that do not strip cleanly are listed.
#   DUCKDB              DuckDB 2.0.1 shell (default build/release/duckdb)
#   ERPL_EDI_EXTENSION  the extension (default build/release/extension/erpl_edi/erpl_edi.duckdb_extension)
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
DUCKDB="${DUCKDB:-build/release/duckdb}"
EXT="${ERPL_EDI_EXTENSION:-build/release/extension/erpl_edi/erpl_edi.duckdb_extension}"
for t in qpdf pdftotext pdfdetach cargo "$DUCKDB"; do
	command -v "$t" >/dev/null || [ -x "$t" ] || { echo "FAIL llmtools: required tool $t is missing"; exit 1; }
done
[ -f "$EXT" ] || { echo "FAIL llmtools: extension $EXT not found (GEN=ninja make release, or set ERPL_EDI_EXTENSION)"; exit 1; }

(cd rust && cargo test -p erpl-edi-llmtools --locked -q)
(cd rust && cargo build -p erpl-edi-llmtools --release --locked -q)
TOOL=rust/target/release/erpl-edi-llmtools
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

read_row() { # format,status,error,[rules] of one file
	"$DUCKDB" -unsigned -no-agent -csv -noheader :memory: -c "LOAD '$EXT';
		SELECT format, status, coalesce(error.rule, 'NULL'), list_transform(warnings, lambda w: w.rule)
		FROM read_invoice('$1')" 2>&1
}

fails=0
check() { # check <pdf> [quiet]: 0 when it strips cleanly
	local in="$1" n out1 out2 got before
	n=$(printf '%s' "$in" | sha256sum | cut -c1-12)
	out1="$TMP/$n-1.pdf"; out2="$TMP/$n-2.pdf"
	before=$(read_row "$in")
	case "$before" in none,*) echo "FAIL $in: reads as format 'none' before stripping ($before)"; return 1;; esac
	"$TOOL" strip "$in" "$out1" 2>"$TMP/log" || { echo "FAIL $in: strip: $(cat "$TMP/log")"; return 1; }
	"$TOOL" strip "$in" "$out2" 2>/dev/null
	got=$(read_row "$out1")
	[ "$got" = 'none,unrecognised,NULL,[read.not_an_invoice]' ] || { echo "FAIL $in: stripped reads as: $got"; return 1; }
	qpdf --check "$out1" >"$TMP/qpdf" 2>&1 || { echo "FAIL $in: qpdf --check: $(grep -v '^PDF Version\|^File is' "$TMP/qpdf" | head -3)"; return 1; }
	cmp -s <(pdftotext "$in" - 2>/dev/null) <(pdftotext "$out1" - 2>/dev/null) || { echo "FAIL $in: pdftotext text differs"; return 1; }
	[ "$(sha256sum <"$out1")" = "$(sha256sum <"$out2")" ] || { echo "FAIL $in: two runs differ"; return 1; }
	grep -q '^xmp: KEPT' "$TMP/log" && echo "NOTE $in: $(grep '^xmp:' "$TMP/log")"
	[ "${2:-}" = quiet ] || echo "ok   $in ($(grep '^removed:' "$TMP/log"); $(sha256sum <"$out1" | cut -c1-16))"
	return 0
}

FIXED=(
	"test/data/committed/akretion/pdf/invoice_EN16931.pdf"
	"test/data/external/corpus-zf1/correct/Mustangproject/MustangGnuaccountingBeispielRE-20140519_499.pdf"
	"test/data/external/corpus-zf2/correct/Mustangproject/MustangGnuaccountingBeispielRE-20201121_508.pdf"
	"test/data/external/mustang-zf252/2. BASIC/B03_Taxifahrt/B03_01_Taxifahrt_fx.pdf"
)
for f in "${FIXED[@]}"; do
	if [ ! -f "$f" ]; then
		[ "${ERPL_EDI_REQUIRE_FIXTURES:-0}" = 1 ] && { echo "FAIL $f: fixture missing (make fixtures)"; fails=$((fails + 1)); continue; }
		echo "SKIP $f (fixture not fetched)"; continue
	fi
	check "$f" || fails=$((fails + 1))
done

# The committed stripped fixture (test/data/committed/llm/README.md) is reproducible from its source.
"$TOOL" strip test/data/committed/akretion/pdf/invoice_EN16931.pdf "$TMP/committed.pdf" 2>/dev/null
cmp -s "$TMP/committed.pdf" test/data/committed/llm/invoice_EN16931-stripped.pdf \
	&& echo "ok   test/data/committed/llm/invoice_EN16931-stripped.pdf is reproducible" \
	|| { echo "FAIL test/data/committed/llm/invoice_EN16931-stripped.pdf differs from a fresh strip"; fails=$((fails + 1)); }

if [ "${1:-}" = --sweep ]; then
	total=0 clean=0 skipped=0
	while IFS= read -r -d '' f; do
		case "$(read_row "$f")" in
			none,*|*Error*|*,error,*) skipped=$((skipped + 1)); continue;;
		esac
		total=$((total + 1))
		if check "$f" quiet; then clean=$((clean + 1)); fi
	done < <(find test/data/external/corpus-zf1 test/data/external/corpus-zf2 test/data/external/mustang-zf252 \
		test/data/committed -name '*.pdf' -print0 2>/dev/null | sort -z)
	echo "sweep: $clean of $total invoice PDFs strip cleanly ($skipped PDFs are not read as an invoice and were skipped)"
	[ "$clean" = "$total" ] || fails=$((fails + 1))
fi

[ "$fails" = 0 ] && echo "PASS llmtools" || { echo "FAIL llmtools: $fails check(s) failed"; exit 1; }
