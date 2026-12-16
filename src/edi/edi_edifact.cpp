// The EDIFACT tokeniser (ADR 0006, decisions 1-6 and 9): bytes -> interchanges of flat segments.
//
// Two stages. The tokeniser walks the bytes once, splits them into segments, elements, repetitions and components and
// builds the envelope and message structure (UNB/UNG/UNH..UNT/UNE/UNZ). Everything that needs the whole interchange
// comes afterwards in Finish*: decoding the character set (one decision per interchange), reading the UNB/UNH fields
// and checking the UNT/UNZ counts and references. Separators, release characters and the character set never leave
// this file (decision 1); text is only decoded, never rewritten (decision 3).
#include "edi_tokenise.hpp"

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
using tok::WarnOnce;

Diagnostic MakeDiag(Severity severity, const char *rule, std::string location, std::string message) {
	return tok::SyntaxDiag(severity, rule, std::move(location), std::move(message));
}

[[noreturn]] void ThrowSyntax(const char *rule, std::string location, std::string message) {
	throw EdiError(MakeDiag(Severity::Error, rule, std::move(location), std::move(message)));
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
	if (!tok::IsUnaServiceString(s)) {
		ThrowSyntax("edi.syntax.separator", At(offset),
		            "the UNA service string advice does not hold four different separator characters");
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
	//! False while a failed message is skipped: nothing is stored then, so the 1 MiB segment cap is not needed (the
	//! skip is one pass over the bytes and allocates nothing) and a hostile segment cannot end the file.
	void SetCapped(bool capped) { capped_ = capped; }
	//! True between the first byte of a tag and its terminator: a throw there left the scanner inside a segment.
	bool in_segment() const { return in_segment_; }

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
		in_segment_ = true;
		while (!AtEnd()) {
			uint8_t c = in_.data[pos_];
			if (c == static_cast<uint8_t>(sep_.segment)) {
				in_segment_ = false;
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
		auto flush = [&]() { tok::PushValue(ctx_, m, segment, element, repetition, component, start); };
		const uint64_t at = seg_start_;
		while (!AtEnd()) {
			uint8_t c = in_.data[pos_];
			if (c == static_cast<uint8_t>(sep_.segment)) {
				in_segment_ = false;
			}
			Take();
			if (c == static_cast<uint8_t>(sep_.segment)) {
				break;
			}
			if (c == static_cast<uint8_t>(sep_.release)) {
				m.text += static_cast<char>(TakeReleased());
			} else if (c == static_cast<uint8_t>(sep_.element)) {
				flush();
				tok::CheckCap(++element, kMaxElements, "limit.edi_elements", "elements", at);
				repetition = component = 0;
			} else if (c == static_cast<uint8_t>(sep_.component)) {
				flush();
				tok::CheckCap(++component, kMaxComponents, "limit.edi_components", "components in one element", at);
			} else if (sep_.repetition && c == static_cast<uint8_t>(sep_.repetition)) {
				flush();
				tok::CheckCap(++repetition, kMaxRepetitions, "limit.edi_repetitions", "repetitions of one element", at);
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
			if (c == static_cast<uint8_t>(sep_.segment)) {
				in_segment_ = false;
			}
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
		if (capped_ && pos_ - seg_start_ > kMaxSegmentBytes) {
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
	bool capped_ = true;
	bool in_segment_ = false;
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
	tok::FailMessage(m, MakeDiag(Severity::Error, rule, "", message));
}

// ---- stage 2: decoding and reading the envelope ---------------------------------------------------------------------
void RecodeInterchange(EdiInterchange &ic, tok::ConvertFn convert, ParseContext &ctx) {
	tok::RecodeMessage(ic.envelope_segments, convert, ctx);
	for (auto &m : ic.messages) {
		tok::RecodeMessage(m, convert, ctx);
	}
}

void AppendRepairedUtf8(std::string_view in, std::string &out) {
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
void DecodeText(OpenInterchange &o, ByteView in, uint64_t end, ParseContext &ctx) {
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
			// Info: real files nearly always do this and the reader can do nothing about it
			WarnOnce(ic.warnings, "edi.syntax.charset_mismatch", "UNB",
			         "UNB 0001 says " + set + " but the file is UTF-8 (first non-ASCII byte at offset " +
			             std::to_string(o.begin + high) + "); read as UTF-8",
			         Severity::Info);
		}
		return;
	}
	if (IsUtf8Set(set)) {
		WarnOnce(ic.warnings, "edi.syntax.charset_mismatch", "UNB",
		         "UNB 0001 says " + set + " but the bytes are not valid UTF-8 (first invalid byte at offset " +
		             std::to_string(o.begin + first_bad) + "); invalid sequences were replaced by U+FFFD");
		RecodeInterchange(ic, AppendRepairedUtf8, ctx);
		return;
	}
	if (IsOtherSingleByteSet(set)) {
		WarnOnce(ic.warnings, "edi.syntax.charset", "UNB",
		         "UNB 0001 says " + set + ", whose table is not built in; read as ISO 8859-1");
	}
	RecodeInterchange(ic, tok::AppendLatin1, ctx);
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
	e.prepared_date = tok::IsoDate(unb.Get(3, 0));
	e.prepared_time = tok::IsoTime(unb.Get(3, 1), true);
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
	bool numeric = tok::ParseCount(unt.Get(0), 18, said);
	if (!tok::CountMatches(unt.Get(0), m.SegmentCount(), 18)) {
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
	uint64_t expected = groups ? groups : ic.messages.size();
	if (!tok::CountMatches(unz.Get(0), expected, 18)) {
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
	EdifactTokeniser(ByteView in, ParseContext &ctx, size_t start, bool mixed)
	    : in_(in), ctx_(ctx), scan_(in, ctx, start), mixed_(mixed) {}

	//! Where reading stopped: the end of the input, or (mixed) the ISA of an X12 interchange.
	size_t end() const { return end_; }

	std::vector<EdiInterchange> Run() {
		end_ = in_.size;
		for (;;) {
			scan_.SkipBetweenSegments();
			if (scan_.AtEnd()) {
				break;
			}
			if (mixed_ && (cur_ || !out_.empty()) && tok::LooksLikeIsaAt(in_, scan_.pos())) {
				end_ = scan_.pos(); // an X12 interchange follows: it is not a segment of this one
				if (cur_) {
					CloseOpen(end_, "an ISA follows");
				}
				return std::move(out_);
			}
			scan_.SetCapped(!skipping_);
			try {
				ReadSegment();
			} catch (EdiError &e) {
				if (!OnMessageLimit(e.diag)) {
					throw;
				}
			}
		}
		CloseAtEnd();
		if (out_.empty()) {
			ThrowSyntax("edi.syntax.start", At(scan_.pos()), "the input holds no UNB or UNH segment");
		}
		return std::move(out_);
	}

private:
	//! ADR 0006 decision 6: a limit hit inside UNH..UNT fails that message and the tokeniser resynchronises at the next
	//! UNH (the segment is skipped without a cap: one pass, nothing stored). In the envelope or between messages it is a
	//! file error, as are the file-wide budget and cancellation.
	bool OnMessageLimit(const Diagnostic &d) {
		if (!tok::IsMessageLimit(d.rule) || !cur_ || !cur_->message_open) {
			return false;
		}
		tok::FailMessage(cur_->ic.messages.back(), d);
		cur_->message_open = false;
		skipping_ = true;
		scan_.SetCapped(false);
		if (scan_.in_segment()) {
			scan_.SkipBody();
		}
		return true;
	}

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
		scan_.SetCapped(true); // the resync boundary is stored, so it is capped like every other segment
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
			tok::WarnOncePerLocation(cur_->ic.warnings, "edi.syntax.structure", tag.text,
			         "segment " + tag.text + " is outside a message (" + At(tag.offset) + ")");
			return;
		}
		SkipRest(tag);
		if (out_.empty()) {
			ThrowSyntax("edi.syntax.start", At(tag.offset), "the input does not start with UNA, UNB or UNH");
		}
		tok::WarnOncePerLocation(out_.back().warnings, "edi.syntax.structure", tag.text,
		         "segment " + tag.text + " after the end of the interchange was ignored (" + At(tag.offset) + ")");
	}

	void OnBadTag(const Tag &tag) {
		if (skipping_) {
			SkipRest(tag);
			return;
		}
		std::string message = "a segment tag is not 1-3 uppercase letters or digits (" + At(tag.offset) + ")";
		if (cur_ && cur_->message_open) {
			FailMessage(cur_->ic.messages.back(), "edi.syntax.tag", message);
			cur_->message_open = false;
			skipping_ = true;
			scan_.SetCapped(false); // the failed message's rest is skipped, not stored
			SkipRest(tag);
			return;
		}
		SkipRest(tag);
		if (cur_) {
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
		auto mark = tok::MarkSegment(to);
		auto index = tok::BeginSegment(to, tag.text, tag.offset);
		if (tag.has_body) {
			try {
				scan_.ScanBody(to, index);
			} catch (EdiError &) {
				tok::Rollback(to, mark); // a limit: the half-read segment must not stay in a message that fails
				throw;
			}
		}
		tok::EndSegment(ctx_, to, index);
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
	bool mixed_ = false;
	size_t end_ = 0;
	bool skipping_ = false; // inside a failed message: segments are skipped until the next UNH/UNZ/...
	std::vector<EdiInterchange> out_;
};

//! Offset after an optional UTF-8 BOM (only at the start of the file; the bytes stay in the input: offsets count them)
//! and ASCII whitespace.
size_t SkipBomAndBlanks(ByteView bytes, size_t from) {
	size_t i = from;
	if (from == 0 && bytes.size >= 3 && bytes.data[0] == 0xEF && bytes.data[1] == 0xBB && bytes.data[2] == 0xBF) {
		i = 3;
	}
	while (i < bytes.size && IsBlank(bytes.data[i])) {
		i++;
	}
	return i;
}

bool StartsWithUna(ByteView bytes, size_t i) {
	return i + 3 <= bytes.size && std::equal(bytes.data + i, bytes.data + i + 3, reinterpret_cast<const uint8_t *>("UNA"));
}

} // namespace

bool LooksLikeEdifact(ByteView bytes) {
	size_t i = SkipBomAndBlanks(bytes, 0);
	if (i + 4 > bytes.size) {
		return false;
	}
	const uint8_t *p = bytes.data + i;
	if (StartsWithUna(bytes, i)) {
		// prose like "UNAVAILABLE ..." or "UNA is ..." has no service string behind it
		return i + 9 <= bytes.size && tok::IsUnaServiceString(p + 3);
	}
	// UNB / UNH and a separator: not "UNBELIEVABLE", not "UNHAPPY"
	bool segment = std::equal(p, p + 3, reinterpret_cast<const uint8_t *>("UNB")) ||
	               std::equal(p, p + 3, reinterpret_cast<const uint8_t *>("UNH"));
	return segment && p[3] > ' ' && p[3] < 0x7F && !IsAlnum(p[3]);
}

std::vector<EdiInterchange> ParseEdifactAt(ByteView bytes, ParseContext &ctx, size_t start, bool mixed, size_t &end) {
	ctx.CheckInput(bytes.size);
	if (bytes.size >= 0xFFFFFFFFull) {
		ThrowLimit("limit.input_bytes", "an EDIFACT file of 4 GiB or more cannot be addressed by the segment model");
	}
	size_t from = SkipBomAndBlanks(bytes, start);
	// a UNA is read by the UNA parser, which says what is wrong with its service string (separator, not start)
	if (StartsWithUna(bytes, from) && from + 9 > bytes.size) {
		ThrowSyntax("edi.syntax.separator", At(from), "the UNA service string advice is cut off (needs six characters)");
	}
	if (!StartsWithUna(bytes, from) && !LooksLikeEdifact(ByteView(bytes.data + from, bytes.size - from))) {
		ThrowSyntax("edi.syntax.start", At(from), "the input does not start with UNA, UNB or UNH");
	}
	EdifactTokeniser tokeniser(bytes, ctx, from, mixed);
	auto out = tokeniser.Run();
	end = tokeniser.end();
	return out;
}

std::vector<EdiInterchange> ParseEdifact(ByteView bytes, ParseContext &ctx) {
	size_t end = 0;
	return ParseEdifactAt(bytes, ctx, 0, false, end);
}

} // namespace edi
