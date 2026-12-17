#pragma once
// The key of an LLM call (ADR 0010 decision 5), in one small unit: erpl_edi's use of the shared datazoo_ai secret type
// (datazoo-ai-secret/include/datazoo_ai_secret.hpp). Transport, hook and tests only see LlmSecret.

#include "duckdb.hpp"
#include "edi_llm.hpp"

namespace duckdb {

//! A resolved secret. Holds the key: lives only for one execution, wiped when destroyed.
struct LlmSecret {
	string name;          // the secret's name (shown in errors; never the key)
	string provider_name; // the secret's SERVICE: "gemini" or "openai"
	edi::llm::Provider provider = edi::llm::Provider::Gemini;
	string api_key;
	edi::llm::Endpoint endpoint; // from the secret's SCOPE (or the service's default origin), via ParseEndpoint
	LlmSecret() = default;
	LlmSecret(const LlmSecret &) = delete;
	LlmSecret &operator=(const LlmSecret &) = delete;
	~LlmSecret();
};

//! The datazoo_ai secret of an LLM call: the one named (llm_secret; its SERVICE must be 'gemini' or 'openai' and picks
//! the provider). Without a name, the datazoo_ai secrets of SERVICE 'gemini' and 'openai' are looked at: none is an
//! error; secrets of both services is an error asking for llm_secret (never a guess which provider receives the
//! files); otherwise the only one, or among several of the one service the one whose SCOPE covers the official origin
//! best (a tie is an error). Every error, and a SCOPE that is not an endpoint erpl_edi may call, is
//! InvalidInputException [llm.config] starting with `caller`. With `with_key` false the key is not copied (bind-time
//! checks).
unique_ptr<LlmSecret> ResolveLlmSecret(ClientContext &context, const string &name, const string &caller,
                                       bool with_key = true);

//! Registers datazoo_ai if no other extension did.
void RegisterLlmSecrets(ExtensionLoader &loader);

} // namespace duckdb
