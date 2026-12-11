# erpl_edi convenience targets (included by the Makefile).

# The vcpkg tree a release/debug build installs (pugixml, zlib, openssl).
VCPKG_PREFIX ?= $(firstword $(wildcard build/release/vcpkg_installed/x64-linux) $(wildcard build/debug/vcpkg_installed/x64-linux))
CORE_CXX ?= g++
CORE_FLAGS ?= -std=c++17 -O1 -g -Wall -Wextra -Wno-unused-parameter

# DuckDB-free core unit tests (Catch2). Seconds; needs one prior `make release`
# for the vcpkg libraries. Every src/edi/*.cpp and test/cpp/*.cpp is compiled.
CORE_SRCS := $(wildcard src/edi/*.cpp)
CORE_TESTS := $(wildcard test/cpp/*.cpp)
.PHONY: core_tests
core_tests:
	@mkdir -p build/core
	$(CORE_CXX) $(CORE_FLAGS) $(CORE_EXTRA) -Isrc/edi -I$(VCPKG_PREFIX)/include -Iduckdb/third_party/catch \
	    $(CORE_TESTS) $(CORE_SRCS) -L$(VCPKG_PREFIX)/lib -lpugixml -lz -o build/core/core_tests
	cd $(PROJ_DIR) && build/core/core_tests $(CORE_TEST_ARGS)

# Same with ASan/UBSan (local only, never in CI).
.PHONY: sanitize
sanitize:
	$(MAKE) core_tests CORE_EXTRA="-fsanitize=address,undefined -fno-omit-frame-pointer" CORE_FLAGS="-std=c++17 -O1 -g"

UNITTEST=build/release/test/unittest
.PHONY: sql_tests
sql_tests:
	@for t in test/sql/*.test; do $(UNITTEST) --test-dir . "$$t" || exit 1; done

.PHONY: fixtures fixtures_verify
fixtures:
	uv run --no-project scripts/fixtures.py fetch
fixtures_verify:
	ERPL_EDI_REQUIRE_FIXTURES=1 uv run --no-project scripts/fixtures.py verify
