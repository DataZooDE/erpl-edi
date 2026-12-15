// Accessors and number helpers shared by the EDIFACT and X12 tokenisers (ADR 0006).
#include "edi_segments.hpp"

#include "edi_decimal.hpp"
#include "edi_raw.hpp"

#include <algorithm>

namespace edi {

namespace {
const EdiMessage::Value *Find(const EdiMessage &m, size_t segment, size_t element, size_t component, size_t repetition) {
	const auto &s = m.segments[segment];
	// values of a segment are in (element, repetition, component) order: binary search on that key
	auto begin = m.values.begin() + s.first_value, end = begin + s.value_count;
	auto key = [](const EdiMessage::Value &v) {
		return (static_cast<uint64_t>(v.element) << 32) | (static_cast<uint64_t>(v.repetition) << 16) | v.component;
	};
	uint64_t want = (static_cast<uint64_t>(element) << 32) | (static_cast<uint64_t>(repetition) << 16) | component;
	auto it = std::lower_bound(begin, end, want, [&](const EdiMessage::Value &v, uint64_t k) { return key(v) < k; });
	if (it == end || key(*it) != want) {
		return nullptr;
	}
	return &*it;
}
} // namespace

std::string_view EdiSegmentRef::tag() const {
	const auto &s = message_->segments[index_];
	return std::string_view(message_->text).substr(s.tag_start, s.tag_length);
}

std::string_view EdiSegmentRef::Get(size_t element, size_t component, size_t repetition) const {
	if (element > 0xFFFF || component > 0xFFFF || repetition > 0xFFFF) {
		return {};
	}
	auto *v = Find(*message_, index_, element, component, repetition);
	return v ? std::string_view(message_->text).substr(v->start, v->length) : std::string_view();
}

size_t EdiSegmentRef::ElementCount() const {
	const auto &s = message_->segments[index_];
	return s.value_count == 0 ? 0 : static_cast<size_t>(message_->values[s.first_value + s.value_count - 1].element) + 1;
}

size_t EdiSegmentRef::RepetitionCount(size_t element) const {
	const auto &s = message_->segments[index_];
	size_t n = 0;
	for (uint32_t i = 0; i < s.value_count; i++) {
		auto &v = message_->values[s.first_value + i];
		if (v.element == element) {
			n = std::max<size_t>(n, static_cast<size_t>(v.repetition) + 1);
		}
	}
	return n;
}

size_t EdiSegmentRef::ComponentCount(size_t element, size_t repetition) const {
	const auto &s = message_->segments[index_];
	size_t n = 0;
	for (uint32_t i = 0; i < s.value_count; i++) {
		auto &v = message_->values[s.first_value + i];
		if (v.element == element && v.repetition == repetition) {
			n = std::max<size_t>(n, static_cast<size_t>(v.component) + 1);
		}
	}
	return n;
}

uint64_t EdiSegmentRef::offset() const {
	return message_->segments[index_].offset;
}

bool EdiNumber(std::string_view text, char decimal_mark, std::string &out) {
	std::string s(text);
	if (decimal_mark != '.') {
		auto pos = s.find(decimal_mark);
		if (pos != std::string::npos) {
			if (s.find('.') != std::string::npos || s.find(decimal_mark, pos + 1) != std::string::npos) {
				return false; // "1.234,5": no thousands separators in EDI
			}
			s[pos] = '.';
		}
	} else if (s.find(',') != std::string::npos) {
		auto pos = s.find(',');
		if (s.find('.') != std::string::npos || s.find(',', pos + 1) != std::string::npos) {
			return false;
		}
		s[pos] = '.'; // a decimal comma without UNA: EDIFACT allows both marks in data (ISO 9735 §8)
	}
	Decimal d;
	if (s.empty() || !Decimal::Parse(s, d)) {
		return false;
	}
	out = d.ToString();
	return true;
}

bool ImpliedDecimal(std::string_view text, int places, std::string &out) {
	if (text.empty() || places < 0 || places > 9) {
		return false;
	}
	size_t i = 0;
	bool negative = false;
	if (text[0] == '-') {
		negative = true;
		i = 1;
	}
	if (i == text.size()) {
		return false;
	}
	std::string digits;
	for (; i < text.size(); i++) {
		if (text[i] < '0' || text[i] > '9') {
			return false; // an Nn element has no decimal point
		}
		digits += text[i];
	}
	while (digits.size() <= static_cast<size_t>(places)) {
		digits.insert(digits.begin(), '0');
	}
	std::string s = digits.substr(0, digits.size() - places);
	if (places > 0) {
		s += "." + digits.substr(digits.size() - places);
	}
	Decimal d;
	if (!Decimal::Parse((negative ? "-" : "") + s, d)) {
		return false;
	}
	out = d.ToString();
	return true;
}

} // namespace edi

namespace edi {

void AddEdiDiagnostic(std::vector<Diagnostic> &list, Diagnostic d) {
	if (list.size() + 1 < kMaxEdiDiagnostics) {
		list.push_back(std::move(d));
	} else if (list.size() + 1 == kMaxEdiDiagnostics) {
		Diagnostic capped;
		capped.kind = d.kind;
		capped.severity = Severity::Info;
		capped.rule = "edi.diagnostics_capped";
		capped.message = "more than " + std::to_string(kMaxEdiDiagnostics - 1) +
		                 " findings; the rest are not listed (edi_segments() shows every segment)";
		list.push_back(std::move(capped));
	}
}

EdiElements Elements(const EdiSegmentRef &segment) {
	EdiElements out(segment.ElementCount());
	for (size_t e = 0; e < out.size(); e++) {
		out[e].resize(std::max<size_t>(1, segment.RepetitionCount(e)));
		for (size_t r = 0; r < out[e].size(); r++) {
			auto n = std::max<size_t>(1, segment.ComponentCount(e, r));
			for (size_t c = 0; c < n; c++) {
				out[e][r].emplace_back(segment.Get(e, c, r));
			}
		}
	}
	return out;
}

namespace {
void AppendSegments(std::string &out, const EdiMessage &m) {
	out += '[';
	for (size_t i = 0; i < m.SegmentCount(); i++) {
		auto s = m.Seg(i);
		out += i ? ",{\"tag\":" : "{\"tag\":";
		AppendJsonString(out, std::string(s.tag()));
		out += ",\"elements\":[";
		auto elements = Elements(s);
		for (size_t e = 0; e < elements.size(); e++) {
			out += e ? ",[" : "[";
			for (size_t r = 0; r < elements[e].size(); r++) {
				out += r ? ",[" : "[";
				for (size_t c = 0; c < elements[e][r].size(); c++) {
					if (c) {
						out += ',';
					}
					AppendJsonString(out, elements[e][r][c]);
				}
				out += ']';
			}
			out += ']';
		}
		out += "]}";
	}
	out += ']';
}
} // namespace

std::string EdiRawJson(const EdiInterchange &interchange, const EdiMessage &message) {
	std::string out = "{\"envelope\":";
	AppendSegments(out, interchange.envelope_segments);
	out += ",\"segments\":";
	AppendSegments(out, message);
	out += '}';
	return out;
}

} // namespace edi
