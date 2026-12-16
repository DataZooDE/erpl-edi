#pragma once

// EDIFACT and X12 interchanges as segments (ADR 0006). The tokenisers (edi_edifact.cpp, edi_x12.cpp) turn bytes into
// an Interchange; mappers and validators read values only through Segment's accessors and never see separators,
// release characters or the character set of the file. Text is decoded to UTF-8 and never rewritten otherwise: a
// decimal comma stays a comma (EdiNumber reads it).

#include "edi_core.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace edi {

enum class EdiSyntax { Edifact, X12 };

struct EdiSeparators {
	char component = ':';
	char element = '+';
	char release = '?';     // EDIFACT only; 0 for X12
	char repetition = 0;    // 0: none (EDIFACT syntax 3, X12 before 00501, or ISA11 equal to another separator)
	char segment = '\'';
	char decimal_mark = '.'; // UNA position 3; X12 always '.'
};

class EdiMessage;

//! One segment of a message or of the envelope. Element 0 is the first data element after the tag
//! (`BGM+380+342459+9'`: Get(0) = "380", Get(1) = "342459"). Missing positions read as "".
class EdiSegmentRef {
public:
	EdiSegmentRef(const EdiMessage &message, size_t index) : message_(&message), index_(index) {}
	std::string_view tag() const;
	//! Component `component` of repetition `repetition` of element `element`; "" if absent.
	std::string_view Get(size_t element, size_t component = 0, size_t repetition = 0) const;
	size_t ElementCount() const;
	size_t RepetitionCount(size_t element) const;
	size_t ComponentCount(size_t element, size_t repetition = 0) const;
	bool Has(size_t element, size_t component = 0, size_t repetition = 0) const { return !Get(element, component, repetition).empty(); }
	//! Get(0, 0): the qualifier of DTM, MOA, NAD, RFF, QTY, PRI (EDIFACT); X12 N1 entity code and alike.
	std::string_view Qualifier() const { return Get(0, 0); }
	uint64_t offset() const; // byte offset of the segment's tag in the file
	size_t index() const { return index_; }
	const EdiMessage &message() const { return *message_; }

private:
	const EdiMessage *message_;
	size_t index_;
};

//! A run of segments: one message (UNH..UNT, ST..SE), or the envelope segments of an interchange. Values are decoded
//! text in one buffer, addressed by flat spans.
class EdiMessage {
public:
	struct Value {
		uint32_t segment;
		uint16_t element, repetition, component;
		uint32_t start, length; // into text
	};
	struct Segment {
		uint32_t tag_start, tag_length; // into text
		uint32_t first_value, value_count;
		uint64_t offset;
	};

	size_t SegmentCount() const { return segments.size(); }
	EdiSegmentRef Seg(size_t i) const { return EdiSegmentRef(*this, i); }

	// The message header, for detection: EDIFACT UNH 0062 / 0065 / 0052+0054 / 0057; X12 ST02 / ST01 / GS08.
	std::string reference;   // UNH 0062, ST02
	std::string type;        // INVOIC, ORDERS, 810, 850 ...
	std::string version;     // D96A (0052 D + 0054 96A) / 004010
	std::string association; // EAN008 / X348 ("" if none)
	uint64_t offset = 0;     // of UNH / ST in the file

	//! A message-level problem (truncated, over a limit): the message is reported as an error row; the other
	//! messages of the file are read.
	bool failed = false;
	Diagnostic error;
	std::vector<Diagnostic> warnings; // edi.syntax.* found while tokenising (counts, references, line breaks, ...)

	std::string text;
	std::vector<Segment> segments;
	std::vector<Value> values;
};

//! What UNB / ISA say about the transfer.
struct EdiEnvelope {
	std::string sender, sender_qualifier, receiver, receiver_qualifier;
	std::string control_reference;
	std::string prepared_date; // YYYY-MM-DD, "" if absent or invalid
	std::string prepared_time; // HH:MM
	std::string charset;       // UNB 0001 (UNOA, UNOC, UNOW, ...); "" for X12
	std::string syntax_version; // UNB 0002 / ISA12
	bool test = false;          // UNB 0035 = 1, ISA15 = T
	bool present = false;       // false: the file starts at UNH (edi.syntax.no_envelope)
};

struct EdiInterchange {
	EdiSyntax syntax = EdiSyntax::Edifact;
	EdiSeparators separators;
	EdiEnvelope envelope;
	EdiMessage envelope_segments; // UNA, UNB, UNG, UNE, UNZ / ISA, GS, GE, IEA, in file order
	std::vector<EdiMessage> messages;
	std::vector<Diagnostic> warnings; // interchange-level edi.syntax.* (UNZ/IEA counts, charset, ...)
};

//! True when the bytes start (after an optional UTF-8 BOM and whitespace) with UNA, UNB or UNH / ISA.
bool LooksLikeEdifact(ByteView bytes);
bool LooksLikeX12(ByteView bytes);

//! All interchanges of a file. Throws EdiError (kind EdiSyntax) for file-level problems: no recognisable start, a bad
//! UNA or ISA, an unsupported character set. Message-level problems end up in EdiMessage::failed/error.
std::vector<EdiInterchange> ParseEdifact(ByteView bytes, ParseContext &ctx);
std::vector<EdiInterchange> ParseX12(ByteView bytes, ParseContext &ctx);

//! validate_document's severity for an EDI rule: true for what a trading partner rejects (counts and control
//! references that disagree, cut-off messages, unknown tags, segments out of order, a wrong CTT line count), false for
//! what we read through (line breaks, a charset that does not match the bytes, no envelope): a warning there, whatever
//! its severity on read. The one list of such rules; docs/guides/03-errors.md documents each.
bool EdiValidationError(std::string_view rule);

//! At most this many diagnostics in one list (an interchange's, a message's, a mapped invoice's): a hostile file must not
//! make the diagnostics the problem (ADR 0006, decision 2). The last entry then says that more were dropped.
constexpr size_t kMaxEdiDiagnostics = 100;
//! Appends `d` unless the list is full; the entry that fills it is replaced by an info `edi.diagnostics_capped`.
void AddEdiDiagnostic(std::vector<Diagnostic> &list, Diagnostic d);

//! A segment's values as element → repetition → component, empty positions kept as "" (edi_segments().elements).
using EdiElements = std::vector<std::vector<std::vector<std::string>>>;
EdiElements Elements(const EdiSegmentRef &segment);
//! The raw column for one message: {"envelope": [{"tag", "elements"}...], "segments": [...]} (ADR 0006, surface).
std::string EdiRawJson(const EdiInterchange &interchange, const EdiMessage &message);

//! A number as EDI writes it ("19,9" with mark ',', "-5", "1.179") → canonical decimal text ("19.9"); false if it is
//! not a number. Both '.' and the given mark are accepted as the decimal separator; no thousands separators.
bool EdiNumber(std::string_view text, char decimal_mark, std::string &out);
//! X12 type Nn: an integer with n implied decimal places ("28566", 2 → "285.66"; "-5", 2 → "-0.05").
bool ImpliedDecimal(std::string_view text, int places, std::string &out);

} // namespace edi
