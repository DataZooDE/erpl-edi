#pragma once
// The C ABI between the C++ shell and the Rust crate rust/erpl-edi-rs (ADR 0001, ADR 0007 decision 3).
// Rust never sees DuckDB. Every export runs inside catch_unwind: a panic is a status, never an unwind into C++.

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

//! Borrowed by the callee for the duration of the call, never retained. ptr may be NULL when len is 0.
typedef struct {
	const uint8_t *ptr;
	size_t len;
} erpl_buf_in;

//! Owned by Rust. Released only through erpl_edi_free_buf (no allocator crosses the boundary).
typedef struct {
	uint8_t *ptr;
	size_t len;
} erpl_buf_out;

//! Version of this ABI. 2: erpl_edi_render_pdf. The C++ side checks it before the first render.
#define ERPL_EDI_RS_ABI 2u
uint32_t erpl_edi_rs_abi_version(void);

//! Status codes of erpl_edi_render_pdf.
enum {
	ERPL_RENDER_OK = 0,
	ERPL_RENDER_INVOICE = 1,  //!< a problem of this invoice or its assets: error_json names rule and location
	ERPL_RENDER_USAGE = 2,    //!< invalid options (unknown profile, language, colour ...): error_json says which
	ERPL_RENDER_INTERNAL = 3, //!< a bug: a panic or an impossible state, caught; error_json holds the message
};

//! Renders one ZUGFeRD / Factur-X PDF/A-3b around `xml` (the CII the W1 writer produced for the profile).
//!
//! - xml: UTF-8 CII bytes, embedded unchanged as the profile's attachment (factur-x.xml / xrechnung.xml).
//! - invoice_json: the completed invoice as edi::InvoiceToJson writes it. The page shows this, less the paths in
//!   options "dropped", and nothing else.
//! - options_json: {"profile": "en16931" | "xrechnung" | "extended",
//!                  "language": "de" | "en" | "fr",
//!                  "accent": "#RRGGBB" or null, "footer": text or null,
//!                  "logo_type": "png" | "jpeg" | "svg" or null (required when logo is not empty),
//!                  "dropped": ["lines[3].despatch_advice_reference", "buyer.address.lines[4]", ...]: model paths
//!                             the XML could not hold (allow_lossy), 1-based list positions; removed from the page,
//!                             list entries removed from the highest position down,
//!                  "helper_dir": directory for the guarded helper (only used with a template),
//!                  "test_panic": true (tests only: panics inside the call)}
//!   Unknown keys are a usage error.
//! - template_src: empty = the bundled template, in-process. Otherwise a Typst template rendered by the guarded helper
//!   process (ADR 0007 decision 5).
//! - logo: image bytes or empty.
//!
//! On ERPL_RENDER_OK, *pdf holds the PDF and *error_json is empty. Otherwise *pdf is empty and *error_json holds
//! {"rule": "write.value" | "write.limit" | "write.template" | "write.usage" | "write.internal",
//!  "location": model path or "" (e.g. "buyer.name", "lines[2].name", "logo", "template"),
//!  "message": what is wrong and what to do}.
//! Both outputs are zeroed on entry. Reentrant; safe to call from several threads at once.
int32_t erpl_edi_render_pdf(erpl_buf_in xml, erpl_buf_in invoice_json, erpl_buf_in options_json,
                            erpl_buf_in template_src, erpl_buf_in logo, erpl_buf_out *pdf, erpl_buf_out *error_json);

//! Releases a buffer returned by this crate. A zeroed buffer is fine.
void erpl_edi_free_buf(erpl_buf_out buf);

#ifdef __cplusplus
}
#endif
