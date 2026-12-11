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

} // namespace edi
