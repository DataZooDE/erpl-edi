// erpl_edi's side of the shared datazoo_ai secret (ADR 0010 decision 5): which secret an LLM call uses, and the
// endpoint its SCOPE allows. The type itself is datazoo-ai-secret/include/datazoo_ai_secret.hpp, shared with the other
// DataZooDE extensions. No implicit environment fallback: no secret is llm.config.

#include "edi_llm_secret.hpp"

#include "datazoo_ai_secret.hpp"

#include <openssl/crypto.h>

namespace duckdb {

namespace {

const char *const SERVICE = "gemini"; // the only service with a request path today (OpenAI is step 4)

[[noreturn]] void Config(const string &caller, const string &message) {
	throw InvalidInputException("%s: %s [llm.config]", caller, message);
}

} // namespace

LlmSecret::~LlmSecret() {
	if (!api_key.empty()) {
		OPENSSL_cleanse(&api_key[0], api_key.size());
	}
}

unique_ptr<LlmSecret> ResolveLlmSecret(ClientContext &context, const string &name, const string &caller,
                                       bool with_key) {
	datazoo_ai::ResolvedSecret found;
	if (!name.empty()) {
		found = datazoo_ai::Resolve(context, SERVICE, string(), name);
		if (!found.found) {
			// a secret of another service: say which, and that only gemini is wired
			for (auto *other : {"openai", "anthropic"}) {
				for (auto &s : datazoo_ai::List(context, other)) {
					if (StringUtil::CIEquals(s.name, name)) {
						Config(caller, "datazoo_ai secret " + s.name + ": SERVICE '" + other +
						                   "' is not available yet; use a secret with SERVICE 'gemini'");
					}
				}
			}
			auto all = datazoo_ai::List(context, SERVICE);
			string names;
			for (auto &s : all) {
				names += (names.empty() ? "" : ", ") + s.name;
			}
			Config(caller, found.message + (names.empty() ? string() : "; the gemini secrets are " + names));
		}
	} else {
		auto all = datazoo_ai::List(context, SERVICE);
		if (all.empty()) {
			Config(caller, "llm := 'fallback' needs a datazoo_ai secret for SERVICE 'gemini', and there is none; "
			               "CREATE TEMPORARY SECRET … (TYPE datazoo_ai, SERVICE 'gemini', API_KEY …) first");
		}
		if (all.size() == 1) {
			found = std::move(all[0]);
		} else {
			found = datazoo_ai::Resolve(context, SERVICE, string(datazoo_ai::FindService(SERVICE)->default_origin) + "/",
			                            string());
			if (!found.found) {
				string names;
				for (auto &s : all) {
					names += (names.empty() ? "" : ", ") + s.name;
				}
				Config(caller, "two or more datazoo_ai secrets for SERVICE 'gemini' (" + names +
				                   "): name one with llm_secret := '…'");
			}
		}
	}
	auto r = make_uniq<LlmSecret>();
	r->name = found.name;
	r->provider_name = SERVICE;
	r->provider = edi::llm::Provider::Gemini;
	if (found.scope.size() != 1) {
		Config(caller, "datazoo_ai secret " + r->name + " has " + std::to_string(found.scope.size()) +
		                   " SCOPE entries; for an LLM call it names one endpoint");
	}
	try { // validated at every use: the official https origin, or http:// to a literal loopback IP (decision 5)
		r->endpoint = edi::llm::ParseEndpoint(r->provider, found.scope[0]);
	} catch (edi::EdiError &e) { // the core's message never quotes the input
		Config(caller, "datazoo_ai secret " + r->name + ": its SCOPE is no endpoint an LLM call may use (" +
		                   e.diag.message + ")");
	}
	if (with_key) {
		r->api_key = std::move(found.api_key);
	}
	if (!found.api_key.empty()) {
		OPENSSL_cleanse(&found.api_key[0], found.api_key.size());
	}
	return r;
}

void RegisterLlmSecrets(ExtensionLoader &loader) {
	datazoo_ai::RegisterIfAbsent(loader);
}

} // namespace duckdb
