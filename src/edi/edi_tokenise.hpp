#pragma once

// Internal helpers shared by the EDIFACT and X12 tokenisers (ADR 0006). Nothing here knows a separator or a syntax:
// what the two tokenisers genuinely have in common is the segment store (values appended under caps), the diagnostics
// they produce, date and count reading, and re-decoding a message from a single-byte character set. Everything
// syntax-specific stays in edi_edifact.cpp and edi_x12.cpp. Not part of the module's public surface.

#include "edi_segments.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace edi {

//! All interchanges of a file whatever syntax each has: EDIFACT and X12 may follow each other (a file that was
//! concatenated from several partners). The syntax is detected at the start and again at every interchange boundary;
//! byte offsets stay absolute in the file. Throws EdiError for file-level problems like ParseEdifact / ParseX12.
std::vector<EdiInterchange> ParseEdiInterchanges(ByteView bytes, ParseContext &ctx);

//! The tokenisers' entry points that start in the middle of a file. `start` is where the first interchange begins
//! (blanks before it are skipped; a BOM only at 0). With `mixed`, reading stops where an interchange of the other
//! syntax starts and `end` is that offset; otherwise (and at the end of the input) `end` is bytes.size.
std::vector<EdiInterchange> ParseEdifactAt(ByteView bytes, ParseContext &ctx, size_t start, bool mixed, size_t &end);
std::vector<EdiInterchange> ParseX12At(ByteView bytes, ParseContext &ctx, size_t start, bool mixed, size_t &end);

namespace tok {

// ---- diagnostics ----------------------------------------------------------------------------------------------------
Diagnostic SyntaxDiag(Severity severity, const char *rule, std::string location, std::string message);
//! One diagnostic per rule and list (a message with 40 wrapped lines gets one line_breaks warning). Capped.
void WarnOnce(std::vector<Diagnostic> &into, const char *rule, std::string location, std::string message,
              Severity severity = Severity::Warning);
//! One per rule and location: stray segments are told apart by their tag. Capped.
void WarnOncePerLocation(std::vector<Diagnostic> &into, const char *rule, std::string location, std::string message);

// ---- the segment store ----------------------------------------------------------------------------------------------
//! The per-message limit rules (ADR 0006, decision 6): a hit inside a message fails that message, not the file.
//! limit.input_bytes, limit.nodes and cancellation are not among them.
bool IsMessageLimit(const std::string &rule);
//! Throws limit.edi_* when `new_index` (the index of the element/repetition/component about to be started) reaches
//! `cap`: the cap is checked before the value that would exceed it is stored.
void CheckCap(size_t new_index, size_t cap, const char *rule, const char *what, uint64_t segment_offset);

//! Where a segment started in a message, to take a half-read segment back out when a limit throws.
struct SegmentMark {
	size_t text, values, segments;
};
SegmentMark MarkSegment(const EdiMessage &m);
void Rollback(EdiMessage &m, const SegmentMark &mark);
//! Appends the segment record and its tag; returns the segment index. Values follow through PushValue.
uint32_t BeginSegment(EdiMessage &m, std::string_view tag, uint64_t offset);
//! Stores the text appended since `value_start` as the value at (element, repetition, component), charging one node.
void PushValue(ParseContext &ctx, EdiMessage &m, uint32_t segment, size_t element, size_t repetition, size_t component,
               size_t &value_start);
//! Sets value_count from what PushValue stored; a segment without any value is charged one node (it costs memory).
void EndSegment(ParseContext &ctx, EdiMessage &m, uint32_t segment);
//! The message failed: first error wins.
void FailMessage(EdiMessage &m, Diagnostic error);

// ---- reading values -------------------------------------------------------------------------------------------------
//! "20060515" (CCYYMMDD) or "060515" (YYMMDD, 00-69 -> 20xx) -> "2006-05-15"; "" if it is no calendar date.
std::string IsoDate(std::string_view digits);
//! "1434" (HHMM) or, with `seconds`, "143412" (HHMMSS) -> "14:34"; "" if it is no time.
std::string IsoTime(std::string_view digits, bool seconds);
//! Digits only, at most `max_digits` of them (a control count). False for anything else.
bool ParseCount(std::string_view text, size_t max_digits, uint64_t &out);
//! `text` is a count and equals `expected` (UNT, UNZ, SE, GE, IEA).
bool CountMatches(std::string_view text, uint64_t expected, size_t max_digits, uint64_t *said = nullptr);

// ---- character sets -------------------------------------------------------------------------------------------------
using ConvertFn = void (*)(std::string_view in, std::string &out);
//! Appends the UTF-8 form of single-byte text.
void AppendLatin1(std::string_view in, std::string &out); // ISO 8859-1
void AppendCp1252(std::string_view in, std::string &out); // Windows-1252 (WHATWG: the five undefined bytes are C1 controls)
//! Re-encodes every stored tag and value of `m` with `convert`; spans move, segment offsets (original bytes) do not.
//! Charges the growth against max_decoded_bytes and polls cancellation per segment.
void RecodeMessage(EdiMessage &m, ConvertFn convert, ParseContext &ctx);

// ---- detection ------------------------------------------------------------------------------------------------------
bool IsAlnumByte(uint8_t c);
//! UNA followed by six service characters: component, element, release and terminator are four different printable
//! non-alphanumeric ASCII characters (a line break is allowed as terminator). `s` points at the six characters.
bool IsUnaServiceString(const uint8_t *s);
//! Where the 16th element separator of an ISA is looked for.
constexpr size_t kIsaScanWindow = 1024;
enum class IsaCheck { NotIsa, Incomplete, BadSeparators, Ok };
//! The one check of an ISA, shared by the X12 reader and the mixed-file probe: "ISA", a separator byte, 16 of that byte
//! within kIsaScanWindow, ISA16 and the terminator after it, and the three separators different punctuation bytes
//! (the terminator may be a line break). `isa16` (optional) receives the offset of the 16th element separator.
IsaCheck CheckIsaAt(ByteView in, size_t pos, size_t *isa16 = nullptr);
//! CheckIsaAt == Ok: an interchange the X12 reader will accept.
bool LooksLikeIsaAt(ByteView in, size_t pos);
//! A UNA (valid service string) or UNB + separator at `pos` (no blanks skipped).
bool StartsEdifactInterchangeAt(ByteView in, size_t pos);

} // namespace tok
} // namespace edi
