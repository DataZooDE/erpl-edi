# CLAUDE.md

Guidance for Claude Code when working in this repository.

## Project

`erpl_edi` is a DuckDB extension. It reads, and later writes, business documents into one canonical
model of SQL classes:
- e-invoices: ZUGFeRD/Factur-X, XRechnung, Peppol BIS and KSeF;
- EDI: EDIFACT, X12, VDA.

It is built against **DuckDB v2.0.1 only**.

The design is in the HLD and BRD at
`~/Projects/tmp/research/2026-12-06-erpl-edi-extension/`. The phase plan is P0–P7.

## Layers (see docs/dev/CONTRACTS.md)

- `src/edi/`: the format core, in C++17, with **no DuckDB dependency**. It is tested with Catch2 in
  `test/cpp` via `make core_tests`, which takes seconds. Everything that parses hostile input lives here
  and obeys `ParseContext` limits.
- `src/`: the DuckDB layer: functions, macros, types, the VFS and the banner/telemetry wiring.
- `rust/`: only for modules where Rust wins (Typst rendering, from P2 on). It produces one static
  library behind a C ABI.

## Build and test

- `GEN=ninja make release`. Always use `GEN=ninja`. Never run two builds or two test runs at the same
  time.
- `make core_tests`: Catch2 over the core. `make sanitize` runs the same with ASan/UBSan, **locally only**.
- `make fixtures` / `make fixtures_verify`: fetch the files that are not committed, pinned and
  SHA-256 checked, into `test/data/external`. With `ERPL_EDI_REQUIRE_FIXTURES=1`, a missing fixture fails.
- `make sql_tests`: the sqllogictests in `test/sql` (offline). Fixture-backed files need
  `ERPL_EDI_REQUIRE_FIXTURES` (set automatically when `test/data/external` is fetched).
- `make idoc_extension`: INSTALLs the signed community erpl_idoc into `build/erpl_idoc_ext`. The
  INVOIC02 records test (`test/sql/invoic02_records.test`) runs only with it; otherwise it is skipped
  (docs/adr/0003).
- The INVOIC02 reading tests and doc blocks (`invoic02_read*`, `invoic02_f24`, `invoic02_to_invoice_fields`, …,
  `require-env ERPL_EDI_IDOC_R1_EXT_DIR`) need an erpl_idoc with R1/R2 and the `(query)` fix (v2026.12.18, until it is
  published a local build): `ERPL_EDI_IDOC_R1_EXT_DIR=<dir>` is its extension directory (make/edi.mk sets it to
  `build/erpl_idoc_local` when a build is there). Without one, those tests are skipped and `make check_docs` /
  `make examples` report the blocks as `SKIP-IDOC-R1`, which is not a pass. `invoic02_version_guard.test` also needs
  an older community build by file: `ERPL_EDI_IDOC_OLD_EXT=<path>/erpl_idoc.duckdb_extension`.
- `make invoic02_golden_check` (`scripts/freeze_invoic02_golden.sh --check`): `invoice_to_invoic02` still writes the
  frozen records of `test/data/golden/invoic02_records` byte for byte (ADR 0011). Never regenerate them.
- `make process_tests`: checks that need a process around DuckDB: the hostile battery under
  `ulimit -v`, the remote read over loopback http (needs network once for `INSTALL httpfs`; SKIP
  offline unless `ERPL_EDI_REQUIRE_REMOTE=1`), the telemetry sentinel and an interrupt test
  through the DuckDB 2.0.1 Python client.
- `make fuzz`: a time-boxed ASan/UBSan mutation run over the PDF reader (`EDI_FUZZ_ITERS`), local only.
- `make check_docs`: every ```sql block in README.md, docs/ and plugins/erpl-edi runs. Every function name
  mentioned must exist. Doc SQL reads only `test/data/committed/**`.
- `make examples`: every `examples/NN_*.sql` prints a `PASS` line for each of its checks.
- `make gate`: all of the above plus `validate_plugin` and a size report: the local phase gate.

## Rules

- **Red/green TDD.** Commit `test:` (red) first, then `feat:` (green). `scripts/prove_red.sh <test-commit>`
  shows that the test failed before the change.
- **Realistic tests.** A test asserts concrete values from real sample files, not just "rows exist".
  Expected values come from an independent source:
  - `codegen/golden_xpath.py` (lxml) or `codegen/expected_detect.py` (upstream labels);
  - never from erpl_edi's own output.
- **No mocks.** Something is done when it works end to end on real files.
- **A public SQL surface change updates the README, the guide, the example and the plugin skill** in the
  same commit. `make check_docs` fails on a name that no longer exists.
- **At release**, set `plugins/erpl-edi/.claude-plugin/plugin.json` `version` to the tag date and rename the
  `## Unreleased` section of `CHANGELOG.md` to `## vYYYY.MM.DD` (check_docs fails when the two differ).
- **Hostile input:** a new parser gets hostile fixtures under `test/data/hostile` and fuzz seeds under
  `test/fuzz`. A limit violation is an error row, never a crash and never unbounded memory.
- **Network:** only the VFS (user paths), telemetry (allowlisted fields) and, later, explicitly enabled LLM
  providers and model downloads may open connections.

## Workflow

- The P0 scaffold went straight to main. After that there is **one PR per phase**, on a branch
  `phase/pN-...`. Merge a PR when its CI is green (user decision
  2026-12-12). Ask the user before tagging or releasing.
- Conventional commits (`feat:`, `fix:`, `test:`, `docs:`, `build:`, `ci:`).
- CI: `ci.yml` is the fast lane (core + linux sqllogictest). The platform matrix
  (`MainDistributionPipeline.yml`) runs only on tags, on the `full-ci` label, or when started by hand.
- Releases are CalVer tags `vYYYY.MM.DD`. A tag deploys to get.erpl.io, then the community-extensions
  descriptor is bumped.
