# ADR 0001: Rust modules link as one staticlib via corrosion (spike S-1b)

Status: accepted, 2026-12-11. Unblocks P2 (Typst rendering).

## Context
The plan keeps the shell and core in C++ and allows a module in Rust where Rust is smaller,
safer or faster (Typst for ZUGFeRD PDF/A-3b in P2 has no C++ alternative). Open question: does a
Rust staticlib build through `extension-ci-tools` `_extension_distribution.yml@v2.0-cyanoptera`
(`enable_rust: true`) on every platform we ship?

## Spike (branch `spike/s1b-rust`)
- `rust/` workspace, crate `erpl-edi-rs` (staticlib, `panic = "abort"`, LTO, `opt-level = "s"`),
  one C function `erpl_edi_rs_abi_version()`, exposed as SQL `erpl_edi_rust_abi()` during the spike (removed in W2:
  the PDF writer checks the version itself, ADR 0007).
- CMake: corrosion v0.6.1 via FetchContent, target triple from `OS_NAME`/`OS_ARCH` (pattern of
  anofox-forecast); `install(TARGETS erpl_edi_rs EXPORT DuckDBExports)` is required, otherwise
  configure fails ("requires target erpl_edi_rs that is not in any export set").
- Platform libs: `ws2_32 userenv bcrypt ntdll` on Windows, `dl pthread` on Unix.

## Result (run 48810102650)
| Platform | Rust target | Rust lib built and linked |
|---|---|---|
| linux_amd64 | x86_64-unknown-linux-gnu (glibc on CI; musl only if installed) | yes |
| linux_arm64 | aarch64-unknown-linux-gnu | yes |
| osx_arm64 | aarch64-apple-darwin | yes (`liberpl_edi_rs.a`) |
| windows_amd64 (MSVC) | x86_64-pc-windows-msvc | yes (`erpl_edi_rs.lib`) |

All four jobs then failed in `make test_release` on fixture-backed tests (the distribution
pipeline does not fetch `test/data/external`); fixed by `require-env ERPL_EDI_REQUIRE_FIXTURES`.
The rerun on top of the P1 branch (run 48821517447) is green on all four platforms, build, tests and
smoke test: `erpl_edi_rust_abi()` returns 1 at runtime everywhere, and the hostile battery (incl.
the PDF reference-chain files that need bounded recursion) passes on the smaller Windows and macOS
stacks.

Costs: +1.75 MiB extension size for the hello-world crate (Rust std; not yet trimmed with
`-Cstrip`/gc-sections), 2.5 s cargo compile, configure needs network (corrosion FetchContent).

## Decision
Rust modules are allowed, linked as one staticlib through corrosion as in the spike. P1 stays
Rust-free; the spike branch is merged at the P2 start together with the first real Rust module.
