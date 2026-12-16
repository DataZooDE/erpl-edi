// The ANSI X12 tokeniser (ADR 0006). Bytes in, EdiInterchange out: separators come from the ISA, values are stored as
// flat spans, and every problem is either a file error (EdiError), a message error (EdiMessage::failed) or a
// warning. Offsets are byte offsets in the original input, also after a BOM and after a Windows-1252 conversion.
#include "edi_tokenise.hpp"

#include <algorithm>
#include <cstring>

namespace edi {

namespace {

// ---- limits (ADR decision 2) -------------------------------------------------------------------------------------
// The ADR's 99 elements per segment is sized for EDIFACT. X12 has segments with long repeating groups (PO1 and
// CTP pairs) and user-defined ones, and the cap only has to bound memory, not validate: 999 elements of at most 99
// components each stay far below what the 1 MiB segment limit and the node budget allow anyway. The rule ids are
// the same as EDIFACT's (limit.edi_elements, _components, _repetitions, _segment).
constexpr size_t kMaxElements = 999;
constexpr size_t kMaxComponents = 99;
constexpr size_t kMaxRepetitions = 999;
constexpr size_t kMaxSegmentBytes = 1u << 20;
constexpr size_t kCancelEveryBytes = 64u << 10;
constexpr size_t kNone = static_cast<size_t>(-1);

// Rule ids (decision 9).
const char *const RULE_COUNT = "edi.syntax.count";
const char *const RULE_REFERENCE = "edi.syntax.reference";
const char *const RULE_SEPARATOR = "edi.syntax.separator";
// Bytes that are not UTF-8 and were read as Windows-1252. (In EDIFACT edi.syntax.charset_mismatch means the opposite:
// UTF-8 bytes under a single-byte declaration, which X12 cannot have: it declares no set.)
const char *const RULE_CHARSET = "edi.syntax.charset";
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

using tok::SyntaxDiag;

[[noreturn]] void FileError(const char *rule, std::string message) {
	throw EdiError(SyntaxDiag(Severity::Error, rule, "ISA", std::move(message)));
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
	X12Reader(ByteView in, ParseContext &ctx, size_t start, bool mixed)
	    : in_(in), ctx_(ctx), start_(start), pos_(start), mixed_(mixed) {}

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
	size_t FindSegmentEnd(size_t from, bool capped) const;
	bool OnMessageLimit(const Diagnostic &d, std::string_view tag);
	bool OnOversizedSegment(size_t from, const Diagnostic &d);
	bool IsStoredWhileSkipping(size_t from) const;
	size_t FindTagEnd(size_t from, size_t end) const;
	void Account(size_t bytes);
	bool AppendSegment(EdiMessage &target, const EdiSeparators &sep, size_t from, size_t tag_end, size_t end);
	void Dispatch(size_t from, size_t tag_end, size_t end);
	void AppendOutside(size_t from, size_t tag_end, size_t end);
	void AppendInMessage(size_t from, size_t tag_end, size_t end);
	void NoteLineBreaks(bool in_message, std::string_view tag);

	// structure
	void StartMessage(size_t from, size_t tag_end, size_t end);
	void EndMessage(size_t from, size_t tag_end, size_t end);
	void CloseMessage(bool truncated);
	void FailMessage(const char *rule, const std::string &what);
	void FailMessage(Diagnostic error);
	void StartGroup(size_t from, size_t tag_end, size_t end);
	void EndGroup(size_t from, size_t tag_end, size_t end);
	void EndInterchange(size_t from, size_t tag_end, size_t end);

	// the end
	void Finish();
	void FillEnvelope();

	void Warn(const char *rule, std::string location, std::string message) {
		AddEdiDiagnostic(ic_.warnings, SyntaxDiag(Severity::Warning, rule, std::move(location), std::move(message)));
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
	bool mixed_ = false;  // a UNA/UNB of an EDIFACT interchange ends this one (ParseEdiInterchanges)
	bool foreign_ = false; // that happened
};

// ---- ISA ----------------------------------------------------------------------------------------------------------

//! The ISA is a fixed 106-byte segment, so separators could be read from positions. Counting element separators
//! gives the same bytes for every conforming ISA and also reads the files that pad differently (or not at all), so
//! there is one path, not two: element separator = byte 3, ISA16 = the byte after the 16th element separator, the
//! segment terminator = the byte after ISA16 (ADR decision 5). A CR or LF there makes the newline the terminator.
void X12Reader::ReadIsa() {
	size_t at = 0;
	switch (tok::CheckIsaAt(in_, start_, &at)) {
	case tok::IsaCheck::Ok:
		break;
	case tok::IsaCheck::BadSeparators:
		FileError(RULE_SEPARATOR, "the ISA names separators that cannot be told apart (the element separator, ISA16 and "
		                          "the segment terminator must be three different punctuation bytes)");
	default:
		FileError(RULE_SEPARATOR, "the ISA segment is incomplete: it needs 16 elements, ISA16 and a segment terminator");
	}
	const unsigned char element = in_.data[start_ + 3];
	const unsigned char component = in_.data[at + 1], terminator = in_.data[at + 2];
	newline_terminated_ = IsLineBreak(terminator);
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
size_t X12Reader::FindSegmentEnd(size_t from, bool capped) const {
	// Uncapped (skipping a failed message): look in the whole rest, once. memchr, nothing is stored.
	const size_t limit = capped ? std::min(in_.size, from + kMaxSegmentBytes + 1) : in_.size;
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
	const auto mark = tok::MarkSegment(target);
	const auto index = tok::BeginSegment(target, std::string_view(chars() + from, tag_end - from), from);
	if (tag_end >= end) {
		tok::EndSegment(ctx_, target, index);
		return false; // a tag without elements
	}
	size_t element = 0, repetition = 0, component = 0;
	size_t value_start = target.text.size();
	bool dropped = false;
	auto flush = [&]() { tok::PushValue(ctx_, target, index, element, repetition, component, value_start); };
	try {
		for (size_t i = tag_end + 1; i < end; i++) {
			unsigned char c = in_.data[i];
			if (c == static_cast<unsigned char>(sep.element)) {
				flush();
				tok::CheckCap(++element, kMaxElements, "limit.edi_elements", "elements", from);
				repetition = component = 0;
			} else if (sep.repetition && c == static_cast<unsigned char>(sep.repetition)) {
				flush();
				tok::CheckCap(++repetition, kMaxRepetitions, "limit.edi_repetitions", "repetitions of one element", from);
				component = 0;
			} else if (sep.component && c == static_cast<unsigned char>(sep.component)) {
				flush();
				tok::CheckCap(++component, kMaxComponents, "limit.edi_components", "components in one element", from);
			} else if (!newline_terminated_ && IsLineBreak(c)) {
				dropped = true; // a hard wrap inside the segment (decision 5)
			} else {
				target.text += static_cast<char>(c);
			}
		}
	} catch (EdiError &) {
		tok::Rollback(target, mark); // a limit: the half-read segment must not stay in a message that fails
		throw;
	}
	flush();
	tok::EndSegment(ctx_, target, index);
	return dropped;
}

//! One warning per message (decision 5): the interchange for segments outside a transaction set.
void X12Reader::NoteLineBreaks(bool in_message, std::string_view tag) {
	bool &warned = in_message ? message_breaks_warned_ : interchange_breaks_warned_;
	if (warned) {
		return;
	}
	warned = true;
	auto d = SyntaxDiag(Severity::Warning, RULE_LINE_BREAKS, std::string(tag),
	                "line breaks inside segments were dropped; the segment terminator is not a newline");
	AddEdiDiagnostic(in_message ? Open().warnings : ic_.warnings, std::move(d));
}

void X12Reader::ReadSegments() {
	while (!closed_ && !stop_) {
		SkipBlanks();
		if (pos_ >= in_.size) {
			return;
		}
		if (mixed_ && tok::StartsEdifactInterchangeAt(in_, pos_)) {
			foreign_ = true; // an EDIFACT interchange follows (the IEA is missing): it is not a segment of this one
			return;
		}
		const size_t from = pos_;
		size_t end = kNone;
		bool oversized = false;
		Diagnostic over;
		try {
			// While a failed message is skipped nothing is stored, so the segment size cap does not apply to what is
			// skipped; it does to a boundary segment that is stored (checked below)
			end = FindSegmentEnd(from, !skipping_);
		} catch (EdiError &e) {
			if (!tok::IsMessageLimit(e.diag.rule)) {
				throw;
			}
			over = e.diag;
			oversized = true;
		}
		if (!oversized && skipping_ && end != kNone && end - from > kMaxSegmentBytes && IsStoredWhileSkipping(from)) {
			over = SyntaxDiag(Severity::Error, "limit.edi_segment", "ST",
			                  "a segment is longer than " + std::to_string(kMaxSegmentBytes) + " bytes");
			over.kind = DiagKind::Limit;
			oversized = true;
		}
		if (oversized) {
			end = FindSegmentEnd(from, false); // resynchronise: past the oversized segment, one memchr
			if (!OnOversizedSegment(from, over)) {
				throw EdiError(over);
			}
			if (end == kNone) {
				return;
			}
			Account(end - from + 1);
			pos_ = end + 1; // the oversized segment itself is never stored
			continue;
		}
		if (end == kNone) {
			return; // an unterminated tail is not trusted
		}
		Account(end - from + 1);
		pos_ = end + 1;
		if (end == from) {
			continue; // a stray terminator
		}
		const size_t tag_end = FindTagEnd(from, end);
		try {
			Dispatch(from, tag_end, end);
		} catch (EdiError &e) {
			if (!OnMessageLimit(e.diag, std::string_view(chars() + from, tag_end - from))) {
				throw;
			}
		}
		if (stop_) {
			pos_ = from; // that ISA belongs to the next interchange
		}
	}
}

//! The segments Dispatch stores even while a failed set is skipped: they start or end structure.
bool X12Reader::IsStoredWhileSkipping(size_t from) const {
	const size_t tag_end = FindTagEnd(from, std::min(in_.size, from + 4));
	const std::string_view tag(chars() + from, tag_end - from);
	return tag == "ST" || tag == "GS" || tag == "GE" || tag == "IEA";
}

//! A segment longer than the cap: an ST becomes one failed transaction set of its own (the set before it is closed, the
//! sets after it are read); anything else is a limit of the open set, or a file error outside one. False: file error.
bool X12Reader::OnOversizedSegment(size_t from, const Diagnostic &d) {
	const size_t tag_end = FindTagEnd(from, std::min(in_.size, from + 4));
	const std::string_view tag(chars() + from, tag_end - from);
	if (tag != "ST") {
		return OnMessageLimit(d, tag);
	}
	CloseMessage(true);
	ic_.messages.emplace_back();
	open_ = ic_.messages.size() - 1;
	message_breaks_warned_ = false;
	auto &m = Open();
	m.offset = from;
	m.version = group_.version;
	m.association = group_.association;
	group_.sets++;
	Diagnostic error = d;
	error.location = "ST";
	FailMessage(std::move(error)); // skipping_: the rest of the set is skipped up to the next ST
	return true;
}

//! ADR 0006 decision 6: a limit hit inside ST..SE fails that transaction set; the rest of it is skipped up to the next
//! ST (or SE, GE, IEA) and the other sets are read. Outside a set, and for the node budget and cancellation, it stays
//! a file error: false.
bool X12Reader::OnMessageLimit(const Diagnostic &d, std::string_view tag) {
	if (!tok::IsMessageLimit(d.rule) || open_ == kNone) {
		return false;
	}
	Diagnostic error = d;
	error.location = tag.empty() ? "ST" : std::string(tag);
	FailMessage(std::move(error));
	if (tag == "SE") {
		CloseMessage(false); // the SE itself was the oversized segment: the set ends here
	}
	return true;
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
		NoteLineBreaks(false, std::string_view(chars() + from, tag_end - from));
	}
}

void X12Reader::AppendInMessage(size_t from, size_t tag_end, size_t end) {
	if (!skipping_ && AppendSegment(Open(), ic_.separators, from, tag_end, end)) {
		NoteLineBreaks(true, std::string_view(chars() + from, tag_end - from));
	}
}

void X12Reader::FailMessage(const char *rule, const std::string &what) {
	FailMessage(SyntaxDiag(Severity::Error, rule, "ST",
	                       what + " (the transaction set starts at byte " + std::to_string(Open().offset) + ")"));
}

void X12Reader::FailMessage(Diagnostic error) {
	tok::FailMessage(Open(), std::move(error));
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
		NoteLineBreaks(true, std::string_view(chars() + from, tag_end - from));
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
		NoteLineBreaks(true, std::string_view(chars() + from, tag_end - from));
	}
	auto &m = Open();
	auto se = m.Seg(m.SegmentCount() - 1);
	if (!tok::CountMatches(se.Get(0), m.SegmentCount(), 9)) {
		AddEdiDiagnostic(m.warnings, SyntaxDiag(Severity::Warning, RULE_COUNT, "SE01",
		                                 "SE01 does not match the " + std::to_string(m.SegmentCount()) +
		                                     " segments from ST to SE"));
	}
	if (se.Get(1) != m.reference) {
		AddEdiDiagnostic(m.warnings,
		              SyntaxDiag(Severity::Warning, RULE_REFERENCE, "SE02", "SE02 is not the reference of the ST"));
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
	if (!tok::CountMatches(ge.Get(0), group_.sets, 9)) {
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
	if (!tok::CountMatches(iea.Get(0), groups_, 9)) {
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
	env.prepared_date = isa.Get(8).size() == 6 ? tok::IsoDate(isa.Get(8)) : std::string();
	env.prepared_time = tok::IsoTime(isa.Get(9), false);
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
	const size_t end = (closed_ || stop_ || foreign_) ? pos_ : in_.size;
	uint64_t first_invalid = 0;
	if (CountInvalidUtf8(in_.data + start_, end - start_, first_invalid, &ctx_) > 0) {
		tok::RecodeMessage(ic_.envelope_segments, tok::AppendCp1252, ctx_);
		for (auto &m : ic_.messages) {
			tok::RecodeMessage(m, tok::AppendCp1252, ctx_);
			// the header strings were copied out while tokenising: they are text too
			for (std::string *h : {&m.reference, &m.type, &m.version, &m.association}) {
				std::string decoded;
				tok::AppendCp1252(*h, decoded);
				*h = std::move(decoded);
			}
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
	if (!closed_ && !stop_ && !foreign_) {
		pos_ = in_.size;
	}
	return std::move(ic_);
}

} // namespace

// ---- public interface ---------------------------------------------------------------------------------------------

bool LooksLikeX12(ByteView bytes) {
	return StartsWithIsa(bytes, SkipSpace(bytes, BomLength(bytes)));
}

std::vector<EdiInterchange> ParseX12At(ByteView bytes, ParseContext &ctx, size_t start, bool mixed, size_t &end) {
	ctx.CheckInput(bytes.size);
	size_t pos = SkipSpace(bytes, start == 0 ? BomLength(bytes) : start);
	if (!StartsWithIsa(bytes, pos)) {
		FileError(RULE_SEPARATOR, "the input does not start with an ISA segment");
	}
	std::vector<EdiInterchange> out;
	end = bytes.size;
	while (true) {
		X12Reader reader(bytes, ctx, pos, mixed);
		out.push_back(reader.Read());
		pos = SkipSpace(bytes, reader.position());
		if (pos >= bytes.size) {
			break;
		}
		if (!StartsWithIsa(bytes, pos)) {
			if (mixed && tok::StartsEdifactInterchangeAt(bytes, pos)) {
				end = pos; // an EDIFACT interchange: the caller reads it
				break;
			}
			AddEdiDiagnostic(out.back().warnings, SyntaxDiag(Severity::Warning, RULE_COUNT, "IEA",
			                                          "bytes after the last interchange are not an ISA and were ignored"));
			break;
		}
	}
	return out;
}

std::vector<EdiInterchange> ParseX12(ByteView bytes, ParseContext &ctx) {
	size_t end = 0;
	return ParseX12At(bytes, ctx, 0, false, end);
}

} // namespace edi
