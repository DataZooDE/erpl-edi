//! Rust side of erpl_edi. Spike S-1b: ABI probe only.

/// Version of the C ABI between the C++ shell and this crate.
#[no_mangle]
pub extern "C" fn erpl_edi_rs_abi_version() -> u32 {
    1
}
