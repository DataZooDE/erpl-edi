// Helpers shared by the EDIFACT and X12 tokenisers; see edi_tokenise.hpp.
#include "edi_tokenise.hpp"

#include <algorithm>
#include <cstring>

namespace edi {
namespace tok {

// ---- diagnostics ----------------------------------------------------------------------------------------------------

Diagnostic SyntaxDiag(Severity severity, const char *rule, std::string location, std::string message) {
	Diagnostic d;
	d.kind = DiagKind::EdiSyntax;
	d.severity = severity;
	d.location = std::move(location);
	d.rule = rule;
	d.message = std::move(message);
	return d;
}

void WarnOnce(std::vector<Diagnostic> &into, const char *rule, std::string location, std::string message,
              Severity severity) {
	for (auto &d : into) {
		if (d.rule == rule) {
			return;
		}
	}
	AddEdiDiagnostic(into, SyntaxDiag(severity, rule, std::move(location), std::move(message)));
}

void WarnOncePerLocation(std::vector<Diagnostic> &into, const char *rule, std::string location, std::string message) {
	for (auto &d : into) {
		if (d.rule == rule && d.location == location) {
			return;
		}
	}
	AddEdiDiagnostic(into, SyntaxDiag(Severity::Warning, rule, std::move(location), std::move(message)));
}

// ---- the segment store ----------------------------------------------------------------------------------------------

bool IsMessageLimit(const std::string &rule) {
	return rule == "limit.edi_elements" || rule == "limit.edi_components" || rule == "limit.edi_repetitions" ||
	       rule == "limit.edi_segment";
}

void CheckCap(size_t new_index, size_t cap, const char *rule, const char *what, uint64_t segment_offset) {
	if (new_index >= cap) {
		ThrowLimit(rule, "a segment has more than " + std::to_string(cap) + " " + what + " (byte " +
		                     std::to_string(segment_offset) + ")");
	}
}

SegmentMark MarkSegment(const EdiMessage &m) {
	return {m.text.size(), m.values.size(), m.segments.size()};
}

void Rollback(EdiMessage &m, const SegmentMark &mark) {
	m.text.resize(mark.text);
	m.values.resize(mark.values);
	m.segments.resize(mark.segments);
}

uint32_t BeginSegment(EdiMessage &m, std::string_view tag, uint64_t offset) {
	EdiMessage::Segment s;
	s.tag_start = static_cast<uint32_t>(m.text.size());
	s.tag_length = static_cast<uint32_t>(tag.size());
	s.first_value = static_cast<uint32_t>(m.values.size());
	s.value_count = 0;
	s.offset = offset;
	m.text.append(tag);
	m.segments.push_back(s);
	return static_cast<uint32_t>(m.segments.size() - 1);
}

void PushValue(ParseContext &ctx, EdiMessage &m, uint32_t segment, size_t element, size_t repetition, size_t component,
               size_t &value_start) {
	ctx.ChargeNodes(1);
	m.values.push_back({segment, static_cast<uint16_t>(element), static_cast<uint16_t>(repetition),
	                    static_cast<uint16_t>(component), static_cast<uint32_t>(value_start),
	                    static_cast<uint32_t>(m.text.size() - value_start)});
	value_start = m.text.size();
}

void EndSegment(ParseContext &ctx, EdiMessage &m, uint32_t segment) {
	auto &s = m.segments[segment];
	s.value_count = static_cast<uint32_t>(m.values.size() - s.first_value);
	if (s.value_count == 0) {
		ctx.ChargeNodes(1); // a bare "XXX'" holds no component but still costs memory
	}
}

void FailMessage(EdiMessage &m, Diagnostic error) {
	if (!m.failed) {
		m.failed = true;
		m.error = std::move(error);
	}
}

// ---- reading values -------------------------------------------------------------------------------------------------

namespace {
bool AllDigits(std::string_view s) {
	return std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}
int Two(std::string_view s, size_t at) {
	return (s[at] - '0') * 10 + (s[at + 1] - '0');
}
} // namespace

std::string IsoDate(std::string_view s) {
	if ((s.size() != 6 && s.size() != 8) || !AllDigits(s)) {
		return "";
	}
	int year;
	if (s.size() == 6) {
		year = (Two(s, 0) < 70 ? 2000 : 1900) + Two(s, 0);
		s.remove_prefix(2);
	} else {
		year = Two(s, 0) * 100 + Two(s, 2);
		s.remove_prefix(4);
	}
	int month = Two(s, 0), day = Two(s, 2);
	static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
	if (month < 1 || month > 12 || day < 1 || day > days[month - 1] + (month == 2 && leap ? 1 : 0)) {
		return "";
	}
	std::string y = std::to_string(year);
	return std::string(4 - y.size(), '0') + y + "-" + std::string(s.substr(0, 2)) + "-" + std::string(s.substr(2, 2));
}

std::string IsoTime(std::string_view s, bool seconds) {
	if ((s.size() != 4 && !(seconds && s.size() == 6)) || !AllDigits(s)) {
		return "";
	}
	if (Two(s, 0) > 23 || Two(s, 2) > 59) {
		return "";
	}
	return std::string(s.substr(0, 2)) + ":" + std::string(s.substr(2, 2));
}

bool ParseCount(std::string_view text, size_t max_digits, uint64_t &out) {
	if (text.empty() || text.size() > max_digits || !AllDigits(text)) {
		return false;
	}
	out = 0;
	for (char c : text) {
		out = out * 10 + static_cast<uint64_t>(c - '0');
	}
	return true;
}

bool CountMatches(std::string_view text, uint64_t expected, size_t max_digits, uint64_t *said) {
	uint64_t n = 0;
	bool numeric = ParseCount(text, max_digits, n);
	if (said) {
		*said = n;
	}
	return numeric && n == expected;
}

// ---- character sets -------------------------------------------------------------------------------------------------

namespace {
// Windows-1252 0x80..0x9F -> code point; the five undefined bytes map to the C1 controls, as WHATWG does.
// (edi_xml.cpp has its own copy in an anonymous namespace; this is the one both tokenisers share.)
const uint16_t CP1252_HIGH[32] = {0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
                                  0x2039, 0x0152, 0x008D, 0x017D, 0x008F, 0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
                                  0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178};

void AppendCodePoint(std::string &out, uint32_t cp) {
	if (cp < 0x80) {
		out += static_cast<char>(cp);
	} else if (cp < 0x800) {
		out += static_cast<char>(0xC0 | (cp >> 6));
		out += static_cast<char>(0x80 | (cp & 0x3F));
	} else {
		out += static_cast<char>(0xE0 | (cp >> 12));
		out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
		out += static_cast<char>(0x80 | (cp & 0x3F));
	}
}
} // namespace

void AppendLatin1(std::string_view in, std::string &out) {
	for (unsigned char c : in) {
		AppendCodePoint(out, c);
	}
}

void AppendCp1252(std::string_view in, std::string &out) {
	for (unsigned char c : in) {
		AppendCodePoint(out, c >= 0x80 && c < 0xA0 ? CP1252_HIGH[c - 0x80] : c);
	}
}

void RecodeMessage(EdiMessage &m, ConvertFn convert, ParseContext &ctx) {
	std::string out;
	out.reserve(m.text.size() + m.text.size() / 8);
	std::string_view old(m.text);
	auto move_span = [&](uint32_t &start, uint32_t &length) {
		size_t begin = out.size();
		convert(old.substr(start, length), out);
		start = static_cast<uint32_t>(begin);
		length = static_cast<uint32_t>(out.size() - begin);
	};
	// Tags and values are stored in the order they were read, so one pass rebuilds the buffer.
	for (auto &s : m.segments) {
		ctx.CheckCancel();
		move_span(s.tag_start, s.tag_length);
		for (uint32_t i = 0; i < s.value_count; i++) {
			auto &v = m.values[s.first_value + i];
			move_span(v.start, v.length);
		}
	}
	ctx.ChargeDecoded(out.size() > m.text.size() ? out.size() - m.text.size() : 0);
	m.text = std::move(out);
}

// ---- detection ------------------------------------------------------------------------------------------------------

bool IsAlnumByte(uint8_t c) {
	return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

namespace {
bool IsAlnum(uint8_t c) {
	return IsAlnumByte(c);
}
bool IsSeparatorChar(uint8_t c) {
	return (c > ' ' && c < 0x7F && !IsAlnum(c)) || c == '\r' || c == '\n';
}
} // namespace

bool IsUnaServiceString(const uint8_t *s) {
	const uint8_t structural[] = {s[0], s[1], s[3], s[5]}; // component, element, release, terminator
	for (size_t i = 0; i < 4; i++) {
		if (!IsSeparatorChar(structural[i])) {
			return false;
		}
		for (size_t j = i + 1; j < 4; j++) {
			if (structural[i] == structural[j]) {
				return false;
			}
		}
	}
	return true;
}

namespace {
bool IsIsaSeparator(uint8_t c) {
	return c > 0x20 && c < 0x7F && !IsAlnum(c);
}
bool IsLineByte(uint8_t c) {
	return c == '\r' || c == '\n';
}
} // namespace

IsaCheck CheckIsaAt(ByteView in, size_t pos, size_t *isa16) {
	if (pos >= in.size || in.size - pos < 4 || std::memcmp(in.data + pos, "ISA", 3) != 0 ||
	    !IsIsaSeparator(in.data[pos + 3])) {
		return IsaCheck::NotIsa;
	}
	const uint8_t element = in.data[pos + 3];
	const size_t window_end = std::min(in.size, pos + kIsaScanWindow);
	size_t seen = 0, at = pos + 3;
	for (size_t i = pos + 3; i < window_end && seen < 16; i++) {
		if (in.data[i] == element) {
			seen++;
			at = i;
		}
	}
	if (seen < 16 || at + 2 >= in.size) {
		return IsaCheck::Incomplete;
	}
	const uint8_t component = in.data[at + 1], terminator = in.data[at + 2];
	const bool newline = IsLineByte(terminator);
	if (!IsIsaSeparator(component) || component == element || (!newline && !IsIsaSeparator(terminator)) ||
	    terminator == element || terminator == component) {
		return IsaCheck::BadSeparators;
	}
	if (isa16) {
		*isa16 = at;
	}
	return IsaCheck::Ok;
}

bool LooksLikeIsaAt(ByteView in, size_t pos) {
	return CheckIsaAt(in, pos) == IsaCheck::Ok;
}

bool StartsEdifactInterchangeAt(ByteView in, size_t pos) {
	if (pos >= in.size || in.size - pos < 4) {
		return false;
	}
	const uint8_t *p = in.data + pos;
	if (std::memcmp(p, "UNA", 3) == 0) {
		return in.size - pos >= 9 && IsUnaServiceString(p + 3);
	}
	return std::memcmp(p, "UNB", 3) == 0 && p[3] > ' ' && p[3] < 0x7F && !IsAlnum(p[3]);
}

} // namespace tok

std::vector<EdiInterchange> ParseEdiInterchanges(ByteView bytes, ParseContext &ctx) {
	ctx.CheckInput(bytes.size);
	std::vector<EdiInterchange> out;
	size_t pos = 0;
	for (;;) {
		// The syntax is decided where the interchange starts; the tokeniser stops where the other one begins.
		size_t from = pos;
		if (from == 0 && bytes.size >= 3 && bytes.data[0] == 0xEF && bytes.data[1] == 0xBB && bytes.data[2] == 0xBF) {
			from = 3;
		}
		while (from < bytes.size && (bytes.data[from] == ' ' || (bytes.data[from] >= '\t' && bytes.data[from] <= '\r'))) {
			from++;
		}
		size_t end = bytes.size;
		bool x12 = from + 4 <= bytes.size && std::memcmp(bytes.data + from, "ISA", 3) == 0 && bytes.data[from + 3] > ' ' &&
		           bytes.data[from + 3] < 0x7F && !tok::IsAlnumByte(bytes.data[from + 3]);
		std::vector<EdiInterchange> part;
		try {
			part = x12 ? ParseX12At(bytes, ctx, pos, true, end) : ParseEdifactAt(bytes, ctx, pos, true, end);
		} catch (EdiError &e) {
			// A later part that cannot be read must not discard the interchanges before it (it used to be trailing
			// junk with a warning). Not the first part, and not the file-wide limits: those stay file errors.
			const auto &rule = e.diag.rule;
			const bool file_wide = rule == "limit.cancelled" || rule == "limit.input_bytes" || rule == "limit.nodes";
			if (out.empty() || file_wide) {
				throw;
			}
			Diagnostic d = e.diag;
			d.severity = Severity::Warning;
			d.kind = DiagKind::EdiSyntax;
			d.location = "byte " + std::to_string(from);
			AddEdiDiagnostic(out.back().warnings, std::move(d));
			break;
		}
		for (auto &ic : part) {
			out.push_back(std::move(ic));
		}
		if (end >= bytes.size || end <= pos) {
			break;
		}
		pos = end;
	}
	return out;
}

} // namespace edi
