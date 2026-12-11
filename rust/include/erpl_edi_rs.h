#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

//! Version of the C ABI between the C++ shell and the Rust crate.
uint32_t erpl_edi_rs_abi_version(void);

#ifdef __cplusplus
}
#endif
