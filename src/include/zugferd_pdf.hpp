#pragma once
// The ZUGFeRD / Factur-X PDF around a written CII (ADR 0007): the C++ side of rust/erpl-edi-rs's erpl_edi_render_pdf.
// Options are checked at bind (CheckPdfOptions), so a render failure is always about one invoice or its assets.

#include "edi_complete.hpp"
#include "edi_core.hpp"

#include <string>
#include <vector>

namespace duckdb {

//! The longest footer line the renderer accepts (rust/erpl-edi-rs/src/options.rs).
constexpr size_t MAX_FOOTER_BYTES = 2000;
//! Where the guarded template helper is written once (empty: the platform's per-user cache directory).
constexpr const char *HELPER_DIR_SETTING = "erpl_edi_helper_dir";

struct PdfOptions {
	std::string language = "de"; // de, en, fr
	std::string accent;          // "#RRGGBB" or empty
	std::string footer;          // or empty
	std::string logo;            // image bytes for every invoice (COPY logo '<path>', read once at bind) or empty
	std::string template_src;    // empty: the bundled template, in-process; else rendered by the guarded helper
	std::string helper_dir;      // where the guarded helper is written once (only with a template)
	bool test_panic = false;     // tests only

	//! What the bind data compares (helper_dir follows from the template).
	bool operator==(const PdfOptions &o) const {
		return language == o.language && accent == o.accent && footer == o.footer && logo == o.logo &&
		       template_src == o.template_src && test_panic == o.test_panic;
	}
};

//! Throws a usage message (without the caller) for an option that cannot work: an unknown language, an accent that is
//! not #RRGGBB, a template over 256 KB. Returns normally otherwise.
void CheckPdfOptions(const PdfOptions &options);

//! "png", "jpeg" or "svg" by the bytes' signature; "" for anything else.
std::string LogoType(const std::string &bytes);

//! Renders the PDF of a written zugferd invoice (`written.ok()`). `logo` overrides options.logo when not empty (a
//! logo_column). On failure returns false and appends one Write diagnostic (rule write.value, write.limit,
//! write.template or write.internal) to `problems`.
bool RenderZugferdPdf(const edi::WriteOutcome &written, const edi::WriteRequest &request, const PdfOptions &options,
                      const std::string &logo, std::string &pdf, std::vector<edi::Diagnostic> &problems);

} // namespace duckdb
