#pragma once
// LLM extraction, the DuckDB layer (ADR 0010 decision 3): the datazoo_ai secret, the llm* arguments of read_invoice and
// read_document, the HTTPS transport and the extraction column. The core (src/edi/edi_llm.hpp) builds the request and
// parses the answer; this layer owns secrets, sockets, deadlines and interrupts.
//
// The API key never leaves this layer: the bind data holds the secret's name only, the secret is resolved per
// execution (LlmResolve), and no message, warning, error row or log line is built from it.

#include "duckdb.hpp"
#include "edi_llm.hpp"
#include "edi_llm_confidence.hpp"

namespace duckdb {

//! The llm* arguments of one read_invoice / read_document call (ADR 0010, The surface).
struct LlmOptions {
	string mode = "off";   // 'off' | 'fallback'
	string secret;         // llm_secret: the secret's name; "" = the only datazoo_ai secret for the service
	string model;          // llm_model: "" = the release's default model of the provider
	string input = "pdf";  // llm_input: 'pdf' (the whole file) | 'images' (page PNGs plus the text layer)
	idx_t concurrency = 4; // llm_concurrency: 1..32
	double timeout = 300;  // llm_timeout: seconds per file, over the helper, every attempt and every wait
	idx_t max_pages = 20;  // llm_max_pages: 1..1000; more pages (or none) are llm.limit, nothing is sent
	double min_confidence = edi::llm::kDefaultMinConfidence; // llm_min_confidence: 0..1, llm.low_confidence below
	vector<string> given; // the llm_* arguments named (not llm itself): without llm := 'fallback' a bind error (F8)
	bool Enabled() const {
		return mode == "fallback";
	}
	bool operator==(const LlmOptions &o) const {
		return mode == o.mode && secret == o.secret && model == o.model && input == o.input && concurrency == o.concurrency &&
		       timeout == o.timeout && max_pages == o.max_pages && min_confidence == o.min_confidence;
	}
};

//! Is `key` (lower case) one of the llm* arguments?
bool IsLlmOption(const string &key);
//! Takes one llm* argument; a value out of range is the bind error [llm.config].
void LlmParseOption(const string &caller, const string &key, const Value &value, LlmOptions &options);
//! The checks of a bind: an llm_* argument without llm := 'fallback'; with it, format := 'auto', one datazoo_ai secret
//! (or the one named), a provider that is available. Errors are BinderException [llm.config]. Sends nothing.
void LlmBindCheck(ClientContext &context, const string &caller, const string &format, const LlmOptions &options);

//! One execution's provider access: resolved from the secret when the scan starts (decision 5).
struct LlmSession;
shared_ptr<const LlmSession> LlmResolve(ClientContext &context, const string &caller, const LlmOptions &options);

//! One extracted PDF: the model's answer, its confidence (decision 10) and the notes of the way there (llm.no_text).
struct LlmResult {
	edi::llm::Extraction extraction;
	bool assessed = false; // false for document_kind 'other': nothing extracted, nothing to rate
	edi::llm::Confidence confidence;
	vector<edi::Diagnostic> notes;
};

//! Reads one PDF with the provider (ADR 0010 decisions 6-10), all under one deadline (llm_timeout, which covers the
//! helper, every attempt and wait, parsing the answer and rating it):
//! - nothing is sent before the guarded helper inspected the PDF (fail closed): a limit (no pages, more than
//!   llm_max_pages, an image or drawing bomb, more than 64 MiB) is the error row llm.limit; a helper that cannot read
//!   it (none configured, noexec, crash, memory, time, damaged PDF) llm.inspect; an inspected PDF without any text
//!   is the info llm.no_text and is rated without text evidence;
//! - llm_input := 'pdf' then sends the whole file; 'images' renders the pages (a failure is llm.limit or llm.render
//!   with its cause) and sends the page PNGs plus the text layer.
//! Per scan: the first request goes alone; after llm.auth, llm.model or llm.quota every later file fails at once with
//! the same rule and nothing more is sent. EdiError{Llm, llm.*} for a failed extraction (an error row under
//! ignore_errors); InterruptException on interrupt, also inside the helper (never an error row).
LlmResult LlmRead(ClientContext &context, const LlmSession &session, const LlmOptions &options, const string &pdf);

//! extraction STRUCT(method, provider, model, prompt_version, confidence, field_confidence) (decision 9, v1).
LogicalType ExtractionType();
//! The extraction value of a row the session read: method, provider, model, prompt version, and the confidence
//! (document and per field, keys = map.value locations) when `result` was assessed, else NULL.
Value ExtractionValue(const LlmSession &session, const LlmResult *result);

//! The directory of the guarded helper (register_write.cpp): the setting erpl_edi_helper_dir, else the per-user cache
//! directory. BinderException when there is none.
string HelperDir(ClientContext &context, const string &caller);

} // namespace duckdb
