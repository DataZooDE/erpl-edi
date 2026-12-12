#include "edi_core.hpp"

#include <cstring>

namespace edi {

bool ByteView::starts_with(const char *prefix) const {
	size_t n = std::strlen(prefix);
	return size >= n && std::memcmp(data, prefix, n) == 0;
}

const char *ToString(DiagKind kind) {
	switch (kind) {
	case DiagKind::Parse:
		return "parse";
	case DiagKind::Limit:
		return "limit";
	case DiagKind::Pdf:
		return "pdf";
	case DiagKind::Xsd:
		return "xsd";
	case DiagKind::Codelist:
		return "codelist";
	case DiagKind::EdiSyntax:
		return "edi-syntax";
	case DiagKind::EdiStructure:
		return "edi-structure";
	case DiagKind::Mapping:
		return "mapping";
	case DiagKind::Io:
		return "io";
	}
	return "unknown";
}

const char *ToString(Severity severity) {
	switch (severity) {
	case Severity::Error:
		return "error";
	case Severity::Warning:
		return "warning";
	case Severity::Info:
		return "info";
	}
	return "unknown";
}

void ThrowLimit(const char *rule, const std::string &message) {
	Diagnostic d;
	d.kind = DiagKind::Limit;
	d.rule = rule;
	d.message = message;
	throw EdiError(std::move(d));
}

void ParseContext::CheckInput(uint64_t bytes) const {
	if (bytes > limits_.max_input_bytes) {
		ThrowLimit("limit.input_bytes", "document is " + std::to_string(bytes) + " bytes, more than the limit of " +
		                                    std::to_string(limits_.max_input_bytes) +
		                                    " (raise maximum_object_size to read it)");
	}
}

void ParseContext::ChargeDecoded(uint64_t bytes) {
	decoded_ += bytes;
	decoded_work_ += bytes;
	if (decoded_ > limits_.max_decoded_bytes) {
		ThrowLimit("limit.decoded_bytes", "decompressed content exceeds " + std::to_string(limits_.max_decoded_bytes) +
		                                      " bytes (possible decompression bomb)");
	}
}

void ParseContext::ChargeNodes(uint64_t n) {
	nodes_ += n;
	if (nodes_ > limits_.max_nodes) {
		ThrowLimit("limit.nodes", "document has more than " + std::to_string(limits_.max_nodes) +
		                              " nodes (possible entity or object explosion)");
	}
	if ((nodes_ & 0xFFF) == 0) {
		CheckCancel();
	}
}

void ParseContext::CheckDepth(uint32_t depth) const {
	if (depth > limits_.max_depth) {
		ThrowLimit("limit.depth", "nesting deeper than " + std::to_string(limits_.max_depth) + " levels");
	}
}

void ParseContext::CheckAttachments(uint32_t count) const {
	if (count > limits_.max_attachments) {
		ThrowLimit("limit.attachments", "more than " + std::to_string(limits_.max_attachments) + " embedded files");
	}
}

void ParseContext::CheckCancel() const {
	if ((cancel_ && cancel_->load(std::memory_order_relaxed)) || (cancel_check_ && cancel_check_())) {
		ThrowLimit("limit.cancelled", "cancelled");
	}
}

//! Valid UTF-8 out of arbitrary bytes: every maximal invalid subpart becomes one U+FFFD (same rule as
//! WHATWG/Unicode "best practice"); overlongs, surrogates and values above U+10FFFF are invalid.
std::string ToValidUtf8(const std::string &s) {
	auto cont = [&](size_t i) { return i < s.size() && (static_cast<uint8_t>(s[i]) & 0xC0) == 0x80; };
	const size_t kNone = static_cast<size_t>(-1);
	size_t i = 0, bad = kNone; // bad: first invalid position; until then nothing is copied
	std::string out;
	while (i < s.size()) {
		uint8_t c = static_cast<uint8_t>(s[i]);
		size_t len = 0; // length of the valid sequence at i, 0 if invalid
		size_t consumed = 1;
		if (c < 0x80) {
			len = 1;
		} else if (c >= 0xC2 && c <= 0xDF) {
			if (cont(i + 1)) {
				len = 2;
			} else {
				consumed = 1;
			}
		} else if (c >= 0xE0 && c <= 0xEF) {
			uint8_t lo = c == 0xE0 ? 0xA0 : 0x80, hi = c == 0xED ? 0x9F : 0xBF;
			if (i + 1 < s.size() && static_cast<uint8_t>(s[i + 1]) >= lo && static_cast<uint8_t>(s[i + 1]) <= hi) {
				if (cont(i + 2)) {
					len = 3;
				} else {
					consumed = 2;
				}
			}
		} else if (c >= 0xF0 && c <= 0xF4) {
			uint8_t lo = c == 0xF0 ? 0x90 : 0x80, hi = c == 0xF4 ? 0x8F : 0xBF;
			if (i + 1 < s.size() && static_cast<uint8_t>(s[i + 1]) >= lo && static_cast<uint8_t>(s[i + 1]) <= hi) {
				if (cont(i + 2)) {
					if (cont(i + 3)) {
						len = 4;
					} else {
						consumed = 3;
					}
				} else {
					consumed = 2;
				}
			}
		}
		if (len) {
			if (bad != kNone) {
				out.append(s, i, len);
			}
			i += len;
		} else {
			if (bad == kNone) {
				bad = i;
				out.assign(s, 0, i);
			}
			out += "\xEF\xBF\xBD";
			i += consumed;
		}
	}
	return bad == kNone ? s : out;
}

} // namespace edi
