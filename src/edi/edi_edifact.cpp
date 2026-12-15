// The EDIFACT tokeniser (ADR 0006, decisions 1-6 and 9): bytes -> interchanges of flat segments.
//
// Two stages. The tokeniser walks the bytes once, splits them into segments, elements, repetitions and components and
// builds the envelope and message structure (UNB/UNG/UNH..UNT/UNE/UNZ). Everything that needs the whole interchange
// comes afterwards in Finish*: decoding the character set (one decision per interchange), reading the UNB/UNH fields
// and checking the UNT/UNZ counts and references. Separators, release characters and the character set never leave
// this file (decision 1); text is only decoded, never rewritten (decision 3).
#include "edi_segments.hpp"

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>

namespace edi {

namespace {

// ---- limits (decision 2) --------------------------------------------------------------------------------------------
constexpr size_t kMaxSegmentBytes = size_t(1) << 20;
constexpr size_t kMaxElements = 99;
constexpr size_t kMaxComponents = 99;
constexpr size_t kMaxRepetitions = 999;
constexpr size_t kPollBytes = 64 * 1024; // CheckCancel at least this often while scanning
constexpr uint64_t kNone = ~uint64_t(0);

// ---- diagnostics ----------------------------------------------------------------------------------------------------
Diagnostic MakeDiag(Severity severity, const char *rule, std::string location, std::string message) {
	Diagnostic d;
	d.kind = DiagKind::EdiSyntax;
	d.severity = severity;
	d.location = std::move(location);
	d.rule = rule;
	d.message = std::move(message);
	return d;
}

[[noreturn]] void ThrowSyntax(const char *rule, std::string location, std::string message) {
	throw EdiError(MakeDiag(Severity::Error, rule, std::move(location), std::move(message)));
}

//! A warning is reported once per rule and list: a message with 40 wrapped lines gets one line_breaks warning.
void WarnOnce(std::vector<Diagnostic> &into, const char *rule, std::string location, std::string message) {
	for (auto &d : into) {
		if (d.rule == rule) {
			return;
		}
	}
	into.push_back(MakeDiag(Severity::Warning, rule, std::move(location), std::move(message)));
}

std::string At(uint64_t offset) {
	return "byte " + std::to_string(offset);
}

// ---- characters -----------------------------------------------------------------------------------------------------
bool IsBlank(uint8_t c) {
	return c == ' ' || (c >= '\t' && c <= '\r');
}
bool IsLineBreak(uint8_t c) {
	return c == '\r' || c == '\n';
}
bool IsTagChar(uint8_t c) {
	return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}
bool IsAlnum(uint8_t c) {
	return IsTagChar(c) || (c >= 'a' && c <= 'z');
}
//! What UNA may use as a separator: any printable ASCII character that is not a letter or digit; a line break is
//! allowed as the terminator of files that put one segment per line without an apostrophe.
bool IsSeparatorChar(uint8_t c) {
	return (c > ' ' && c < 0x7F && !IsAlnum(c)) || IsLineBreak(c);
}

// ---- the service string advice (UNA) --------------------------------------------------------------------------------
//! The six characters after "UNA": component, element, decimal mark, release, repetition (or reserved), terminator.
EdiSeparators SeparatorsFromUna(const uint8_t *s, uint64_t offset) {
	EdiSeparators sep;
	sep.component = static_cast<char>(s[0]);
	sep.element = static_cast<char>(s[1]);
	sep.decimal_mark = static_cast<char>(s[2]);
	sep.release = static_cast<char>(s[3]);
	sep.segment = static_cast<char>(s[5]);
	const uint8_t structural[] = {s[0], s[1], s[3], s[5]};
	for (size_t i = 0; i < 4; i++) {
		bool clash = !IsSeparatorChar(structural[i]);
		for (size_t j = i + 1; j < 4; j++) {
			clash = clash || structural[i] == structural[j];
		}
		if (clash) {
			ThrowSyntax("edi.syntax.separator", At(offset),
			            "the UNA service string advice does not hold four different separator characters");
		}
	}
	// a space in the fifth place is the reserved character of syntax 3 and means "no repetition separator"
	bool free = IsSeparatorChar(s[4]) && s[4] != s[0] && s[4] != s[1] && s[4] != s[3] && s[4] != s[5];
	sep.repetition = free ? static_cast<char>(s[4]) : 0;
	return sep;
}

// ---- reading the bytes ----------------------------------------------------------------------------------------------
struct Tag {
	std::string text;
	uint64_t offset = 0;
	bool valid = false;      // 1-3 uppercase letters or digits
	bool has_body = false;   // the element separator after the tag was consumed
	bool terminated = false; // the segment terminator was consumed
};

class Scanner {
public:
	Scanner(ByteView in, ParseContext &ctx, size_t pos) : in_(in), ctx_(ctx), pos_(pos), next_poll_(pos + kPollBytes) {}

	bool AtEnd() const { return pos_ >= in_.size; }
	size_t pos() const { return pos_; }
	void SetSeparators(const EdiSeparators &sep) { sep_ = sep; }
	const EdiSeparators &separators() const { return sep_; }
	//! Byte offset of the first line break dropped from the segment read last, kNone if there was none.
	uint64_t line_break() const { return line_break_; }

	bool Match(const char *prefix, size_t length) const {
		return pos_ + length <= in_.size && std::equal(prefix, prefix + length, in_.data + pos_);
	}
	const uint8_t *Here() const { return in_.data + pos_; }
	void Skip(size_t n) {
		for (; n > 0; n--) {
			Bump();
		}
	}

	//! Blanks, line breaks and stray terminators between segments are no data (decision 5).
	void SkipBetweenSegments() {
		while (!AtEnd() && (IsBlank(in_.data[pos_]) || in_.data[pos_] == static_cast<uint8_t>(sep_.segment))) {
			Bump();
		}
	}

	//! Reads the tag and the character that ends it: the element separator (a body follows) or the terminator.
	//! An invalid tag is left where it stopped; the caller skips the rest of the segment.
	Tag ScanTag() {
		Tag tag;
		tag.offset = pos_;
		seg_start_ = pos_;
		line_break_ = kNone;
		while (!AtEnd()) {
			uint8_t c = in_.data[pos_];
			if (c == static_cast<uint8_t>(sep_.segment)) {
				Take();
				tag.terminated = true;
				break;
			}
			if (c == static_cast<uint8_t>(sep_.element)) {
				Take();
				tag.has_body = true;
				break;
			}
			if (IsLineBreak(c)) { // a hard wrap inside the tag
				NoteLineBreak();
				Take();
			} else if (IsTagChar(c) && tag.text.size() < 3) {
				tag.text += static_cast<char>(c);
				Take();
			} else {
				return tag; // not a tag character, or a fourth one: valid stays false
			}
		}
		tag.valid = !tag.text.empty();
		return tag;
	}

	//! Reads the elements of one segment up to and including the terminator (or the end of the input) and appends the
	//! values to `m`, charging one node per component and checking every cap before the value is stored.
	void ScanBody(EdiMessage &m, uint32_t segment) {
		size_t element = 0, repetition = 0, component = 0;
		size_t start = m.text.size();
		auto flush = [&]() {
			ctx_.ChargeNodes(1);
			m.values.push_back({segment, static_cast<uint16_t>(element), static_cast<uint16_t>(repetition),
			                    static_cast<uint16_t>(component), static_cast<uint32_t>(start),
			                    static_cast<uint32_t>(m.text.size() - start)});
			start = m.text.size();
		};
		while (!AtEnd()) {
			uint8_t c = in_.data[pos_];
			Take();
			if (c == static_cast<uint8_t>(sep_.segment)) {
				break;
			}
			if (c == static_cast<uint8_t>(sep_.release)) {
				m.text += static_cast<char>(TakeReleased());
			} else if (c == static_cast<uint8_t>(sep_.element)) {
				flush();
				Advance(++element, kMaxElements, "limit.edi_elements", "elements");
				repetition = component = 0;
			} else if (c == static_cast<uint8_t>(sep_.component)) {
				flush();
				Advance(++component, kMaxComponents, "limit.edi_components", "components in one element");
			} else if (sep_.repetition && c == static_cast<uint8_t>(sep_.repetition)) {
				flush();
				Advance(++repetition, kMaxRepetitions, "limit.edi_repetitions", "repetitions of one element");
				component = 0;
			} else if (IsLineBreak(c)) {
				NoteLineBreak(1); // dropped: a hard-wrapped file (decision 5)
			} else {
				m.text += static_cast<char>(c);
			}
		}
		flush();
	}

	//! Skips the rest of a segment (after a bad tag, or while resynchronising) up to the terminator.
	void SkipBody() {
		while (!AtEnd()) {
			uint8_t c = in_.data[pos_];
			Take();
			if (c == static_cast<uint8_t>(sep_.segment)) {
				return;
			}
			if (c == static_cast<uint8_t>(sep_.release)) {
				TakeReleased();
			}
		}
	}

private:
	//! Moves one byte on, polls cancellation every 64 KiB.
	void Bump() {
		pos_++;
		if (pos_ >= next_poll_) {
			ctx_.CheckCancel();
			next_poll_ = pos_ + kPollBytes;
		}
	}
	//! Bump inside a segment: also enforces the segment size cap (the cheapest guard against a terminator that never comes).
	void Take() {
		Bump();
		if (pos_ - seg_start_ > kMaxSegmentBytes) {
			ThrowLimit("limit.edi_segment", "a segment is longer than " + std::to_string(kMaxSegmentBytes) +
			                                    " bytes without a terminator (" + At(seg_start_) + ")");
		}
	}
	//! The character after a release character; a release at the very end has nothing to release.
	uint8_t TakeReleased() {
		if (AtEnd()) {
			ThrowSyntax("edi.syntax.release", At(pos_), "the input ends with a release character");
		}
		uint8_t c = in_.data[pos_];
		Take();
		return c;
	}
	void Advance(size_t index, size_t cap, const char *rule, const char *what) {
		if (index >= cap) {
			ThrowLimit(rule, "a segment has more than " + std::to_string(cap) + " " + what + " (" + At(seg_start_) + ")");
		}
	}
	//! `behind`: the line break byte was already consumed.
	void NoteLineBreak(size_t behind = 0) {
		if (line_break_ == kNone) {
			line_break_ = pos_ - behind;
		}
	}

	ByteView in_;
	ParseContext &ctx_;
	size_t pos_;
	size_t next_poll_;
	size_t seg_start_ = 0;
	uint64_t line_break_ = kNone;
	EdiSeparators sep_;
};

// ---- the tokeniser: envelope and message structure ------------------------------------------------------------------
struct OpenInterchange {
	EdiInterchange ic;
	uint64_t begin = 0;                  // first byte of the interchange (its UNA or first segment)
	bool una = false;                    // a UNA gave the separators
	bool message_open = false;           // messages.back() has no UNT yet
	size_t group = kNone;                // segment index (envelope_segments) of the UNG that is open
	std::vector<uint64_t> message_group; // per message: segment index of its UNG, kNone outside groups
};

struct PendingUna {
	EdiSeparators sep;
	uint64_t offset;
	std::string raw; // the six characters
};

bool IsEnvelopeResync(const std::string &tag) {
	return tag == "UNH" || tag == "UNB" || tag == "UNZ" || tag == "UNG" || tag == "UNE";
}

size_t FindSegment(const EdiMessage &m, const char *tag) {
	for (size_t i = 0; i < m.SegmentCount(); i++) {
		if (m.Seg(i).tag() == tag) {
			return i;
		}
	}
	return m.SegmentCount();
}

void FailMessage(EdiMessage &m, const char *rule, const std::string &message) {
	if (!m.failed) {
		m.failed = true;
		m.error = MakeDiag(Severity::Error, rule, "", message);
	}
}

// ---- stage 2: decoding and reading the envelope ---------------------------------------------------------------------
//! "20060515" or "060515" -> "2006-05-15"; two-digit years pivot at 70 (00-69 -> 20xx); "" if it is no date.
std::string IsoDate(std::string_view s) {
	if ((s.size() != 6 && s.size() != 8) || !std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; })) {
		return "";
	}
	std::string year;
	if (s.size() == 6) {
		year = (std::stoi(std::string(s.substr(0, 2))) < 70 ? "20" : "19") + std::string(s.substr(0, 2));
		s.remove_prefix(2);
	} else {
		year = std::string(s.substr(0, 4));
		s.remove_prefix(4);
	}
	int month = std::stoi(std::string(s.substr(0, 2))), day = std::stoi(std::string(s.substr(2, 2)));
	if (month < 1 || month > 12 || day < 1 || day > 31) {
		return "";
	}
	return year + "-" + std::string(s.substr(0, 2)) + "-" + std::string(s.substr(2, 2));
}

//! "1434" or "143412" -> "14:34"; "" if it is no time.
std::string IsoTime(std::string_view s) {
	if ((s.size() != 4 && s.size() != 6) || !std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; })) {
		return "";
	}
	if (std::stoi(std::string(s.substr(0, 2))) > 23 || std::stoi(std::string(s.substr(2, 2))) > 59) {
		return "";
	}
	return std::string(s.substr(0, 2)) + ":" + std::string(s.substr(2, 2));
}

bool ParseCount(std::string_view s, uint64_t &out) {
	if (s.empty() || s.size() > 18 || !std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; })) {
		return false;
	}
	out = std::stoull(std::string(s));
	return true;
}

//! Re-encodes every stored string of `m` with `convert`, which appends the UTF-8 form of its input to its output.
//! Tags and values are stored in the order they were read, so one pass over them rebuilds the text buffer.
void Recode(EdiMessage &m, const std::function<void(std::string_view, std::string &)> &convert) {
	std::string out;
	out.reserve(m.text.size() + m.text.size() / 8);
	auto move_span = [&](uint32_t &start, uint32_t &length) {
		size_t begin = out.size();
		convert(std::string_view(m.text).substr(start, length), out);
		start = static_cast<uint32_t>(begin);
		length = static_cast<uint32_t>(out.size() - begin);
	};
	for (auto &s : m.segments) {
		move_span(s.tag_start, s.tag_length);
		for (uint32_t i = 0; i < s.value_count; i++) {
			move_span(m.values[s.first_value + i].start, m.values[s.first_value + i].length);
		}
	}
	m.text = std::move(out);
}

void RecodeInterchange(EdiInterchange &ic, const std::function<void(std::string_view, std::string &)> &convert) {
	Recode(ic.envelope_segments, convert);
	for (auto &m : ic.messages) {
		Recode(m, convert);
	}
}

void Latin1ToUtf8(std::string_view in, std::string &out) {
	for (char ch : in) {
		auto c = static_cast<uint8_t>(ch);
		if (c < 0x80) {
			out += ch;
		} else {
			out += static_cast<char>(0xC0 | (c >> 6));
			out += static_cast<char>(0x80 | (c & 0x3F));
		}
	}
}

void RepairUtf8(std::string_view in, std::string &out) {
	out += ToValidUtf8(std::string(in));
}

uint64_t FirstNonAscii(const uint8_t *p, size_t n) {
	for (size_t i = 0; i < n; i++) {
		if (p[i] >= 0x80) {
			return i;
		}
	}
	return kNone;
}

bool IsUtf8Set(const std::string &set) {
	return set == "UNOW" || set == "UNOY";
}

//! The other ISO 8859 parts (UNOD..UNOK): tables not built in, read as 8859-1.
bool IsOtherSingleByteSet(const std::string &set) {
	return set.size() == 4 && set.compare(0, 3, "UNO") == 0 && set[3] >= 'D' && set[3] <= 'K';
}

bool IsKnownSet(const std::string &set) {
	return set.empty() || IsUtf8Set(set) || IsOtherSingleByteSet(set) || set == "UNOA" || set == "UNOB" || set == "UNOC";
}

//! Decision 4: tokenising worked on bytes; now the text gets its encoding. Valid UTF-8 wins over the declared set (with
//! one warning per interchange), otherwise the declared single-byte set is decoded.
void DecodeText(OpenInterchange &o, ByteView in, uint64_t end, const ParseContext &ctx) {
	EdiInterchange &ic = o.ic;
	const uint8_t *p = in.data + o.begin;
	size_t n = static_cast<size_t>(end - o.begin);
	uint64_t high = FirstNonAscii(p, n);
	if (high == kNone) {
		return;
	}
	const std::string &set = ic.envelope.charset;
	uint64_t first_bad = 0;
	bool valid_utf8 = CountInvalidUtf8(p, n, first_bad, &ctx) == 0;
	if (valid_utf8) {
		if (!IsUtf8Set(set) && !set.empty()) {
			WarnOnce(ic.warnings, "edi.syntax.charset_mismatch", "UNB",
			         "UNB 0001 says " + set + " but the file is UTF-8 (first non-ASCII byte at offset " +
			             std::to_string(o.begin + high) + "); read as UTF-8");
		}
		return;
	}
	if (IsUtf8Set(set)) {
		WarnOnce(ic.warnings, "edi.syntax.charset_mismatch", "UNB",
		         "UNB 0001 says " + set + " but the bytes are not valid UTF-8 (first invalid byte at offset " +
		             std::to_string(o.begin + first_bad) + "); invalid sequences were replaced by U+FFFD");
		RecodeInterchange(ic, RepairUtf8);
		return;
	}
	if (IsOtherSingleByteSet(set)) {
		WarnOnce(ic.warnings, "edi.syntax.charset", "UNB",
		         "UNB 0001 says " + set + ", whose table is not built in; read as ISO 8859-1");
	}
	RecodeInterchange(ic, Latin1ToUtf8);
}

//! UNB: S001 (0001 charset, 0002 syntax version), S002 sender, S003 receiver, S004 date and time, 0020 reference,
//! 0035 test indicator (element index 10).
void ReadEnvelope(EdiInterchange &ic) {
	size_t i = FindSegment(ic.envelope_segments, "UNB");
	if (i == ic.envelope_segments.SegmentCount()) {
		return;
	}
	auto unb = ic.envelope_segments.Seg(i);
	auto &e = ic.envelope;
	e.charset = std::string(unb.Get(0, 0));
	e.syntax_version = std::string(unb.Get(0, 1));
	e.sender = std::string(unb.Get(1, 0));
	e.sender_qualifier = std::string(unb.Get(1, 1));
	e.receiver = std::string(unb.Get(2, 0));
	e.receiver_qualifier = std::string(unb.Get(2, 1));
	e.prepared_date = IsoDate(unb.Get(3, 0));
	e.prepared_time = IsoTime(unb.Get(3, 1));
	e.control_reference = std::string(unb.Get(4));
	e.test = unb.Get(10) == "1";
}

//! UNH: 0062 reference, S009 (0065 type, 0052 + 0054 version, 0057 association assigned code).
void ReadHeader(EdiMessage &m) {
	if (m.SegmentCount() == 0 || m.Seg(0).tag() != "UNH") {
		return;
	}
	auto unh = m.Seg(0);
	m.reference = std::string(unh.Get(0));
	m.type = std::string(unh.Get(1, 0));
	m.version = std::string(unh.Get(1, 1)) + std::string(unh.Get(1, 2));
	m.association = std::string(unh.Get(1, 4));
}

//! UNT count (inclusive UNH..UNT) and reference against the message (decision 5): warnings, the message is delivered.
void CheckMessageTrailer(EdiMessage &m) {
	if (m.failed || m.SegmentCount() < 2 || m.Seg(m.SegmentCount() - 1).tag() != "UNT") {
		return;
	}
	auto unt = m.Seg(m.SegmentCount() - 1);
	uint64_t said = 0;
	bool numeric = ParseCount(unt.Get(0), said);
	if (!numeric || said != m.SegmentCount()) {
		std::string msg = "UNT says " + (numeric ? std::to_string(said) : "'" + std::string(unt.Get(0)) + "'") +
		                  " segments, the message has " + std::to_string(m.SegmentCount()) + " (UNH to UNT inclusive)";
		if (m.text.find("\xE2\x80\x99") != std::string::npos) {
			msg += "; a \xE2\x80\x99 (U+2019) may be meant as segment terminator";
		}
		WarnOnce(m.warnings, "edi.syntax.count", "UNT", msg);
	}
	if (unt.Get(1) != m.reference) {
		WarnOnce(m.warnings, "edi.syntax.reference", "UNT", "UNT 0062 does not repeat the UNH message reference");
	}
}

//! UNG says the type (0038) and version (S008 0052 + 0054); UNH wins when they differ (decision 5).
void CheckGroup(const EdiMessage &envelope, uint64_t group, EdiMessage &m) {
	if (group == kNone) {
		return;
	}
	auto ung = envelope.Seg(static_cast<size_t>(group));
	std::string version = std::string(ung.Get(6, 0)) + std::string(ung.Get(6, 1));
	bool type_differs = ung.Has(0) && ung.Get(0) != m.type;
	bool version_differs = !version.empty() && version != m.version;
	if (type_differs || version_differs) {
		WarnOnce(m.warnings, "edi.syntax.group", "UNG",
		         "UNG announces " + std::string(ung.Get(0)) + " " + version + ", UNH says " + m.type + " " + m.version +
		             "; UNH is used");
	}
}

//! UNZ: count of groups (UNG used) or messages, and the UNB control reference.
void CheckInterchangeTrailer(EdiInterchange &ic) {
	size_t i = FindSegment(ic.envelope_segments, "UNZ");
	if (i == ic.envelope_segments.SegmentCount()) {
		return;
	}
	auto unz = ic.envelope_segments.Seg(i);
	uint64_t groups = 0;
	for (size_t k = 0; k < ic.envelope_segments.SegmentCount(); k++) {
		groups += ic.envelope_segments.Seg(k).tag() == "UNG";
	}
	uint64_t expected = groups ? groups : ic.messages.size(), said = 0;
	if (!ParseCount(unz.Get(0), said) || said != expected) {
		WarnOnce(ic.warnings, "edi.syntax.count", "UNZ",
		         "UNZ says " + std::string(unz.Get(0)) + " " + (groups ? "groups" : "messages") + ", the interchange has " +
		             std::to_string(expected));
	}
	if (ic.envelope.present && unz.Get(1) != ic.envelope.control_reference) {
		WarnOnce(ic.warnings, "edi.syntax.reference", "UNZ", "UNZ 0020 does not repeat the UNB interchange control reference");
	}
}

// ---- the tokeniser --------------------------------------------------------------------------------------------------
class EdifactTokeniser {
public:
	EdifactTokeniser(ByteView in, ParseContext &ctx, size_t start) : in_(in), ctx_(ctx), scan_(in, ctx, start) {}

	std::vector<EdiInterchange> Run() {
		for (;;) {
			scan_.SkipBetweenSegments();
			if (scan_.AtEnd()) {
				break;
			}
			ReadSegment();
		}
		CloseAtEnd();
		if (out_.empty()) {
			ThrowSyntax("edi.syntax.start", At(scan_.pos()), "the input holds no UNB or UNH segment");
		}
		return std::move(out_);
	}

private:
	void ReadSegment() {
		if (!cur_ && scan_.Match("UNA", 3)) {
			ReadUna();
			return;
		}
		Tag tag = scan_.ScanTag();
		if (!tag.valid) {
			OnBadTag(tag);
			return;
		}
		if (skipping_ && !IsEnvelopeResync(tag.text)) {
			SkipRest(tag); // inside a failed message: up to the next UNH, UNZ, ... (decision 6)
			return;
		}
		skipping_ = false;
		if (tag.text == "UNB") {
			OnUnb(tag);
		} else if (tag.text == "UNH") {
			OnUnh(tag);
		} else if (tag.text == "UNZ") {
			OnUnz(tag);
		} else if (tag.text == "UNG" || tag.text == "UNE") {
			OnGroup(tag);
		} else {
			OnDataSegment(tag);
		}
	}

	// -- UNA
	void ReadUna() {
		uint64_t offset = scan_.pos();
		if (!scan_.Match("UNA", 3) || offset + 9 > in_.size) {
			ThrowSyntax("edi.syntax.separator", At(offset), "the UNA service string advice is cut off (needs six characters)");
		}
		PendingUna una;
		una.offset = offset;
		una.raw.assign(reinterpret_cast<const char *>(in_.data) + offset + 3, 6);
		una.sep = SeparatorsFromUna(in_.data + offset + 3, offset);
		scan_.Skip(9);
		scan_.SetSeparators(una.sep);
		pending_una_ = std::move(una);
	}

	// -- interchange lifecycle
	void StartInterchange(uint64_t first_offset, bool with_envelope) {
		cur_.emplace();
		OpenInterchange &o = *cur_;
		o.begin = first_offset;
		o.ic.syntax = EdiSyntax::Edifact;
		o.ic.envelope.present = with_envelope;
		o.ic.separators = scan_.separators();
		if (pending_una_) {
			o.begin = pending_una_->offset;
			o.una = true;
			AppendUna(o.ic.envelope_segments, *pending_una_);
			pending_una_.reset();
		}
		if (!with_envelope) {
			WarnOnce(o.ic.warnings, "edi.syntax.no_envelope", "UNH",
			         "the file has no UNB; read from the first UNH with the default separators");
		}
	}

	//! UNA is stored as a segment of its own so that envelope_segments keeps the file order (decision 9).
	static void AppendUna(EdiMessage &envelope, const PendingUna &una) {
		EdiMessage::Segment s;
		s.tag_start = static_cast<uint32_t>(envelope.text.size());
		s.tag_length = 3;
		envelope.text += "UNA";
		s.first_value = static_cast<uint32_t>(envelope.values.size());
		s.value_count = 1;
		s.offset = una.offset;
		envelope.values.push_back({static_cast<uint32_t>(envelope.segments.size()), 0, 0, 0,
		                           static_cast<uint32_t>(envelope.text.size()), 6});
		envelope.text += una.raw;
		envelope.segments.push_back(s);
	}

	void FinishCurrent(uint64_t end) {
		OpenInterchange o = std::move(*cur_);
		cur_.reset();
		skipping_ = false;
		scan_.SetSeparators(EdiSeparators());
		ReadEnvelopeAndDecode(o, end);
		for (size_t i = 0; i < o.ic.messages.size(); i++) {
			EdiMessage &m = o.ic.messages[i];
			ReadHeader(m);
			CheckGroup(o.ic.envelope_segments, o.message_group[i], m);
			CheckMessageTrailer(m);
		}
		CheckInterchangeTrailer(o.ic);
		out_.push_back(std::move(o.ic));
	}

	void ReadEnvelopeAndDecode(OpenInterchange &o, uint64_t end) {
		ReadEnvelope(o.ic); // the charset name is ASCII: readable before the text is decoded
		DecodeText(o, in_, end, ctx_);
		ReadEnvelope(o.ic); // again, now that sender and receiver are decoded
	}

	//! The end of the input, or a new UNB, while an interchange is open: it ends here.
	void CloseOpen(uint64_t end, const char *why) {
		OpenInterchange &o = *cur_;
		if (o.message_open) {
			FailMessage(o.ic.messages.back(), "edi.syntax.truncated", std::string("the message has no UNT: ") + why);
		}
		if (o.ic.envelope.present) {
			WarnOnce(o.ic.warnings, "edi.syntax.truncated", "UNZ", std::string("the interchange has no UNZ: ") + why);
		}
		FinishCurrent(end);
	}

	void CloseAtEnd() {
		if (cur_) {
			CloseOpen(scan_.pos(), "the input ends");
		}
	}

	// -- segments
	void OnUnb(const Tag &tag) {
		if (cur_) {
			CloseOpen(tag.offset, "a new UNB follows");
		}
		StartInterchange(tag.offset, true);
		OpenInterchange &o = *cur_;
		AppendSegment(o.ic.envelope_segments, o.ic.warnings, tag);
		UseUnbSettings(o);
	}

	//! UNB 0001 is checked at once (UNOX is a file error); UNB 0002 = 4 turns '*' into the repetition separator
	//! when no UNA said otherwise (decision 5, task item 1).
	void UseUnbSettings(OpenInterchange &o) {
		auto unb = o.ic.envelope_segments.Seg(o.ic.envelope_segments.SegmentCount() - 1);
		std::string set(unb.Get(0, 0));
		if (set == "UNOX") {
			ThrowSyntax("edi.syntax.charset", At(unb.offset()),
			            "UNB 0001 says UNOX (ISO 2022): not an ASCII superset, so the file cannot be tokenised");
		}
		if (!IsKnownSet(set)) {
			WarnOnce(o.ic.warnings, "edi.syntax.charset", "UNB", "UNB 0001 says " + set + ", which is not known; read like UNOC");
		}
		if (!o.una && unb.Get(0, 1) == "4") {
			EdiSeparators sep = scan_.separators();
			sep.repetition = '*';
			scan_.SetSeparators(sep);
			o.ic.separators = sep;
		}
	}

	void OnUnh(const Tag &tag) {
		if (!cur_) {
			StartInterchange(tag.offset, false);
		}
		OpenInterchange &o = *cur_;
		if (o.message_open) {
			FailMessage(o.ic.messages.back(), "edi.syntax.truncated", "the message has no UNT: the next UNH follows");
		}
		o.ic.messages.emplace_back();
		o.message_group.push_back(o.group);
		o.message_open = true;
		EdiMessage &m = o.ic.messages.back();
		m.offset = tag.offset;
		AppendSegment(m, m.warnings, tag);
	}

	void OnUnz(const Tag &tag) {
		if (!cur_) {
			Orphan(tag);
			return;
		}
		OpenInterchange &o = *cur_;
		if (o.message_open) {
			FailMessage(o.ic.messages.back(), "edi.syntax.truncated", "the message has no UNT: UNZ follows");
			o.message_open = false;
		}
		AppendSegment(o.ic.envelope_segments, o.ic.warnings, tag);
		FinishCurrent(scan_.pos());
	}

	void OnGroup(const Tag &tag) {
		if (!cur_) {
			Orphan(tag);
			return;
		}
		OpenInterchange &o = *cur_;
		if (o.message_open) {
			FailMessage(o.ic.messages.back(), "edi.syntax.truncated", "the message has no UNT: " + tag.text + " follows");
			o.message_open = false;
		}
		AppendSegment(o.ic.envelope_segments, o.ic.warnings, tag);
		o.group = tag.text == "UNG" ? o.ic.envelope_segments.SegmentCount() - 1 : kNone;
	}

	void OnDataSegment(const Tag &tag) {
		if (!cur_ || !cur_->message_open) {
			Orphan(tag);
			return;
		}
		EdiMessage &m = cur_->ic.messages.back();
		AppendSegment(m, m.warnings, tag);
		if (tag.text == "UNT") {
			cur_->message_open = false;
		}
	}

	//! A segment outside any message (between UNB and UNH, after UNT): kept with the envelope, with a warning.
	void Orphan(const Tag &tag) {
		if (cur_) {
			AppendSegment(cur_->ic.envelope_segments, cur_->ic.warnings, tag);
			WarnOnce(cur_->ic.warnings, "edi.syntax.structure", tag.text,
			         "segment " + tag.text + " is outside a message (" + At(tag.offset) + ")");
			return;
		}
		SkipRest(tag);
		if (out_.empty()) {
			ThrowSyntax("edi.syntax.start", At(tag.offset), "the input does not start with UNA, UNB or UNH");
		}
		WarnOnce(out_.back().warnings, "edi.syntax.structure", tag.text,
		         "segment " + tag.text + " after the end of the interchange was ignored (" + At(tag.offset) + ")");
	}

	void OnBadTag(const Tag &tag) {
		SkipRest(tag);
		if (skipping_) {
			return;
		}
		std::string message = "a segment tag is not 1-3 uppercase letters or digits (" + At(tag.offset) + ")";
		if (cur_ && cur_->message_open) {
			FailMessage(cur_->ic.messages.back(), "edi.syntax.tag", message);
			cur_->message_open = false;
			skipping_ = true;
		} else if (cur_) {
			WarnOnce(cur_->ic.warnings, "edi.syntax.tag", "", message);
		} else if (out_.empty()) {
			ThrowSyntax("edi.syntax.start", At(tag.offset), "the input does not start with UNA, UNB or UNH");
		} else {
			WarnOnce(out_.back().warnings, "edi.syntax.tag", "", message);
		}
	}

	void SkipRest(const Tag &tag) {
		if (!tag.terminated) {
			scan_.SkipBody();
		}
	}

	//! Reads the body of `tag` into `to`: one Segment record, values in (element, repetition, component) order, which
	//! is the order the accessors binary-search. A hard wrap inside the segment is reported once per target.
	void AppendSegment(EdiMessage &to, std::vector<Diagnostic> &warnings, const Tag &tag) {
		EdiMessage::Segment s;
		s.tag_start = static_cast<uint32_t>(to.text.size());
		s.tag_length = static_cast<uint32_t>(tag.text.size());
		s.first_value = static_cast<uint32_t>(to.values.size());
		s.value_count = 0;
		s.offset = tag.offset;
		to.text += tag.text;
		to.segments.push_back(s);
		auto index = static_cast<uint32_t>(to.segments.size() - 1);
		if (tag.has_body) {
			scan_.ScanBody(to, index);
		}
		to.segments[index].value_count = static_cast<uint32_t>(to.values.size() - s.first_value);
		if (to.segments[index].value_count == 0) {
			ctx_.ChargeNodes(1); // a bare "XXX'" holds no component but still costs memory
		}
		if (scan_.line_break() != kNone) {
			WarnOnce(warnings, "edi.syntax.line_breaks", tag.text,
			         "line breaks inside segments were dropped (first at " + At(scan_.line_break()) + ")");
		}
	}

	ByteView in_;
	ParseContext &ctx_;
	Scanner scan_;
	std::optional<PendingUna> pending_una_;
	std::optional<OpenInterchange> cur_;
	bool skipping_ = false; // inside a failed message: segments are skipped until the next UNH/UNZ/...
	std::vector<EdiInterchange> out_;
};

//! Offset after an optional UTF-8 BOM (the bytes stay in the input: offsets count them) and ASCII whitespace.
size_t SkipBomAndBlanks(ByteView bytes) {
	size_t i = 0;
	if (bytes.size >= 3 && bytes.data[0] == 0xEF && bytes.data[1] == 0xBB && bytes.data[2] == 0xBF) {
		i = 3;
	}
	while (i < bytes.size && IsBlank(bytes.data[i])) {
		i++;
	}
	return i;
}

} // namespace

bool LooksLikeEdifact(ByteView bytes) {
	size_t i = SkipBomAndBlanks(bytes);
	if (i + 4 > bytes.size) {
		return false;
	}
	const uint8_t *p = bytes.data + i;
	bool una = std::equal(p, p + 3, reinterpret_cast<const uint8_t *>("UNA")) && i + 9 <= bytes.size;
	bool segment = (std::equal(p, p + 3, reinterpret_cast<const uint8_t *>("UNB")) ||
	                std::equal(p, p + 3, reinterpret_cast<const uint8_t *>("UNH"))) && p[3] == '+';
	return una || segment;
}

std::vector<EdiInterchange> ParseEdifact(ByteView bytes, ParseContext &ctx) {
	ctx.CheckInput(bytes.size);
	if (bytes.size >= 0xFFFFFFFFull) {
		ThrowLimit("limit.input_bytes", "an EDIFACT file of 4 GiB or more cannot be addressed by the segment model");
	}
	size_t start = SkipBomAndBlanks(bytes);
	if (start + 3 <= bytes.size && std::equal(bytes.data + start, bytes.data + start + 3, reinterpret_cast<const uint8_t *>("UNA")) &&
	    start + 9 > bytes.size) {
		ThrowSyntax("edi.syntax.separator", At(start), "the UNA service string advice is cut off (needs six characters)");
	}
	if (!LooksLikeEdifact(bytes)) {
		ThrowSyntax("edi.syntax.start", At(start), "the input does not start with UNA, UNB or UNH");
	}
	return EdifactTokeniser(bytes, ctx, start).Run();
}

} // namespace edi
