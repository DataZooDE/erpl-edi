#pragma once
// The key of an LLM call (ADR 0010 decision 5), in one small unit: erpl_edi's use of the shared datazoo_ai secret type
// (datazoo-ai-secret/include/datazoo_ai_secret.hpp). Transport, hook and tests only see LlmSecret.

#include "duckdb.hpp"
#include "edi_llm.hpp"

namespace duckdb {

//! A resolved secret. Holds the key: lives only for one execution, wiped when destroyed.
struct LlmSecret {
	string name;          // the secret's name (shown in errors; never the key)
	string provider_name; // the secret's SERVICE: "gemini"
	edi::llm::Provider provider = edi::llm::Provider::Gemini;
	string api_key;
	edi::llm::Endpoint endpoint; // from the secret's SCOPE (or the service's default origin), via ParseEndpoint
	LlmSecret() = default;
	LlmSecret(const LlmSecret &) = delete;
	LlmSecret &operator=(const LlmSecret &) = delete;
	~LlmSecret();
};

//! The datazoo_ai secret for SERVICE 'gemini': the one named (llm_secret), or the only one, or among several the one
//! whose SCOPE covers the official origin best. None, an unknown name, a secret of another service, a tie, or a SCOPE
//! that is not an endpoint erpl_edi may call: InvalidInputException [llm.config] starting with `caller`. With
//! `with_key` false the key is not copied (bind-time checks).
unique_ptr<LlmSecret> ResolveLlmSecret(ClientContext &context, const string &name, const string &caller,
                                       bool with_key = true);

//! Registers datazoo_ai if no other extension did.
void RegisterLlmSecrets(ExtensionLoader &loader);

} // namespace duckdb
