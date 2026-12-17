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

//! Version of this ABI. 2: erpl_edi_render_pdf. 3: erpl_edi_pdf_text, erpl_edi_pdf_pages. The C++ side checks it
//! before the first call.
#define ERPL_EDI_RS_ABI 3u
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

//! ---- A PDF's text layer and page images (ADR 0010 decision 7), read with hayro in the guarded helper process ----

//! Status codes of erpl_edi_pdf_text and erpl_edi_pdf_pages.
enum {
	ERPL_PDF_OK = 0,
	ERPL_PDF_LIMIT = 1,     //!< a limit of the request: rule llm.limit; cause pages (more than max_pages, or none),
	                        //!< pixels, output, text, image, operations, page_size or pdf_size
	ERPL_PDF_FAILED = 2,    //!< the helper could not read the PDF: rule llm.render; cause pdf (damaged, encrypted),
	                        //!< time, memory, stack, crash, noexec or helper (no helper, bad helper_dir)
	ERPL_PDF_INTERNAL = 3,  //!< a bug (bad options, malformed helper answer, a caught panic): rule llm.internal
	ERPL_PDF_CANCELLED = 4, //!< the cancel callback returned non-zero; the helper was killed: rule llm.cancelled
};

//! Polled by the PDF calls every 100 ms on the calling thread (also while waiting for a free helper slot); non-zero
//! stops the call: the helper is killed and the call returns ERPL_PDF_CANCELLED within about 100 ms. Must not throw.
//! The C++ side passes a function that checks ClientContext::IsInterrupted().
typedef int32_t (*erpl_cancel_fn)(void *ctx);

//! The text layer of every page of `pdf`, in reading order as far as the glyph positions give it (lines top to
//! bottom, words left to right; lines separated by '\n').
//!
//! - pdf: the PDF bytes (at most 64 MiB).
//! - options_json: {"helper_dir": absolute directory for the guarded helper (required; erpl_edi_helper_dir or the
//!                                per-user cache directory, as for erpl_edi_render_pdf),
//!                  "max_pages": more pages are ERPL_PDF_LIMIT cause pages (default 20, llm_max_pages),
//!                  "max_output_bytes": all page texts together (default 64 MiB),
//!                  "max_operations": drawing operations in the whole PDF, each counted 1 + its form/clip nesting
//!                                    depth (default 1 000 000; the largest corpus invoice needs 10 472),
//!                  "max_image_pixels", "max_drawn_image_pixels": see erpl_edi_pdf_pages,
//!                  "test_panic": true (tests only)}
//!   Unknown keys are ERPL_PDF_INTERNAL. Limits run under the helper's OS limits for this kind: 1 GiB address
//!   space (not on macOS), 10 s CPU, 15 s wall clock.
//! - cancel, cancel_ctx: the cancel callback (may be NULL: never cancelled).
//!
//! On ERPL_PDF_OK, *result holds the page list and *error_json is empty:
//!   "ERPLP1\n", count u32 little-endian, then per page: length u64 little-endian, the page's UTF-8 text.
//! Otherwise *result is empty and *error_json holds {"rule": ..., "cause": ..., "message": ...} (see the statuses).
//! Both outputs are zeroed on entry. Reentrant; at most 4 helpers run at once per process (others wait).
int32_t erpl_edi_pdf_text(erpl_buf_in pdf, erpl_buf_in options_json, erpl_cancel_fn cancel, void *cancel_ctx,
                          erpl_buf_out *result, erpl_buf_out *error_json);

//! Every page of `pdf` as a PNG (8-bit grey or RGB, white background). Same arguments and page list as
//! erpl_edi_pdf_text (each item a PNG), plus these options:
//!   "dpi": resolution before the caps (default 150),
//!   "max_edge_px": longest edge of a page image; larger pages are scaled down (default 2000),
//!   "max_page_pixels": pixels of one page image; scaled down to fit (default 4 194 304),
//!   "max_total_pixels": all page images together: ERPL_PDF_LIMIT cause pixels (default 67 108 864),
//!   "max_output_bytes": all PNGs together: cause output (default 64 MiB),
//!   "max_image_pixels": one image in the PDF (or its mask): cause image, never decoded (default 40 000 000),
//!   "max_drawn_image_pixels": all images drawn, every draw counted: cause image (default 400 000 000),
//!   "max_page_pt": a page larger than this on either side: cause page_size (default 14 400, PDF 2.0 Annex C).
//! Helper OS limits for this kind: 1 GiB address space (not on macOS), 30 s CPU, 40 s wall clock.
int32_t erpl_edi_pdf_pages(erpl_buf_in pdf, erpl_buf_in options_json, erpl_cancel_fn cancel, void *cancel_ctx,
                           erpl_buf_out *result, erpl_buf_out *error_json);

//! Releases a buffer returned by this crate. A zeroed buffer is fine.
void erpl_edi_free_buf(erpl_buf_out buf);

#ifdef __cplusplus
}
#endif
