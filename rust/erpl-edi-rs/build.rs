//! Builds the guarded render helper (crate erpl-edi-render-helper) for the same target as this library and embeds
//! it, zstd-compressed, together with the SHA-256 of the uncompressed executable (ADR 0007 decision 5).
//!
//! Why a nested `cargo build` from here: corrosion only builds the staticlib, and cargo has no stable way to depend on
//! a binary artifact (`-Z bindeps` is unstable). A nested build with its own `--target-dir` (so it does not wait on
//! the outer build's lock) and `--target $TARGET` produces a helper for exactly the platform the staticlib is for,
//! with the same rustc, linker settings (inherited `CARGO_TARGET_<TRIPLE>_LINKER`, `RUSTFLAGS`,
//! `CARGO_ENCODED_RUSTFLAGS`) and the same Cargo.lock. The same pattern is used by e.g. substrate's wasm-builder.
//!
//! Escape hatches (environment):
//! - `ERPL_EDI_HELPER_BIN=/path/to/erpl-edi-render-helper[.exe]`: embed this prebuilt helper instead of building one
//!   (cross builds where the target cannot be linked from inside the build script).
//! - `ERPL_EDI_NO_HELPER=1`: embed no helper (e.g. `cargo check` for another target, DuckDB-Wasm). Own templates then
//!   fail with write.template "this build has no render helper"; the bundled template is unaffected.

use std::env;
use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::Command;

use sha2::{Digest, Sha256};

fn main() {
    let manifest = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    let ws = manifest.parent().unwrap().to_path_buf();
    for p in ["erpl-edi-render/src", "erpl-edi-render/Cargo.toml", "erpl-edi-render-helper/src",
        "erpl-edi-render-helper/Cargo.toml", "Cargo.lock", "Cargo.toml"]
    {
        println!("cargo:rerun-if-changed={}", ws.join(p).display());
    }
    println!("cargo:rerun-if-env-changed=ERPL_EDI_HELPER_BIN");
    println!("cargo:rerun-if-env-changed=ERPL_EDI_NO_HELPER");

    let out = PathBuf::from(env::var("OUT_DIR").unwrap());
    let helper: Vec<u8> = if env::var_os("ERPL_EDI_NO_HELPER").is_some_and(|v| !v.is_empty() && v != "0") {
        Vec::new()
    } else if let Some(bin) = env::var_os("ERPL_EDI_HELPER_BIN") {
        fs::read(&bin).unwrap_or_else(|e| panic!("ERPL_EDI_HELPER_BIN {}: {e}", PathBuf::from(&bin).display()))
    } else {
        build_helper(&ws, &out)
    };

    let sha = if helper.is_empty() { String::new() } else { hex(&Sha256::digest(&helper)) };
    let compressed = if helper.is_empty() {
        Vec::new()
    } else {
        // Level 19 (the C zstd, a build dependency only; ruzstd decodes it at run time): 27 MB → ~9 MB, where ruzstd's
        // own encoder (fastest level only) gave 14.7 MB.
        zstd::bulk::compress(&helper[..], 19).expect("zstd compression of the render helper")
    };
    fs::write(out.join("helper.zst"), &compressed).unwrap();
    fs::write(out.join("helper.sha256"), sha.as_bytes()).unwrap();
    fs::write(out.join("helper.len"), helper.len().to_string()).unwrap();
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

fn build_helper(ws: &Path, out: &Path) -> Vec<u8> {
    let cargo = env::var("CARGO").unwrap_or_else(|_| "cargo".into());
    let target = env::var("TARGET").unwrap();
    // OUT_DIR = <target-dir>[/<triple>]/<profile>/build/erpl-edi-rs-<hash>/out: share one helper build between
    // the debug and release builds of this crate.
    let tdir = out.ancestors().nth(4).unwrap_or(out).join("helper");
    let mut cmd = Command::new(cargo);
    cmd.current_dir(ws)
        .args(["build", "--quiet", "-p", "erpl-edi-render-helper", "--profile", "helper", "--target"])
        .arg(&target)
        .arg("--target-dir")
        .arg(&tdir)
        .arg("--manifest-path")
        .arg(ws.join("Cargo.toml"));
    // Variables cargo sets for this build script describe *this* crate; they must not leak into the nested build.
    for (k, _) in env::vars_os() {
        let k = k.to_string_lossy().to_string();
        if k.starts_with("CARGO_FEATURE_")
            || k.starts_with("CARGO_CFG_")
            || k.starts_with("CARGO_PKG_")
            || k.starts_with("CARGO_MANIFEST_")
            || k.starts_with("DEP_")
            || matches!(
                k.as_str(),
                "OUT_DIR" | "TARGET" | "HOST" | "NUM_JOBS" | "OPT_LEVEL" | "DEBUG" | "PROFILE" | "RUSTC_LINKER"
                    | "CARGO_PRIMARY_PACKAGE" | "CARGO_CRATE_NAME" | "__CARGO_DEFAULT_LIB_METADATA" | "CARGO_TARGET_DIR"
            )
        {
            cmd.env_remove(&k);
        }
    }
    let status = cmd.status().unwrap_or_else(|e| panic!("cannot run cargo for the render helper: {e}"));
    if !status.success() {
        panic!(
            "building erpl-edi-render-helper for {target} failed ({status}); set ERPL_EDI_HELPER_BIN to a prebuilt \
             helper or ERPL_EDI_NO_HELPER=1 to build without own-template support"
        );
    }
    let exe = if target.contains("windows") { "erpl-edi-render-helper.exe" } else { "erpl-edi-render-helper" };
    let path = tdir.join(&target).join("helper").join(exe);
    let bytes = fs::read(&path).unwrap_or_else(|e| panic!("{}: {e}", path.display()));
    let _ = writeln!(std::io::stderr(), "embedded render helper {} ({} bytes)", path.display(), bytes.len());
    bytes
}
