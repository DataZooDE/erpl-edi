#pragma once
// LLM extraction, the DuckDB layer (ADR 0010 decision 3): the secret type llm, the llm* arguments of read_invoice and
// read_document, the HTTPS transport and the extraction column. The core (src/edi/edi_llm.hpp) builds the request and
// parses the answer; this layer owns secrets, sockets, deadlines and interrupts.
//
// The API key never leaves this layer: the bind data holds the secret's name only, the secret is resolved per
// execution (LlmResolve), and no message, warning, error row or log line is built from it.

#include "duckdb.hpp"
#include "edi_llm.hpp"

namespace duckdb {

//! The llm* arguments of one read_invoice / read_document call (ADR 0010, The surface).
struct LlmOptions {
	string mode = "off";   // 'off' | 'fallback'
	string secret;         // llm_secret: the secret's name; "" = the only datazoo_ai secret for the service
	string model;          // llm_model: "" = the release's default model of the provider
	string input = "pdf";  // llm_input: 'pdf' ('images' is step 3)
	idx_t concurrency = 4; // llm_concurrency: 1..32
	double timeout = 300;  // llm_timeout: seconds per file, over every attempt
	bool Enabled() const {
		return mode == "fallback";
	}
	bool operator==(const LlmOptions &o) const {
		return mode == o.mode && secret == o.secret && model == o.model && input == o.input && concurrency == o.concurrency &&
		       timeout == o.timeout;
	}
};

//! Is `key` (lower case) one of the llm* arguments?
bool IsLlmOption(const string &key);
//! Takes one llm* argument; a value out of range is the bind error [llm.config].
void LlmParseOption(const string &caller, const string &key, const Value &value, LlmOptions &options);
//! The checks of a bind with llm := 'fallback': format := 'auto', one llm secret (or the one named), a provider that is
//! available. Errors are BinderException [llm.config]. Sends nothing.
void LlmBindCheck(ClientContext &context, const string &caller, const string &format, const LlmOptions &options);

//! One execution's provider access: resolved from the secret when the scan starts (decision 5).
struct LlmSession;
shared_ptr<const LlmSession> LlmResolve(ClientContext &context, const string &caller, const LlmOptions &options);

//! Sends one PDF and parses the answer. EdiError{Llm, llm.*} for a failed call (an error row under ignore_errors);
//! InterruptException on interrupt (never an error row).
edi::llm::Extraction LlmExtract(ClientContext &context, const LlmSession &session, const LlmOptions &options,
                                const string &pdf);

//! extraction STRUCT(method, provider, model, prompt_version, confidence, field_confidence) (decision 9, v1).
LogicalType ExtractionType();
//! The extraction value of a row the session extracted. confidence and field_confidence are NULL until the confidence
//! step (ADR 0010, order of work step 3).
Value ExtractionValue(const LlmSession &session);

} // namespace duckdb
