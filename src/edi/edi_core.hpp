#pragma once

// erpl_edi format core: the shared contract (docs/dev/CONTRACTS.md).
//
// Everything under src/edi/ is DuckDB-free: it builds and unit-tests standalone
// (Catch2, seconds). The DuckDB layer (src/*.cpp) owns the VFS, vectors, secrets
// and settings, and calls into the core with bytes and a ParseContext.

#include <atomic>
#include <functional>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace edi {

// ---------------------------------------------------------------------------
// Bytes in. The core never opens files or sockets: the caller hands it bytes.
// ---------------------------------------------------------------------------
struct ByteView {
	const uint8_t *data = nullptr;
	size_t size = 0;

	ByteView() = default;
	ByteView(const uint8_t *d, size_t n) : data(d), size(n) {}
	explicit ByteView(const std::string &s) : data(reinterpret_cast<const uint8_t *>(s.data())), size(s.size()) {}
	std::string str() const { return std::string(reinterpret_cast<const char *>(data), size); }
	bool starts_with(const char *prefix) const;
};

// ---------------------------------------------------------------------------
// Diagnostics: one shape for parse errors, limit hits and validation findings.
// ---------------------------------------------------------------------------
enum class DiagKind { Parse, Limit, Pdf, Xsd, Codelist, EdiSyntax, EdiStructure, Mapping, Io, Write, Llm };
enum class Severity { Error, Warning, Info };

const char *ToString(DiagKind kind);
const char *ToString(Severity severity);

struct Diagnostic {
	DiagKind kind = DiagKind::Parse;
	Severity severity = Severity::Error;
	std::string location; // XPath ("/rsm:CrossIndustryInvoice/...") or segment path ("SG2[1]/NAD[2]") or "pdf:obj 12"
	std::string rule;     // stable id, e.g. "limit.depth", "xml.malformed", "pdf.encrypted"
	std::string message;  // human text; never contains document content beyond the location
};

//! Thrown by the core for anything that stops a document. The DuckDB layer turns it
//! into an error row (ignore_errors) or an exception that names the file.
class EdiError : public std::runtime_error {
public:
	explicit EdiError(Diagnostic d) : std::runtime_error(d.message), diag(std::move(d)) {}
	Diagnostic diag;
};

// ---------------------------------------------------------------------------
// Resource limits and cancellation (CONTRACTS.md §1). Every parser charges its work
// here; a hit throws EdiError{kind=Limit}. Defaults are generous for real invoices
// and tight enough that a hostile 1 KB file cannot take a gigabyte.
// ---------------------------------------------------------------------------
struct Limits {
	uint64_t max_input_bytes = 64ull << 20;    // one document as read from the file
	uint64_t max_decoded_bytes = 256ull << 20; // total after decompression (PDF streams, gzip)
	//! What a user can do about limit.input_bytes, appended to its message (the caller knows its knobs).
	std::string input_hint = "raise maximum_object_size to read it";
	std::string decoded_hint; // how the caller can raise max_decoded_bytes; empty = not at all
	uint64_t max_nodes = 5'000'000;            // XML elements+attributes, PDF objects, EDI segments
	uint32_t max_depth = 256;                  // XML nesting, PDF object nesting
	uint32_t max_attachments = 64;             // PDF embedded files considered
};

class ParseContext {
public:
	explicit ParseContext(Limits limits = Limits(), const std::atomic<bool> *cancel = nullptr)
	    : limits_(limits), cancel_(cancel) {}

	const Limits &limits() const { return limits_; }

	void CheckInput(uint64_t bytes) const;
	void ChargeDecoded(uint64_t bytes);
	//! Give back what was charged since `decoded_before` (= decoded() read earlier): used when one
	//! attachment's decode fails on its own, so its partial output does not eat the shared budget.
	//! Rollbacks stop once one budget (max_decoded_bytes) has been given back: the first failed
	//! attachments cannot starve the invoice, and the decompression work for a document stays near
	//! twice the budget however many attachments fail (crew review, shared_bombs.pdf).
	void RollbackDecoded(uint64_t decoded_before) {
		if (decoded_before >= decoded_ || rolled_back_ >= limits_.max_decoded_bytes) {
			return;
		}
		rolled_back_ += decoded_ - decoded_before;
		decoded_ = decoded_before;
	}
	//! True when no decoded byte is left in the budget: further decodes would fail on their first chunk.
	bool DecodedBudgetExhausted() const { return decoded_ >= limits_.max_decoded_bytes; }
	void ChargeNodes(uint64_t n = 1);
	void CheckDepth(uint32_t depth) const;
	void CheckAttachments(uint32_t count) const;
	//! Cheap; parsers call it every few thousand nodes.
	void CheckCancel() const;
	//! An extra cancellation source polled by CheckCancel (the DuckDB layer passes the query's
	//! interrupt state; DuckDB exposes it as a call, not as an atomic).
	void SetCancelCheck(std::function<bool()> check) { cancel_check_ = std::move(check); }

	uint64_t decoded() const { return decoded_; }
	//! All decompression done for this document, including what a rollback gave back.
	uint64_t decoded_work() const { return decoded_work_; }
	uint64_t nodes() const { return nodes_; }

private:
	Limits limits_;
	const std::atomic<bool> *cancel_;
	std::function<bool()> cancel_check_;
	uint64_t decoded_ = 0;
	uint64_t decoded_work_ = 0;
	uint64_t rolled_back_ = 0;
	uint64_t nodes_ = 0;
};

[[noreturn]] void ThrowLimit(const char *rule, const std::string &message);

//! Valid UTF-8 out of arbitrary bytes, the one repair rule of erpl_edi: every maximal invalid subpart
//! becomes one U+FFFD (Unicode best practice); overlongs, surrogates and > U+10FFFF are invalid.
//! Valid input is returned unchanged.
std::string ToValidUtf8(const std::string &s);

//! How many maximal invalid subparts (= U+FFFD replacements by ToValidUtf8) the bytes hold, in one linear pass;
//! `first_byte` is the offset of the first one when the result is > 0. Polls ctx->CheckCancel() every MiB.
uint64_t CountInvalidUtf8(const uint8_t *s, size_t n, uint64_t &first_byte, const ParseContext *ctx = nullptr);

} // namespace edi
