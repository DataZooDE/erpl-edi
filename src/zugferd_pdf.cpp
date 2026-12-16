#include "zugferd_pdf.hpp"

#include "edi_document.hpp"
#include "edi_raw.hpp"
#include "erpl_edi_rs.h"

#include <cctype>
#include <stdexcept>

namespace duckdb {

namespace {

//! The Rust crate's buffer, released whatever happens.
class RustBuf {
public:
	RustBuf() : buf_ {nullptr, 0} {
	}
	~RustBuf() {
		erpl_edi_free_buf(buf_);
	}
	RustBuf(const RustBuf &) = delete;
	RustBuf &operator=(const RustBuf &) = delete;
	erpl_buf_out *out() {
		return &buf_;
	}
	std::string str() const {
		return buf_.ptr == nullptr ? std::string() : std::string(reinterpret_cast<const char *>(buf_.ptr), buf_.len);
	}

private:
	erpl_buf_out buf_;
};

erpl_buf_in In(const std::string &s) {
	return erpl_buf_in {reinterpret_cast<const uint8_t *>(s.data()), s.size()};
}

//! A short printable text ending like an image file: a path given where the image's bytes belong.
bool LooksLikePath(const std::string &b) {
	if (b.empty() || b.size() > 1024) {
		return false;
	}
	for (unsigned char c : b) {
		if (c < 0x20) {
			return false;
		}
	}
	auto lower = b;
	for (auto &c : lower) {
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	}
	for (auto ext : {".png", ".jpg", ".jpeg", ".svg"}) {
		std::string e(ext);
		if (lower.size() > e.size() && lower.compare(lower.size() - e.size(), e.size(), e) == 0) {
			return true;
		}
	}
	return false;
}

void Key(std::string &out, const char *key) {
	if (out.size() > 1) {
		out += ',';
	}
	edi::AppendJsonString(out, key);
	out += ':';
}

void StringOrNull(std::string &out, const char *key, const std::string &value) {
	Key(out, key);
	if (value.empty()) {
		out += "null";
	} else {
		edi::AppendJsonString(out, value);
	}
}

//! The string value of a top-level key of the crate's flat error object; "" when absent.
std::string Field(const std::string &json, const std::string &key) {
	auto pos = json.find("\"" + key + "\"");
	if (pos == std::string::npos) {
		return std::string();
	}
	pos = json.find(':', pos + key.size() + 2);
	pos = pos == std::string::npos ? pos : json.find('"', pos);
	if (pos == std::string::npos) {
		return std::string();
	}
	std::string out;
	for (size_t i = pos + 1; i < json.size(); i++) {
		char c = json[i];
		if (c == '"') {
			return out;
		}
		if (c != '\\' || i + 1 >= json.size()) {
			out += c;
			continue;
		}
		char e = json[++i];
		switch (e) {
		case 'n':
			out += '\n';
			break;
		case 't':
			out += '\t';
			break;
		case 'r':
			out += '\r';
			break;
		case 'b':
		case 'f':
			break;
		case 'u': {
			if (i + 4 >= json.size()) {
				return out;
			}
			unsigned cp = std::stoul(json.substr(i + 1, 4), nullptr, 16);
			i += 4;
			if (cp >= 0xD800 && cp < 0xDC00 && i + 6 < json.size() && json[i + 1] == '\\' && json[i + 2] == 'u') {
				unsigned lo = std::stoul(json.substr(i + 3, 4), nullptr, 16);
				cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
				i += 6;
			}
			if (cp < 0x80) {
				out += static_cast<char>(cp);
			} else if (cp < 0x800) {
				out += static_cast<char>(0xC0 | (cp >> 6));
				out += static_cast<char>(0x80 | (cp & 0x3F));
			} else if (cp < 0x10000) {
				out += static_cast<char>(0xE0 | (cp >> 12));
				out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
				out += static_cast<char>(0x80 | (cp & 0x3F));
			} else {
				out += static_cast<char>(0xF0 | (cp >> 18));
				out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
				out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
				out += static_cast<char>(0x80 | (cp & 0x3F));
			}
			break;
		}
		default:
			out += e; // \" \\ \/
		}
	}
	return out;
}

} // namespace

void CheckPdfOptions(const PdfOptions &o) {
	if (o.language != "de" && o.language != "en" && o.language != "fr") {
		throw std::invalid_argument("language '" + o.language + "' has no labels; it is de, en or fr");
	}
	if (!o.accent.empty()) {
		bool hex = o.accent.size() == 7 && o.accent[0] == '#';
		for (size_t i = 1; hex && i < 7; i++) {
			hex = std::isxdigit(static_cast<unsigned char>(o.accent[i])) != 0;
		}
		if (!hex) {
			throw std::invalid_argument("accent '" + o.accent + "' is not a colour like '#1F4E79'");
		}
	}
	if (o.footer.size() > MAX_FOOTER_BYTES) { // the renderer's own check (options.rs), said once at bind
		throw std::invalid_argument("footer has " + std::to_string(o.footer.size()) + " bytes; at most " +
		                            std::to_string(MAX_FOOTER_BYTES));
	}
}

std::string LogoType(const std::string &b) {
	if (b.size() >= 8 && b.compare(0, 8, "\x89PNG\r\n\x1a\n") == 0) {
		return "png";
	}
	if (b.size() >= 3 && static_cast<unsigned char>(b[0]) == 0xFF && static_cast<unsigned char>(b[1]) == 0xD8 &&
	    static_cast<unsigned char>(b[2]) == 0xFF) {
		return "jpeg";
	}
	// markup is taken for SVG; the renderer's SVG parser decides whether it is one (write.value at logo if not)
	auto start = b.find_first_not_of(" \t\r\n\xEF\xBB\xBF");
	if (start != std::string::npos && b[start] == '<') {
		return "svg";
	}
	return std::string();
}

bool RenderZugferdPdf(const edi::WriteOutcome &w, const edi::WriteRequest &r, const PdfOptions &o,
                      const std::string &row_logo, std::string &pdf, std::vector<edi::Diagnostic> &problems) {
	auto fail = [&](const std::string &rule, const std::string &location, const std::string &message) {
		edi::Diagnostic d;
		d.kind = edi::DiagKind::Write;
		d.severity = edi::Severity::Error;
		d.rule = rule;
		d.location = location;
		d.message = message;
		problems.push_back(std::move(d));
		return false;
	};
	// a stale Rust library (a build mixing old and new objects) must not be called with a changed contract
	static const bool abi_ok = erpl_edi_rs_abi_version() == ERPL_EDI_RS_ABI;
	if (!abi_ok) {
		return fail("write.internal", "", "the PDF renderer linked into erpl_edi has another ABI version");
	}
	const std::string &logo = row_logo.empty() ? o.logo : row_logo;
	auto logo_type = LogoType(logo);
	if (!logo.empty() && logo_type.empty()) {
		if (LooksLikePath(logo)) {
			return fail("write.value", "logo",
			            "the logo '" + logo + "' looks like a file name; logo takes the image's bytes: logo := (SELECT "
			            "content FROM read_blob('" + logo + "'))");
		}
		return fail("write.value", "logo", "the logo is not a PNG, JPEG or SVG image");
	}
	std::string options = "{";
	Key(options, "profile");
	edi::AppendJsonString(options, edi::ProfileName(r.profile));
	Key(options, "language");
	edi::AppendJsonString(options, o.language);
	StringOrNull(options, "accent", o.accent);
	StringOrNull(options, "footer", o.footer);
	StringOrNull(options, "logo_type", logo_type);
	Key(options, "dropped");
	options += '[';
	for (size_t i = 0; i < w.dropped.size(); i++) {
		if (i > 0) {
			options += ',';
		}
		edi::AppendJsonString(options, w.dropped[i]);
	}
	options += ']';
	if (!o.template_src.empty()) {
		StringOrNull(options, "helper_dir", o.helper_dir);
	}
	if (o.test_panic) {
		Key(options, "test_panic");
		options += "true";
	}
	options += '}';
	auto invoice = edi::InvoiceToJson(w.invoice);
	RustBuf out, error;
	auto status = erpl_edi_render_pdf(In(w.payload), In(invoice), In(options), In(o.template_src), In(logo), out.out(),
	                                  error.out());
	if (status == ERPL_RENDER_OK) {
		pdf = out.str();
		return true;
	}
	auto json = error.str();
	auto rule = Field(json, "rule");
	auto message = Field(json, "message");
	if (status == ERPL_RENDER_INVOICE && !rule.empty()) {
		return fail(rule, Field(json, "location"), message);
	}
	if (status == ERPL_RENDER_USAGE) { // an option the bind checks did not catch: still the user's to fix
		return fail("write.usage", "", message);
	}
	return fail("write.internal", "",
	            "the PDF renderer failed (status " + std::to_string(status) + "): " + message +
	                "; this is a bug in erpl_edi, please report it");
}

} // namespace duckdb
