// erpl_edi's side of the shared datazoo_ai secret (ADR 0010 decision 5): which secret an LLM call uses, and the
// endpoint its SCOPE allows. The type itself is datazoo-ai-secret/include/datazoo_ai_secret.hpp, shared with the other
// DataZooDE extensions. No implicit environment fallback: no secret is llm.config. Services with a request path:
// gemini and openai.

#include "edi_llm_secret.hpp"

#include "datazoo_ai_secret.hpp"

#include <openssl/crypto.h>

namespace duckdb {

namespace {

//! The services with a request path, in this order in messages.
struct Service {
	const char *id;
	edi::llm::Provider provider;
};
const Service SERVICES[] = {{"gemini", edi::llm::Provider::Gemini}, {"openai", edi::llm::Provider::OpenAi}};

[[noreturn]] void Config(const string &caller, const string &message) {
	throw InvalidInputException("%s: %s [llm.config]", caller, message);
}

string Names(const vector<datazoo_ai::ResolvedSecret> &secrets) {
	string names;
	for (auto &s : secrets) {
		names += (names.empty() ? "" : ", ") + s.name;
	}
	return names;
}

//! Among several secrets of one service: the one whose SCOPE covers the official origin best; a tie is llm.config.
datazoo_ai::ResolvedSecret BestOf(ClientContext &context, const Service &service,
                                  vector<datazoo_ai::ResolvedSecret> &all, const string &caller) {
	if (all.size() == 1) {
		return std::move(all[0]);
	}
	auto found = datazoo_ai::Resolve(
	    context, service.id, string(datazoo_ai::FindService(service.id)->default_origin) + "/", string());
	if (!found.found) {
		Config(caller, string("two or more datazoo_ai secrets for SERVICE '") + service.id + "' (" + Names(all) +
		                   "): name one with llm_secret := '…'");
	}
	return found;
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
	const Service *service = nullptr;
	if (!name.empty()) {
		for (auto &svc : SERVICES) {
			for (auto &s : datazoo_ai::List(context, svc.id)) {
				if (StringUtil::CIEquals(s.name, name)) {
					found = datazoo_ai::Resolve(context, svc.id, string(), s.name);
					service = &svc;
				}
			}
		}
		if (!service) {
			// a datazoo_ai secret of a service without a request path (anthropic, cloudflare, ...): say which
			for (auto &info : datazoo_ai::Services()) {
				for (auto &s : datazoo_ai::List(context, info.id)) {
					if (StringUtil::CIEquals(s.name, name)) {
						Config(caller, "the datazoo_ai secret " + s.name + " is for SERVICE '" + info.id +
						                   "', which LLM extraction does not use; use a secret with SERVICE 'gemini' "
						                   "or 'openai'");
					}
				}
			}
			string names;
			for (auto &svc : SERVICES) {
				auto all = datazoo_ai::List(context, svc.id);
				if (!all.empty()) {
					names += (names.empty() ? "" : "; ") + string("the ") + svc.id + " secrets are " + Names(all);
				}
			}
			Config(caller, "there is no datazoo_ai secret named " + name + (names.empty() ? string() : "; " + names));
		}
		if (!found.found) {
			Config(caller, found.message);
		}
	} else {
		// Without llm_secret the service must be unambiguous: secrets of both services is llm.config, never a guess of
		// which provider may receive the files.
		vector<datazoo_ai::ResolvedSecret> per[2];
		for (size_t i = 0; i < 2; i++) {
			per[i] = datazoo_ai::List(context, SERVICES[i].id);
		}
		if (per[0].empty() && per[1].empty()) {
			Config(caller, "llm := 'fallback' needs a datazoo_ai secret for SERVICE 'gemini' or 'openai', and there is "
			               "none; CREATE TEMPORARY SECRET … (TYPE datazoo_ai, SERVICE 'gemini', API_KEY …) first");
		}
		if (!per[0].empty() && !per[1].empty()) {
			Config(caller, "datazoo_ai secrets for SERVICE 'gemini' (" + Names(per[0]) + ") and 'openai' (" +
			                   Names(per[1]) + "): name the one to send the files to with llm_secret := '…'");
		}
		size_t i = per[0].empty() ? 1 : 0;
		service = &SERVICES[i];
		found = BestOf(context, *service, per[i], caller);
	}
	auto r = make_uniq<LlmSecret>();
	r->name = found.name;
	r->provider_name = service->id;
	r->provider = service->provider;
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
