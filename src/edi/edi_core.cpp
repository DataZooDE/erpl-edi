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
	case DiagKind::Write:
		return "write";
	case DiagKind::Llm: // ADR 0010 decision 12: the kind of every llm.* rule
		return "llm";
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
		                                    " (" + limits_.input_hint + ")");
	}
}

void ParseContext::ChargeDecoded(uint64_t bytes) {
	decoded_ += bytes;
	decoded_work_ += bytes;
	if (decoded_ > limits_.max_decoded_bytes) {
		ThrowLimit("limit.decoded_bytes", "decompressed content exceeds " + std::to_string(limits_.max_decoded_bytes) +
		                                      " bytes (possible decompression bomb" +
		                                      (limits_.decoded_hint.empty() ? "" : "; " + limits_.decoded_hint) + ")");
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
namespace {
//! One step of the UTF-8 decoder at s[i]: `len` is the length of the valid sequence there (0 if invalid);
//! for an invalid position `consumed` is the length of the maximal invalid subpart (replaced by one U+FFFD).
void Utf8Step(const uint8_t *s, size_t n, size_t i, size_t &len, size_t &consumed) {
	auto cont = [&](size_t k) { return k < n && (s[k] & 0xC0) == 0x80; };
	uint8_t c = s[i];
	len = 0;
	consumed = 1;
	if (c < 0x80) {
		len = 1;
	} else if (c >= 0xC2 && c <= 0xDF) {
		if (cont(i + 1)) {
			len = 2;
		}
	} else if (c >= 0xE0 && c <= 0xEF) {
		uint8_t lo = c == 0xE0 ? 0xA0 : 0x80, hi = c == 0xED ? 0x9F : 0xBF;
		if (i + 1 < n && s[i + 1] >= lo && s[i + 1] <= hi) {
			if (cont(i + 2)) {
				len = 3;
			} else {
				consumed = 2;
			}
		}
	} else if (c >= 0xF0 && c <= 0xF4) {
		uint8_t lo = c == 0xF0 ? 0x90 : 0x80, hi = c == 0xF4 ? 0x8F : 0xBF;
		if (i + 1 < n && s[i + 1] >= lo && s[i + 1] <= hi) {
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
}
} // namespace

std::string ToValidUtf8(const std::string &s) {
	const uint8_t *p = reinterpret_cast<const uint8_t *>(s.data());
	const size_t kNone = static_cast<size_t>(-1);
	size_t i = 0, bad = kNone; // bad: first invalid position; until then nothing is copied
	std::string out;
	while (i < s.size()) {
		size_t len = 0, consumed = 1;
		Utf8Step(p, s.size(), i, len, consumed);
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

uint64_t CountInvalidUtf8(const uint8_t *s, size_t n, uint64_t &first_byte, const ParseContext *ctx) {
	uint64_t count = 0;
	size_t i = 0, next_poll = 1u << 20;
	while (i < n) {
		if (i >= next_poll) {
			next_poll = i + (1u << 20);
			if (ctx) {
				ctx->CheckCancel();
			}
		}
		if (s[i] < 0x80) { // fast path for ASCII runs
			i++;
			continue;
		}
		size_t len = 0, consumed = 1;
		Utf8Step(s, n, i, len, consumed);
		if (len) {
			i += len;
		} else {
			if (count == 0) {
				first_byte = i;
			}
			count++;
			i += consumed;
		}
	}
	return count;
}

} // namespace edi
