// The ANSI X12 tokeniser (ADR 0006). Bytes in, EdiInterchange out: separators come from the ISA, values are stored as
// flat spans, and every problem is either a file error (EdiError), a message error (EdiMessage::failed) or a
// warning. Offsets are byte offsets in the original input, also after a BOM and after a Windows-1252 conversion.
#include "edi_segments.hpp"

#include <algorithm>
#include <cstring>

namespace edi {

namespace {

// ---- limits (ADR decision 2) -------------------------------------------------------------------------------------
// The ADR's 99 elements per segment is sized for EDIFACT. X12 has segments with long repeating groups (PO1 and
// CTP pairs) and user-defined ones, and the cap only has to bound memory, not validate: 999 elements of at most 99
// components each stay far below what the 1 MiB segment limit and the node budget allow anyway.
constexpr size_t kMaxElements = 999;
constexpr size_t kMaxComponents = 99;
constexpr size_t kMaxRepetitions = 999;
constexpr size_t kMaxSegmentBytes = 1u << 20;
constexpr size_t kCancelEveryBytes = 64u << 10;
constexpr size_t kMaxDiagnostics = 100; // per list: a hostile file must not make the diagnostics the problem
constexpr size_t kIsaScanWindow = 1024; // where the 16th element separator of an ISA is looked for
constexpr size_t kNone = static_cast<size_t>(-1);

// Rule ids (decision 9).
const char *const RULE_COUNT = "edi.syntax.count";
const char *const RULE_REFERENCE = "edi.syntax.reference";
const char *const RULE_SEPARATOR = "edi.syntax.separator";
const char *const RULE_CHARSET = "edi.syntax.charset_mismatch";
const char *const RULE_TRUNCATED = "edi.syntax.truncated";
const char *const RULE_LINE_BREAKS = "edi.syntax.line_breaks";
const char *const RULE_TAG = "edi.syntax.tag";

// ---- small helpers -----------------------------------------------------------------------------------------------

bool IsAsciiAlnum(unsigned char c) {
	return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

bool IsSpace(unsigned char c) {
	return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

bool IsLineBreak(unsigned char c) {
	return c == '\r' || c == '\n';
}

//! A byte that can be a separator: printable ASCII, not a letter or digit. Whitespace is excluded (the newline
//! terminator is decided separately), so skipping blanks between segments can never eat a separator.
bool IsSeparatorByte(unsigned char c) {
	return c > 0x20 && c < 0x7F && !IsAsciiAlnum(c);
}

bool ValidTag(std::string_view tag) {
	auto tag_char = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); };
	return tag.size() >= 2 && tag.size() <= 3 && std::all_of(tag.begin(), tag.end(), tag_char);
}

Diagnostic Syntax(Severity severity, const char *rule, std::string location, std::string message) {
	Diagnostic d;
	d.kind = DiagKind::EdiSyntax;
	d.severity = severity;
	d.location = std::move(location);
	d.rule = rule;
	d.message = std::move(message);
	return d;
}

void AddDiagnostic(std::vector<Diagnostic> &list, Diagnostic d) {
	if (list.size() < kMaxDiagnostics) {
		list.push_back(std::move(d));
	}
}

[[noreturn]] void FileError(const char *rule, std::string message) {
	throw EdiError(Syntax(Severity::Error, rule, "ISA", std::move(message)));
}

//! Digits only, at most 9 of them (the control counts). False for anything else.
bool ParseCount(std::string_view text, uint64_t &out) {
	if (text.empty() || text.size() > 9) {
		return false;
	}
	out = 0;
	for (char c : text) {
		if (c < '0' || c > '9') {
			return false;
		}
		out = out * 10 + static_cast<uint64_t>(c - '0');
	}
	return true;
}

std::string Trimmed(std::string_view s) {
	size_t b = 0, e = s.size();
	while (b < e && s[b] == ' ') {
		b++;
	}
	while (e > b && s[e - 1] == ' ') {
		e--;
	}
	return std::string(s.substr(b, e - b));
}

bool AllDigits(std::string_view s, size_t length) {
	return s.size() == length && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

//! ISA09 YYMMDD → "YYYY-MM-DD", pivot 00-69 → 20xx (ADR decision 8); "" for anything that is not a calendar date.
std::string IsoDate(std::string_view yymmdd) {
	if (!AllDigits(yymmdd, 6)) {
		return "";
	}
	auto two = [&](size_t at) { return (yymmdd[at] - '0') * 10 + (yymmdd[at + 1] - '0'); };
	int year = (two(0) < 70 ? 2000 : 1900) + two(0), month = two(2), day = two(4);
	static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
	if (month < 1 || month > 12 || day < 1 || day > days[month - 1] + (month == 2 && leap ? 1 : 0)) {
		return "";
	}
	return std::to_string(year) + "-" + std::string(yymmdd.substr(2, 2)) + "-" + std::string(yymmdd.substr(4, 2));
}

//! ISA10 HHMM → "HH:MM", "" if not a time.
std::string IsoTime(std::string_view hhmm) {
	if (!AllDigits(hhmm, 4) || hhmm.substr(0, 2) > "23" || hhmm.substr(2, 2) > "59") {
		return "";
	}
	return std::string(hhmm.substr(0, 2)) + ":" + std::string(hhmm.substr(2, 2));
}

// ---- Windows-1252 (decision 4: a file that is not UTF-8 is read as Windows-1252) ---------------------------------
// 0x80..0x9F → code point; the five undefined bytes map to the C1 controls, as WHATWG does. The same table lives in
// edi_xml.cpp (anonymous namespace there); a shared core helper is the clean fix, left out so that the two
// tokenisers do not both edit edi_core in parallel.
const uint16_t CP1252_HIGH[32] = {0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
                                  0x2039, 0x0152, 0x008D, 0x017D, 0x008F, 0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
                                  0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178};

void AppendCp1252(std::string &out, std::string_view bytes) {
	for (unsigned char c : bytes) {
		uint32_t cp = c >= 0x80 && c < 0xA0 ? CP1252_HIGH[c - 0x80] : c;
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
}

std::string FromCp1252(std::string_view bytes) {
	std::string out;
	AppendCp1252(out, bytes);
	return out;
}

//! Re-decode a message's text value by value. Tags are ASCII, so only spans move; segment offsets (original bytes)
//! are untouched.
void RecodeCp1252(EdiMessage &m, ParseContext &ctx) {
	std::string out;
	out.reserve(m.text.size() + m.text.size() / 4);
	std::string_view old(m.text);
	for (auto &s : m.segments) {
		ctx.CheckCancel();
		size_t tag_at = out.size();
		AppendCp1252(out, old.substr(s.tag_start, s.tag_length));
		s.tag_start = static_cast<uint32_t>(tag_at);
		for (uint32_t i = 0; i < s.value_count; i++) {
			auto &v = m.values[s.first_value + i];
			size_t start = out.size();
			AppendCp1252(out, old.substr(v.start, v.length));
			v.start = static_cast<uint32_t>(start);
			v.length = static_cast<uint32_t>(out.size() - start);
		}
	}
	ctx.ChargeDecoded(out.size() > m.text.size() ? out.size() - m.text.size() : 0);
	m.text = std::move(out);
	m.reference = FromCp1252(m.reference);
	m.type = FromCp1252(m.type);
	m.version = FromCp1252(m.version);
	m.association = FromCp1252(m.association);
}

// ---- where an interchange starts ---------------------------------------------------------------------------------

size_t BomLength(ByteView in) {
	return in.size >= 3 && in.data[0] == 0xEF && in.data[1] == 0xBB && in.data[2] == 0xBF ? 3 : 0;
}

size_t SkipSpace(ByteView in, size_t pos) {
	while (pos < in.size && IsSpace(in.data[pos])) {
		pos++;
	}
	return pos;
}

bool StartsWithIsa(ByteView in, size_t pos) {
	return pos < in.size && in.size - pos >= 4 && std::memcmp(in.data + pos, "ISA", 3) == 0 &&
	       IsSeparatorByte(in.data[pos + 3]);
}

// ---- the reader: one interchange ---------------------------------------------------------------------------------

//! Group state for the GE checks and for the version of the messages inside.
struct Group {
	bool open = false;
	std::string control, version, association;
	uint64_t sets = 0;
};

class X12Reader {
public:
	X12Reader(ByteView in, ParseContext &ctx, size_t start) : in_(in), ctx_(ctx), start_(start), pos_(start) {}

	EdiInterchange Read();
	//! Where the next interchange can start.
	size_t position() const { return pos_; }

private:
	// ISA
	void ReadIsa();
	void DecideRepetition();

	// segments
	void ReadSegments();
	void SkipBlanks();
	size_t FindSegmentEnd(size_t from) const;
	size_t FindTagEnd(size_t from, size_t end) const;
	void Account(size_t bytes);
	bool AppendSegment(EdiMessage &target, const EdiSeparators &sep, size_t from, size_t tag_end, size_t end);
	void Dispatch(size_t from, size_t tag_end, size_t end);
	void AppendOutside(size_t from, size_t tag_end, size_t end);
	void AppendInMessage(size_t from, size_t tag_end, size_t end);
	void NoteLineBreaks(bool in_message);

	// structure
	void StartMessage(size_t from, size_t tag_end, size_t end);
	void EndMessage(size_t from, size_t tag_end, size_t end);
	void CloseMessage(bool truncated);
	void FailMessage(const char *rule, const std::string &what);
	void StartGroup(size_t from, size_t tag_end, size_t end);
	void EndGroup(size_t from, size_t tag_end, size_t end);
	void EndInterchange(size_t from, size_t tag_end, size_t end);

	// the end
	void Finish();
	void FillEnvelope();

	void Warn(const char *rule, std::string location, std::string message) {
		AddDiagnostic(ic_.warnings, Syntax(Severity::Warning, rule, std::move(location), std::move(message)));
	}
	EdiMessage &Open() { return ic_.messages[open_]; }
	const char *chars() const { return reinterpret_cast<const char *>(in_.data); }
	//! The segment just stored in the envelope.
	EdiSegmentRef LastEnvelopeSegment() const {
		return ic_.envelope_segments.Seg(ic_.envelope_segments.SegmentCount() - 1);
	}

	ByteView in_;
	ParseContext &ctx_;
	size_t start_, pos_;
	EdiInterchange ic_;
	bool newline_terminated_ = false;
	size_t unaccounted_ = 0;

	size_t open_ = kNone;   // index of the ST..SE being read in ic_.messages
	bool skipping_ = false; // that message failed: its segments are only scanned, until SE / ST / GE / IEA
	bool message_breaks_warned_ = false, interchange_breaks_warned_ = false;
	Group group_;
	uint64_t groups_ = 0;
	bool closed_ = false; // IEA read
	bool stop_ = false;   // the ISA of the next interchange came before an IEA
};

// ---- ISA ----------------------------------------------------------------------------------------------------------

//! The ISA is a fixed 106-byte segment, so separators could be read from positions. Counting element separators
//! gives the same bytes for every conforming ISA and also reads the files that pad differently (or not at all), so
//! there is one path, not two: element separator = byte 3, ISA16 = the byte after the 16th element separator, the
//! segment terminator = the byte after ISA16 (ADR decision 5). A CR or LF there makes the newline the terminator.
void X12Reader::ReadIsa() {
	const unsigned char element = in_.data[start_ + 3];
	const size_t window_end = std::min(in_.size, start_ + kIsaScanWindow);
	size_t seen = 0, at = start_ + 3;
	for (size_t i = start_ + 3; i < window_end && seen < 16; i++) {
		if (in_.data[i] == element) {
			seen++;
			at = i;
		}
	}
	if (seen < 16 || at + 2 >= in_.size) {
		FileError(RULE_SEPARATOR, "the ISA segment is incomplete: it needs 16 elements, ISA16 and a segment terminator");
	}
	const unsigned char component = in_.data[at + 1], terminator = in_.data[at + 2];
	newline_terminated_ = IsLineBreak(terminator);
	if (!IsSeparatorByte(component) || component == element || (!newline_terminated_ && !IsSeparatorByte(terminator)) ||
	    terminator == element || terminator == component) {
		FileError(RULE_SEPARATOR, "the ISA names separators that cannot be told apart (the element separator, ISA16 and "
		                          "the segment terminator must be three different punctuation bytes)");
	}
	ic_.syntax = EdiSyntax::X12;
	ic_.separators.element = static_cast<char>(element);
	ic_.separators.component = static_cast<char>(component);
	// CR LF is one terminator: the segment ends at the CR and the LF is a blank before the next segment
	ic_.separators.segment = static_cast<char>(terminator == '\r' ? '\n' : terminator);
	ic_.separators.release = 0; // X12 has no release character (decision 5)
	ic_.separators.decimal_mark = '.';

	// The ISA's own elements are not split: ISA11 and ISA16 are separator characters themselves.
	EdiSeparators isa_only = ic_.separators;
	isa_only.component = 0;
	isa_only.repetition = 0;
	AppendSegment(ic_.envelope_segments, isa_only, start_, start_ + 3, at + 2);
	pos_ = at + 3;
	DecideRepetition();
}

//! ISA11 is the repetition separator from version 00501 on; before, it was the standards identifier "U", and 00401
//! files with another character there use it as one (decision 5). Either way the rule is the same: a punctuation
//! byte is the separator, a letter ("U") is not, so the version does not have to be looked at. A byte that is also
//! another separator cannot be both: no repetition separator, one warning.
void X12Reader::DecideRepetition() {
	std::string_view isa11 = ic_.envelope_segments.Seg(0).Get(10);
	ic_.separators.repetition = 0;
	if (isa11.size() != 1 || !IsSeparatorByte(static_cast<unsigned char>(isa11[0]))) {
		return;
	}
	char c = isa11[0];
	if (c == ic_.separators.element || c == ic_.separators.component || c == ic_.separators.segment) {
		Warn(RULE_SEPARATOR, "ISA11",
		     "ISA11 repeats another separator of this interchange, so there is no repetition separator");
		return;
	}
	ic_.separators.repetition = c;
}

// ---- segments -----------------------------------------------------------------------------------------------------

void X12Reader::SkipBlanks() {
	size_t from = pos_;
	while (pos_ < in_.size && IsSpace(in_.data[pos_])) {
		pos_++;
		if (((pos_ - from) & 0xFFFF) == 0) {
			ctx_.CheckCancel();
		}
	}
}

//! Cancellation is polled every 64 KiB scanned (decision 2).
void X12Reader::Account(size_t bytes) {
	unaccounted_ += bytes;
	if (unaccounted_ >= kCancelEveryBytes) {
		unaccounted_ = 0;
		ctx_.CheckCancel();
	}
}

//! The terminator of the segment that starts at `from`, looked for in a window of max_segment_bytes + 1, so that a
//! file without terminators is refused after 1 MiB and not after 60 MB. kNone: the input ends first.
size_t X12Reader::FindSegmentEnd(size_t from) const {
	const size_t limit = std::min(in_.size, from + kMaxSegmentBytes + 1);
	const unsigned char *begin = in_.data + from, *end = in_.data + limit, *hit = end;
	if (newline_terminated_) {
		hit = std::find_if(begin, end, [](unsigned char c) { return IsLineBreak(c); });
	} else if (auto *p = std::memchr(begin, static_cast<unsigned char>(ic_.separators.segment), limit - from)) {
		hit = static_cast<const unsigned char *>(p);
	}
	if (hit != end) {
		return static_cast<size_t>(hit - in_.data);
	}
	if (limit < in_.size) {
		ThrowLimit("limit.edi_segment",
		           "a segment is longer than " + std::to_string(kMaxSegmentBytes) + " bytes or has no terminator");
	}
	return kNone;
}

size_t X12Reader::FindTagEnd(size_t from, size_t end) const {
	auto *hit = std::memchr(in_.data + from, static_cast<unsigned char>(ic_.separators.element), end - from);
	return hit ? static_cast<size_t>(static_cast<const unsigned char *>(hit) - in_.data) : end;
}

//! Tokenise [from, end) into `target`: the tag, then one value per component (empty ones too, so that positions stay
//! addressable). Values are appended in (element, repetition, component) order, which the accessors binary-search.
//! A cap is checked before the value that would exceed it is stored (decision 2). True if CR/LF were dropped.
bool X12Reader::AppendSegment(EdiMessage &target, const EdiSeparators &sep, size_t from, size_t tag_end, size_t end) {
	const size_t index = target.segments.size();
	EdiMessage::Segment seg;
	seg.tag_start = static_cast<uint32_t>(target.text.size());
	seg.tag_length = static_cast<uint32_t>(tag_end - from);
	seg.first_value = static_cast<uint32_t>(target.values.size());
	seg.value_count = 0;
	seg.offset = from;
	target.text.append(chars() + from, tag_end - from);
	target.segments.push_back(seg);
	if (tag_end >= end) {
		return false; // a tag without elements
	}

	size_t element = 0, repetition = 0, component = 0;
	size_t value_start = target.text.size();
	bool dropped = false;
	auto flush = [&]() {
		ctx_.ChargeNodes(1);
		EdiMessage::Value v;
		v.segment = static_cast<uint32_t>(index);
		v.element = static_cast<uint16_t>(element);
		v.repetition = static_cast<uint16_t>(repetition);
		v.component = static_cast<uint16_t>(component);
		v.start = static_cast<uint32_t>(value_start);
		v.length = static_cast<uint32_t>(target.text.size() - value_start);
		target.values.push_back(v);
		target.segments[index].value_count++;
		value_start = target.text.size();
	};
	auto advance = [&](size_t &counter, size_t cap, const char *what) {
		if (counter + 1 >= cap) {
			ThrowLimit("limit.edi_segment", "a segment has more than " + std::to_string(cap) + " " + what);
		}
		flush();
		counter++;
	};
	for (size_t i = tag_end + 1; i < end; i++) {
		unsigned char c = in_.data[i];
		if (c == static_cast<unsigned char>(sep.element)) {
			advance(element, kMaxElements, "elements");
			repetition = component = 0;
		} else if (sep.repetition && c == static_cast<unsigned char>(sep.repetition)) {
			advance(repetition, kMaxRepetitions, "repetitions of one element");
			component = 0;
		} else if (sep.component && c == static_cast<unsigned char>(sep.component)) {
			advance(component, kMaxComponents, "components in one element");
		} else if (!newline_terminated_ && IsLineBreak(c)) {
			dropped = true; // a hard wrap inside the segment (decision 5)
		} else {
			target.text += static_cast<char>(c);
		}
	}
	flush();
	return dropped;
}

//! One warning per message (decision 5): the interchange for segments outside a transaction set.
void X12Reader::NoteLineBreaks(bool in_message) {
	bool &warned = in_message ? message_breaks_warned_ : interchange_breaks_warned_;
	if (warned) {
		return;
	}
	warned = true;
	auto d = Syntax(Severity::Warning, RULE_LINE_BREAKS, "",
	                "line breaks inside segments were dropped; the segment terminator is not a newline");
	AddDiagnostic(in_message ? Open().warnings : ic_.warnings, std::move(d));
}

void X12Reader::ReadSegments() {
	while (!closed_ && !stop_) {
		SkipBlanks();
		if (pos_ >= in_.size) {
			return;
		}
		const size_t from = pos_, end = FindSegmentEnd(from);
		if (end == kNone) {
			return; // an unterminated tail is not trusted
		}
		Account(end - from + 1);
		pos_ = end + 1;
		if (end == from) {
			continue; // a stray terminator
		}
		Dispatch(from, FindTagEnd(from, end), end);
		if (stop_) {
			pos_ = from; // that ISA belongs to the next interchange
		}
	}
}

// ---- what a segment means -----------------------------------------------------------------------------------------

void X12Reader::Dispatch(size_t from, size_t tag_end, size_t end) {
	std::string_view tag(chars() + from, tag_end - from);
	if (!ValidTag(tag)) {
		if (open_ != kNone) {
			FailMessage(RULE_TAG, "a segment inside the transaction set has no valid tag (2-3 capital letters or digits)");
		} else {
			Warn(RULE_TAG, "", "a segment outside any transaction set has no valid tag and was skipped");
		}
		return;
	}
	if (tag == "ISA") {
		stop_ = true;
	} else if (tag == "ST") {
		StartMessage(from, tag_end, end);
	} else if (tag == "SE") {
		EndMessage(from, tag_end, end);
	} else if (tag == "GS") {
		StartGroup(from, tag_end, end);
	} else if (tag == "GE") {
		EndGroup(from, tag_end, end);
	} else if (tag == "IEA") {
		EndInterchange(from, tag_end, end);
	} else if (open_ != kNone) {
		AppendInMessage(from, tag_end, end);
	} else {
		AppendOutside(from, tag_end, end);
	}
}

void X12Reader::AppendOutside(size_t from, size_t tag_end, size_t end) {
	if (AppendSegment(ic_.envelope_segments, ic_.separators, from, tag_end, end)) {
		NoteLineBreaks(false);
	}
}

void X12Reader::AppendInMessage(size_t from, size_t tag_end, size_t end) {
	if (!skipping_ && AppendSegment(Open(), ic_.separators, from, tag_end, end)) {
		NoteLineBreaks(true);
	}
}

void X12Reader::FailMessage(const char *rule, const std::string &what) {
	auto &m = Open();
	if (!m.failed) {
		m.failed = true;
		m.error = Syntax(Severity::Error, rule, "ST",
		                 what + " (the transaction set starts at byte " + std::to_string(m.offset) + ")");
	}
	skipping_ = true;
}

//! Leave the open message. At a boundary (ST, GS, GE, IEA, ISA, end of input) a message that its SE did not close is
//! truncated; the next ST then resynchronises by simply starting the next message (decision 6).
void X12Reader::CloseMessage(bool truncated) {
	if (open_ == kNone) {
		return;
	}
	if (truncated && !skipping_) {
		FailMessage(RULE_TRUNCATED, "the transaction set ends without an SE");
	}
	open_ = kNone;
	skipping_ = false;
}

void X12Reader::StartMessage(size_t from, size_t tag_end, size_t end) {
	CloseMessage(true);
	ic_.messages.emplace_back();
	open_ = ic_.messages.size() - 1;
	message_breaks_warned_ = false;
	auto &m = Open();
	m.offset = from;
	m.version = group_.version;
	m.association = group_.association;
	group_.sets++;
	if (AppendSegment(m, ic_.separators, from, tag_end, end)) {
		NoteLineBreaks(true);
	}
	m.type = std::string(m.Seg(0).Get(0));
	m.reference = std::string(m.Seg(0).Get(1));
}

//! SE01 counts the segments from ST to SE inclusive, SE02 repeats ST02 (decision 5). A wrong one is a warning on the
//! message, which is still delivered.
void X12Reader::EndMessage(size_t from, size_t tag_end, size_t end) {
	if (open_ == kNone) {
		Warn(RULE_COUNT, "SE", "an SE without a transaction set before it");
		AppendOutside(from, tag_end, end);
		return;
	}
	if (skipping_) {
		CloseMessage(false);
		return;
	}
	if (AppendSegment(Open(), ic_.separators, from, tag_end, end)) {
		NoteLineBreaks(true);
	}
	auto &m = Open();
	auto se = m.Seg(m.SegmentCount() - 1);
	uint64_t stated = 0;
	if (!ParseCount(se.Get(0), stated) || stated != m.SegmentCount()) {
		AddDiagnostic(m.warnings, Syntax(Severity::Warning, RULE_COUNT, "SE",
		                                 "SE01 does not match the " + std::to_string(m.SegmentCount()) +
		                                     " segments from ST to SE"));
	}
	if (se.Get(1) != m.reference) {
		AddDiagnostic(m.warnings,
		              Syntax(Severity::Warning, RULE_REFERENCE, "SE", "SE02 is not the reference of the ST"));
	}
	CloseMessage(false);
}

void X12Reader::StartGroup(size_t from, size_t tag_end, size_t end) {
	CloseMessage(true);
	if (group_.open) {
		Warn(RULE_COUNT, "GS", "a functional group is not closed by a GE before the next GS");
	}
	AppendOutside(from, tag_end, end);
	auto gs = LastEnvelopeSegment();
	std::string_view gs08 = gs.Get(7); // "004010X348": the version, then the implementation reference
	group_ = Group();
	group_.open = true;
	group_.control = std::string(gs.Get(5));
	group_.version = std::string(gs08.substr(0, 6));
	group_.association = gs08.size() > 6 ? std::string(gs08.substr(6)) : std::string();
	groups_++;
}

void X12Reader::EndGroup(size_t from, size_t tag_end, size_t end) {
	CloseMessage(true);
	AppendOutside(from, tag_end, end);
	auto ge = LastEnvelopeSegment();
	if (!group_.open) {
		Warn(RULE_COUNT, "GE", "a GE without a GS before it");
		return;
	}
	uint64_t stated = 0;
	if (!ParseCount(ge.Get(0), stated) || stated != group_.sets) {
		Warn(RULE_COUNT, "GE01",
		     "GE01 does not match the " + std::to_string(group_.sets) + " transaction sets of the group");
	}
	if (ge.Get(1) != group_.control) {
		Warn(RULE_REFERENCE, "GE02", "GE02 is not the control number of the GS");
	}
	group_.open = false;
}

void X12Reader::EndInterchange(size_t from, size_t tag_end, size_t end) {
	CloseMessage(true);
	AppendOutside(from, tag_end, end);
	auto iea = LastEnvelopeSegment();
	if (group_.open) {
		Warn(RULE_COUNT, "GE", "the interchange ends with a functional group that has no GE");
		group_.open = false;
	}
	uint64_t stated = 0;
	if (!ParseCount(iea.Get(0), stated) || stated != groups_) {
		Warn(RULE_COUNT, "IEA01",
		     "IEA01 does not match the " + std::to_string(groups_) + " functional groups of the interchange");
	}
	if (iea.Get(1) != ic_.envelope_segments.Seg(0).Get(12)) {
		Warn(RULE_REFERENCE, "IEA02", "IEA02 is not the control number of the ISA");
	}
	closed_ = true;
}

// ---- the end of an interchange ------------------------------------------------------------------------------------

//! ISA05-10, 12, 13 and 15 into the envelope: padding trimmed, the date as ISO text.
void X12Reader::FillEnvelope() {
	auto isa = ic_.envelope_segments.Seg(0);
	auto &env = ic_.envelope;
	env.present = true;
	env.sender_qualifier = Trimmed(isa.Get(4));
	env.sender = Trimmed(isa.Get(5));
	env.receiver_qualifier = Trimmed(isa.Get(6));
	env.receiver = Trimmed(isa.Get(7));
	env.prepared_date = IsoDate(isa.Get(8));
	env.prepared_time = IsoTime(isa.Get(9));
	env.syntax_version = Trimmed(isa.Get(11));
	env.control_reference = Trimmed(isa.Get(12));
	env.test = isa.Get(14) == "T";
	env.charset.clear(); // X12 declares none
}

void X12Reader::Finish() {
	CloseMessage(true);
	if (group_.open) {
		Warn(RULE_COUNT, "GE", "the interchange ends with a functional group that has no GE");
	}
	if (!closed_) {
		Warn(RULE_TRUNCATED, "IEA", "the interchange has no IEA");
	}
	// X12 declares no character set: valid UTF-8 (ASCII included) is taken as it is, anything else is Windows-1252
	// (decision 4), with one warning for the interchange.
	const size_t end = (closed_ || stop_) ? pos_ : in_.size;
	uint64_t first_invalid = 0;
	if (CountInvalidUtf8(in_.data + start_, end - start_, first_invalid, &ctx_) > 0) {
		RecodeCp1252(ic_.envelope_segments, ctx_);
		for (auto &m : ic_.messages) {
			RecodeCp1252(m, ctx_);
		}
		Warn(RULE_CHARSET, "ISA",
		     "the interchange is not valid UTF-8 (first bad byte at offset " + std::to_string(start_ + first_invalid) +
		         ") and was read as Windows-1252");
	}
	FillEnvelope(); // after the re-decoding: sender and receiver are text too
}

EdiInterchange X12Reader::Read() {
	ReadIsa();
	ReadSegments();
	Finish();
	if (!closed_ && !stop_) {
		pos_ = in_.size;
	}
	return std::move(ic_);
}

} // namespace

// ---- public interface ---------------------------------------------------------------------------------------------

bool LooksLikeX12(ByteView bytes) {
	return StartsWithIsa(bytes, SkipSpace(bytes, BomLength(bytes)));
}

std::vector<EdiInterchange> ParseX12(ByteView bytes, ParseContext &ctx) {
	ctx.CheckInput(bytes.size);
	size_t pos = SkipSpace(bytes, BomLength(bytes));
	if (!StartsWithIsa(bytes, pos)) {
		FileError(RULE_SEPARATOR, "the input does not start with an ISA segment");
	}
	std::vector<EdiInterchange> out;
	while (true) {
		X12Reader reader(bytes, ctx, pos);
		out.push_back(reader.Read());
		pos = SkipSpace(bytes, reader.position());
		if (pos >= bytes.size) {
			break;
		}
		if (!StartsWithIsa(bytes, pos)) {
			AddDiagnostic(out.back().warnings, Syntax(Severity::Warning, RULE_COUNT, "IEA",
			                                          "bytes after the last interchange are not an ISA and were ignored"));
			break;
		}
	}
	return out;
}

} // namespace edi
