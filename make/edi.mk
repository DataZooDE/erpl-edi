# Worktrees of this repo (parallel streams) reuse the main checkout's vcpkg tree and Catch2.
EDI_MAIN ?= $(HOME)/Projects/datazoo/erpl-edi
# Set by extension-ci-tools when included from the Makefile; empty when edi.mk runs directly.
PROJ_DIR ?= ./
ifeq ($(strip $(PROJ_DIR)),)
PROJ_DIR := ./
endif

# erpl_edi convenience targets (included by the Makefile).

# The vcpkg tree a release/debug build installs (pugixml, zlib, openssl).
VCPKG_PREFIX ?= $(firstword $(wildcard build/release/vcpkg_installed/x64-linux) $(wildcard build/debug/vcpkg_installed/x64-linux) $(wildcard $(EDI_MAIN)/build/release/vcpkg_installed/x64-linux))
CATCH_DIR ?= $(firstword $(wildcard duckdb/third_party/catch) $(EDI_MAIN)/duckdb/third_party/catch)
CORE_CXX ?= g++
CORE_FLAGS ?= -std=c++17 -O1 -g -Wall -Wextra -Wno-unused-parameter

# DuckDB-free core unit tests (Catch2). Seconds; needs one prior `make release`
# for the vcpkg libraries. Every src/edi/*.cpp and test/cpp/*.cpp is compiled.
CORE_SRCS := $(wildcard src/edi/*.cpp)
CORE_TESTS := $(wildcard test/cpp/*.cpp)
.PHONY: core_tests
core_tests:
	@mkdir -p build/core
	$(CORE_CXX) $(CORE_FLAGS) $(CORE_EXTRA) -Isrc/edi -I$(VCPKG_PREFIX)/include -I$(CATCH_DIR) \
	    $(CORE_TESTS) $(CORE_SRCS) -L$(VCPKG_PREFIX)/lib -lpugixml -lcrypto -lz -lpthread -ldl -o build/core/core_tests
	cd $(PROJ_DIR) && build/core/core_tests $(CORE_TEST_ARGS)

# Same with ASan/UBSan (local only, never in CI).
.PHONY: sanitize
sanitize:
	$(MAKE) core_tests CORE_EXTRA="-fsanitize=address,undefined -fno-omit-frame-pointer" CORE_FLAGS="-std=c++17 -O1 -g"

UNITTEST=build/release/test/unittest
# With fetched fixtures present, the fixture-backed tests (require-env ERPL_EDI_REQUIRE_FIXTURES)
# run locally too; CI and `make gate` set the variable explicitly.
ifneq ($(wildcard test/data/external/*),)
export ERPL_EDI_REQUIRE_FIXTURES ?= 1
endif
# erpl_idoc for DuckDB v2.0.1, for the INVOIC02 tests (test/sql/invoic02_records.test). `make idoc_extension`
# installs the community build (signed; LOAD needs its .info file, so it is INSTALLed, not downloaded) into
# its own extension directory. Without it that test is skipped, or fails with ERPL_EDI_REQUIRE_IDOC=1 (CI, make gate).
IDOC_EXT_DIR ?= $(abspath build/erpl_idoc_ext)
.PHONY: idoc_extension
idoc_extension:
	@mkdir -p $(IDOC_EXT_DIR)
	build/release/duckdb -unsigned -no-agent :memory: -c "INSTALL httpfs; LOAD httpfs; SET extension_directory = '$(IDOC_EXT_DIR)'; FORCE INSTALL erpl_idoc FROM 'https://get.erpl.io'; LOAD erpl_idoc; SELECT extension_name, extension_version FROM duckdb_extensions() WHERE extension_name = 'erpl_idoc';"
ifneq ($(wildcard $(IDOC_EXT_DIR)/*/*/erpl_idoc.duckdb_extension),)
export ERPL_EDI_IDOC_EXT_DIR ?= $(IDOC_EXT_DIR)
endif

# ADR 0011 (invoic02_to_invoice): the reverse needs erpl_idoc with R1/R2 (erpl-idoc #103), which no community release
# has yet. Its tests (invoic02_read*, invoic02_to_invoice_fields: require-env ERPL_EDI_IDOC_R1_EXT_DIR) run against a
# local release build of erpl_idoc copied to build/erpl_idoc_local/v2.0.1/linux_amd64/, and are skipped without one.
# Once the release is out, point ERPL_EDI_IDOC_R1_EXT_DIR at $(IDOC_EXT_DIR). invoic02_version_guard.test needs an
# older community build by file (ERPL_EDI_IDOC_OLD_EXT=<path>/erpl_idoc.duckdb_extension).
# A local build wins; otherwise the installed release (v2026.12.18 has R1/R2).
IDOC_R1_EXT_DIR ?= $(if $(wildcard build/erpl_idoc_local/*/*/erpl_idoc.duckdb_extension),$(abspath build/erpl_idoc_local),$(IDOC_EXT_DIR))
ifneq ($(wildcard $(IDOC_R1_EXT_DIR)/*/*/erpl_idoc.duckdb_extension),)
export ERPL_EDI_IDOC_R1_EXT_DIR ?= $(IDOC_R1_EXT_DIR)
endif

# ADR 0011 decision 11: invoice_to_invoic02 still writes the frozen records (test/data/golden/invoic02_records) byte
# for byte. Needs erpl_idoc like invoic02_records.test (ERPL_EDI_IDOC_EXT_DIR, or ERPL_EDI_IDOC_EXT for a local build).
.PHONY: invoic02_golden_check
invoic02_golden_check:
	scripts/freeze_invoic02_golden.sh --check

# ADR 0012: the oracle of the `segments` column still writes the committed CSVs and hand-written messages.
.PHONY: golden_segments_check
golden_segments_check:
	python3 -I codegen/golden_segments.py --check

.PHONY: sql_tests process_tests
# The sqllogictests: offline, no ports.
sql_tests:
	@if [ -n "$(ERPL_EDI_REQUIRE_IDOC)" ] && [ -z "$(ERPL_EDI_IDOC_EXT_DIR)" ]; then \
	    echo "FAIL erpl_idoc is missing, so invoic02_records.test would be skipped: run make idoc_extension"; exit 1; fi
	@for t in test/sql/*.test; do $(UNITTEST) --test-dir . "$$t" || exit 1; done

# Story checks that need a process around DuckDB: the hostile battery under ulimit -v, the remote read
# over loopback http (INSTALL httpfs needs network once; SKIP offline unless ERPL_EDI_REQUIRE_REMOTE=1)
# the telemetry sentinel (loopback recorder, no network), Connection.interrupt() end to end, the IDoc
# oracle (codegen/golden_idoc.py) against the hand-read INVOIC02 samples and SAP's documented E1EDK01 offset, the
# self-test of the LLM replay server and the LLM stories against it (stdlib, loopback only; ADR 0010), the pilot
# split's manifest invariants, the pilot scorer's unit tests and the acceptance file list's guards (offline), and the LLM
# HTTPS path against a loopback TLS replay with a throw-away CA (Linux: an LD_PRELOAD resolver shim, see the script),
# also over connections that break (test_llm_broken_tls.py); and how often each file is sent (test_llm_requests.py).
process_tests:
	python3 -I scripts/test_llm_replay.py
	python3 -I scripts/test_llm_split.py
	uv run --script scripts/test_llm_score.py
	uv run --script scripts/test_llm_acceptance.py
	uv run --script scripts/test_llm.py
	uv run --script scripts/test_llm_requests.py
	uv run --script scripts/test_llm_tls.py
	uv run --script scripts/test_llm_broken_tls.py
	uv run --script scripts/test_datazoo_ai_secret.py
	scripts/test_hostile_ulimit.sh
	scripts/test_remote.sh
	scripts/test_telemetry_optout.sh
	scripts/test_copy_permissions.sh
	uv run --script scripts/test_interrupt.py
	python3 scripts/test_golden_idoc.py
	python3 scripts/gen_hostile_idoc.py --check

.PHONY: fixtures fixtures_verify
fixtures:
	uv run --no-project scripts/fixtures.py fetch
fixtures_verify:
	ERPL_EDI_REQUIRE_FIXTURES=1 uv run --no-project scripts/fixtures.py verify

# Regenerate the XSD rule tables (src/edi/edi_xsd_gen_*.cpp, committed) from the fetched Mustang schemas.
.PHONY: xsd_tables
xsd_tables:
	@test -d test/data/external/mustang-xsd || { echo "missing fixtures: run make fixtures"; exit 1; }
	python3 codegen/xsd_codegen.py test/data/external/mustang-xsd src/edi

.PHONY: xsd_diff
# Structural validation vs libxml2 over every corpus file and schema (local only: needs xmllint),
# plus the codegen unit tests and a check that the committed tables are current.
xsd_diff:
	python3 -m unittest codegen/test_xsd_codegen.py
	$(MAKE) xsd_tables && git diff --exit-code -- 'src/edi/edi_xsd_gen_*.cpp'
	python3 scripts/gen_xsd_mutants.py && git diff --exit-code -- test/data/xsd_mutants
	python3 scripts/xsd_oracle.py
	uv run --script scripts/xsd_diff.py

.PHONY: check_docs examples validate_plugin gate
# the doc snippets, ADR 0011's INVOIC02 mapping tables against invoic02_field_contract() (decision 4), and every CTE of
# a registered macro named __erpl_edi_* (a user table of the same name would be read instead: scripts/check_macro_ctes.py,
# which also keeps test/sql/macro_name_capture.test current); all run
check_docs:
	@rc=0; python3 scripts/check_doc_snippets.py || rc=1; python3 scripts/check_invoic02_contract.py || rc=1; \
	    python3 scripts/check_macro_ctes.py || rc=1; exit $$rc

examples:
	scripts/run_examples.sh

validate_plugin:
	claude plugin validate plugins/erpl-edi

# Time-boxed mutation fuzzing of the PDF reader under ASan/UBSan (local only, never in CI).
# A crash leaves its input in build/core/fuzz_current.bin; add it to test/fuzz/crashes/pdf.
EDI_FUZZ_ITERS ?= 20000
.PHONY: fuzz size
fuzz: sanitize
	EDI_FUZZ_ITERS=$(EDI_FUZZ_ITERS) build/core/core_tests "[.fuzz]"

# Binary size, gated (ADR 0007): the PDF writer was measured at ~146 MiB on linux_amd64 (user decision 2026-12-16 to
# ship it with CJK fonts and the template helper). Above SIZE_LIMIT_MIB the gate fails: look before raising it.
SIZE_LIMIT_MIB ?= 165
size:
	@ls -l build/release/extension/erpl_edi/erpl_edi.duckdb_extension | awk -v lim=$(SIZE_LIMIT_MIB) '{m=$$5/1048576; printf "erpl_edi.duckdb_extension: %.1f MiB (limit %d)\n", m, lim; if (m > lim) exit 1}'

# The Rust renderer (rust/): unit and integration tests with veraPDF and Mustang (make oracle_tools fetches them).
.PHONY: rust_tests
rust_tests: oracle_tools
	ERPL_EDI_VERAPDF=$(CURDIR)/build/oracle/verapdf/verapdf rust/check.sh

# Dev-only LLM test-set tools (ADR 0010): `erpl-edi-llmtools strip` removes the embedded e-invoice from a PDF. Not
# shipped, not linked into the extension, not part of release or gate. llmtools_check needs a built extension.
.PHONY: llmtools llmtools_check
llmtools:
	cd rust && cargo build -p erpl-edi-llmtools --release --locked
llmtools_check:
	scripts/llmtools_check.sh

# Real provider responses for CI replay (ADR 0010): the provider's key from the environment (GEMINI_API_KEY or
# OPENAI_API_KEY), never in CI. PROVIDER=gemini|openai (default gemini), LLM_INPUT=pdf|images (default pdf): one request
# per file, with the release's default model. Sends only files under test/data/committed or test/data/external
# (scripts/llm_record.py refuses the rest) and keeps only HTTP 200. Check the new recording for credentials before
# committing it.
PROVIDER ?= gemini
LLM_INPUT ?= pdf
LLM_RECORD_INPUTS ?= test/data/committed/llm/invoice_EN16931-stripped.pdf
.PHONY: llm-record
llm-record:
	uv run --script scripts/llm_record.py build/release/extension/erpl_edi/erpl_edi.duckdb_extension \
	    --provider $(PROVIDER) --input $(LLM_INPUT) $(LLM_RECORD_INPUTS)

# The local phase gate (see CLAUDE.md). Oracles join at P1b/P2.
gate:
	ERPL_EDI_REQUIRE_FIXTURES=1 $(MAKE) fixtures_verify
	GEN=ninja $(MAKE) release
	$(MAKE) core_tests
	$(MAKE) rust_tests
	$(MAKE) idoc_extension
	ERPL_EDI_REQUIRE_FIXTURES=1 ERPL_EDI_REQUIRE_IDOC=1 $(MAKE) sql_tests
	$(MAKE) invoic02_golden_check
	$(MAKE) golden_segments_check
	ERPL_EDI_REQUIRE_REMOTE=1 $(MAKE) process_tests
	$(MAKE) fuzz
	$(MAKE) xsd_diff
	$(MAKE) check_docs
	$(MAKE) examples
	$(MAKE) validate_plugin
	$(MAKE) size

.PHONY: goldens
# Regenerate the oracle CSVs (deliberately; review the diff, explain changes in the commit).
# invoices with content INVOIC02 inbound does not take over (charges, payee, prepaid, rounding, negative amounts),
# a price per several units and a credit note
INVOIC02_WIDE = test/data/committed/kosit/standard/01.17a-INVOICE_ubl.xml \
    test/data/committed/kosit/standard/01.21a-INVOICE_ubl.xml \
    test/data/committed/kosit/standard/02.05a-INVOICE_uncefact.xml \
    test/data/committed/kosit/standard/03.01a-INVOICE_ubl.xml \
    test/data/committed/kosit/standard/03.05a-INVOICE_uncefact.xml \
    test/data/committed/corpus/CII/EN16931_AbweichenderZahlungsempf.cii.xml \
    test/data/committed/corpus/CII/EN16931_Rechnungskorrektur.cii.xml \
    test/data/committed/corpus/UBL/ubl-tc434-creditnote1.xml
goldens:
	uv run --script codegen/golden_xpath.py --out test/data/golden/core_fields.csv --list test/data/golden/named_set.txt
	uv run --script codegen/golden_xpath.py --out test/data/golden/corpus_fields.csv \
	    test/data/committed/kosit/standard/*.xml test/data/committed/corpus/CII/*.xml \
	    test/data/committed/corpus/UBL/*.xml test/data/committed/corpus/FX/*.pdf
	uv run --script codegen/golden_xpath.py --detail --out test/data/golden/invoic02_detail.csv \
	    test/data/committed/kosit/standard/01.01a-INVOICE_uncefact.xml \
	    test/data/committed/kosit/standard/01.02a-INVOICE_ubl.xml test/data/committed/akretion/pdf/invoice_EN16931.pdf
	uv run --script codegen/golden_xpath.py --detail --out test/data/golden/invoic02_detail_po.csv \
	    test/data/committed/kosit/standard/01.10a-INVOICE_ubl.xml
	uv run --script codegen/golden_xpath.py --detail --out test/data/golden/invoic02_detail_wide.csv $(INVOIC02_WIDE)
	# ADR 0011: the e-invoices whose INVOIC02 records are frozen (invoic02_records/INDEX.csv), for invoic02_read.test;
	# golden_xpath.py has no KSeF reader, so the two frozen KSeF files are left out
	awk -F, 'NR > 1 && $$3 == "frozen" {print $$1}' test/data/golden/invoic02_records/INDEX.csv | grep -v '/ksef/' \
	    > build/invoic02_derived.lst
	uv run --script codegen/golden_xpath.py --detail --out test/data/golden/invoic02_derived_detail.csv \
	    --list build/invoic02_derived.lst
	uv run --script codegen/golden_payment.py > test/data/golden/invoic02_payment.csv
	uv run --script codegen/golden_terms.py --model --out test/data/golden/en16931_model.csv
	uv run --script codegen/golden_terms.py --out test/data/golden/en16931_terms.csv \
	    test/data/committed/kosit/standard/*.xml test/data/committed/kosit/extension/*.xml \
	    test/data/committed/corpus/CII/*.xml test/data/committed/corpus/UBL/*.xml test/data/committed/corpus/FX/*.pdf \
	    test/data/committed/akretion/xml/factur-x-*.xml test/data/committed/akretion/xml/ubl-*.xml

# Code lists for the writer checks from the pinned EN 16931 Schematron (needs `make oracle_tools`).
.PHONY: codelists
codelists:
	python3 codegen/codelists.py

# The official validators, pinned by SHA-256 (KoSIT 1.6.3 with XRechnung 2026-08-31 and Peppol 3.0.21, Mustang 2.27.0).
.PHONY: oracle_tools
oracle_tools:
	scripts/oracle_tools.sh

# Every invoice erpl_edi writes from the committed samples and the examples must pass them (ADR 0005). Needs Java 17+.
.PHONY: oracle
oracle: oracle_tools
	scripts/oracle.sh
