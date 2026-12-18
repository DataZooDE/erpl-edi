#!/usr/bin/env bash
# The W2 Rust gate: unit + integration tests, including the external oracles (veraPDF 1.30.4, Mustang 2.27.0,
# poppler pdftotext/pdfdetach/pdfinfo/pdfimages). A missing tool fails; nothing is skipped silently.
#   ERPL_EDI_VERAPDF      veraPDF launcher (default: verapdf on PATH)
#   ERPL_EDI_MUSTANG_JAR  Mustang-CLI-2.27.0.jar (default: <repo>/build/oracle/mustang.jar, scripts/oracle_tools.sh)
set -euo pipefail
cd "$(dirname "$0")"
for t in pdftotext pdfdetach pdfinfo pdfimages java; do
	command -v "$t" >/dev/null || { echo "check.sh: required tool $t is missing" >&2; exit 1; }
done
export ERPL_EDI_MUSTANG_JAR="${ERPL_EDI_MUSTANG_JAR:-$PWD/../build/oracle/mustang.jar}"
# erpl-edi-llmtools is dev-only (ADR 0010) and stays out of make gate: make llmtools_check runs its tests.
cargo test --workspace --exclude erpl-edi-llmtools --locked "$@"
