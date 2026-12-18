#pragma once
// datazoo_ai: one secret type for the API keys of AI services, shared by every DataZooDE DuckDB extension
// (erpl_edi, anofox-decide, ...). Header-only, DuckDB headers only. Whichever extension loads first registers the type
// and its providers; the others find them registered and skip (RegisterIfAbsent), in either load order.
//
//   CREATE SECRET (TYPE datazoo_ai, SERVICE 'gemini', API_KEY '...');                       -- provider config
//   CREATE SECRET (TYPE datazoo_ai, SERVICE 'gemini', SCOPE 'http://127.0.0.1:43123', API_KEY '...');
//   CREATE SECRET (TYPE datazoo_ai, PROVIDER env, SERVICE 'gemini');                        -- reads GEMINI_API_KEY once
//
// SERVICE (required) names the service the key belongs to (case-insensitive, stored lower-case). SCOPE is DuckDB's
// standard scope (URL prefixes): without it the secret belongs to the service's default origin only, so the key never
// follows an endpoint to another host; with it (a self-hosted origin, a loopback replay server) it applies only there.
// API_KEY and ACCOUNT_ID are redacted in duckdb_secrets(). The env provider reads the service's variables once, at
// CREATE; nothing here falls back to the environment implicitly. No message quotes a key, an account id or an
// environment variable's value.

#include "duckdb.hpp"
#include "duckdb/catalog/catalog_transaction.hpp"
#include "duckdb/main/extension/extension_loader.hpp"
#include "duckdb/main/secret/secret.hpp"
#include "duckdb/main/secret/secret_manager.hpp"

#include <algorithm>
#include <cstdlib>

namespace datazoo_ai {

using duckdb::string;
using duckdb::vector;

constexpr const char *kType = "datazoo_ai";

struct ServiceInfo {
	const char *id;             // SERVICE, lower case
	const char *default_origin; // "" = none: the secret needs a SCOPE
	const char *env_key;        // the provider env reads the key from here; "" = no env provider for this service
	const char *env_account;    // ... and the account id from here ("" = none)
};

inline const vector<ServiceInfo> &Services() {
	static const vector<ServiceInfo> services = {
	    {"gemini", "https://generativelanguage.googleapis.com", "GEMINI_API_KEY", ""},
	    {"openai", "https://api.openai.com", "OPENAI_API_KEY", ""},
	    {"anthropic", "https://api.anthropic.com", "ANTHROPIC_API_KEY", ""},
	    {"typesafe", "https://api.typesafe.ai", "TYPESAFE_API_KEY", ""},
	    {"liquid", "https://api.liquid.ai", "LIQUID_API_KEY", ""},
	    {"cloudflare", "https://api.cloudflare.com", "CLOUDFLARE_API_TOKEN", "CLOUDFLARE_ACCOUNT_ID"},
	    {"openrouter", "https://openrouter.ai", "OPENROUTER_API_KEY", ""},
	    {"huggingface", "https://huggingface.co", "HF_TOKEN", ""},
	    {"microsoft", "", "", ""},
	    {"systemone", "", "", ""},
	};
	return services;
}

inline const ServiceInfo *FindService(const string &id) {
	for (auto &s : Services()) {
		if (duckdb::StringUtil::CIEquals(id, s.id)) {
			return &s;
		}
	}
	return nullptr;
}

//! A secret found for a request. `found` false: no secret (or none named so); `message` says why, without any value.
struct ResolvedSecret {
	bool found = false;
	bool ambiguous = false; // two or more secrets match equally well: name one
	string message;
	string name;
	string service;
	string provider; // "config" | "env"
	string api_key;
	string account_id;
	vector<string> scope; // the secret's scope (the default origin when CREATE had none)
};

namespace detail {

inline string Option(duckdb::CreateSecretInput &input, const char *name) {
	auto it = input.options.find(name);
	return it == input.options.end() || it->second.IsNull() ? string() : it->second.ToString();
}

inline string Value(const duckdb::KeyValueSecret &s, const char *key) {
	duckdb::Value v;
	return s.TryGetValue(key, v) && !v.IsNull() ? v.ToString() : string();
}

inline bool HasControl(const string &s) {
	for (unsigned char c : s) {
		if (c < 0x20 || c == 0x7f) {
			return true;
		}
	}
	return false;
}

inline string ServiceList() {
	string list;
	for (auto &s : Services()) {
		list += (list.empty() ? "'" : ", '") + string(s.id) + "'";
	}
	return list;
}

[[noreturn]] inline void Fail(const string &who, const string &message) {
	throw duckdb::InvalidInputException("CREATE SECRET %s (TYPE datazoo_ai): %s", who, message);
}

inline const ServiceInfo &CheckService(duckdb::CreateSecretInput &input, const string &who) {
	auto service = Option(input, "service");
	if (service.empty()) {
		Fail(who, "SERVICE is required, one of " + ServiceList());
	}
	auto *info = FindService(service);
	if (!info) {
		Fail(who, "SERVICE '" + service + "' is not a known service; use one of " + ServiceList());
	}
	return *info;
}

//! The secret's scope: SCOPE as given (each an http:// or https:// URL prefix), else the service's default origin.
inline vector<string> Scope(duckdb::CreateSecretInput &input, const ServiceInfo &info, const string &who) {
	auto scope = input.scope;
	for (auto &prefix : scope) {
		bool url = duckdb::StringUtil::StartsWith(prefix, "https://") || duckdb::StringUtil::StartsWith(prefix, "http://");
		if (!url || HasControl(prefix) || prefix.find(' ') != string::npos || prefix.find('@') != string::npos) {
			Fail(who, "SCOPE must be http:// or https:// URL prefixes (an origin, optionally with a path), without "
			          "user info or spaces, e.g. SCOPE 'http://127.0.0.1:8080'");
		}
	}
	if (scope.empty()) {
		if (!*info.default_origin) {
			Fail(who, string("SERVICE '") + info.id + "' has no default origin, so the secret needs a SCOPE (the origin "
			                                          "of your endpoint, e.g. SCOPE 'https://llm.example.com')");
		}
		scope.push_back(info.default_origin);
	}
	return scope;
}

inline duckdb::unique_ptr<duckdb::BaseSecret> Make(duckdb::CreateSecretInput &input, const ServiceInfo &info,
                                                    vector<string> scope, const string &key, const string &account) {
	auto secret = duckdb::make_uniq<duckdb::KeyValueSecret>(scope, input.type, input.provider, input.name);
	secret->secret_map["service"] = duckdb::Value(info.id);
	secret->secret_map["api_key"] = duckdb::Value(key);
	if (!account.empty()) {
		secret->secret_map["account_id"] = duckdb::Value(account);
	}
	secret->redact_keys = {"api_key", "account_id"};
	return std::move(secret);
}

inline void CheckAccount(const ServiceInfo &info, const string &account, const string &who) {
	if (!account.empty() && string(info.id) != "cloudflare") {
		Fail(who, "ACCOUNT_ID only applies to SERVICE 'cloudflare'");
	}
	if (HasControl(account)) {
		Fail(who, "ACCOUNT_ID contains a control character such as a line break");
	}
}

inline duckdb::unique_ptr<duckdb::BaseSecret> CreateFromConfig(duckdb::ClientContext &, duckdb::CreateSecretInput &input) {
	auto who = input.name.GetIdentifierName();
	auto &info = CheckService(input, who);
	auto key = Option(input, "api_key");
	if (key.empty()) {
		Fail(who, string("API_KEY is required for SERVICE '") + info.id + "'" +
		              (*info.env_key ? string("; or CREATE SECRET (TYPE datazoo_ai, PROVIDER env, SERVICE '") + info.id +
		                                   "') to read " + info.env_key
		                             : string()));
	}
	if (HasControl(key)) {
		Fail(who, "API_KEY contains a control character such as a line break; copy the key again without it");
	}
	auto account = Option(input, "account_id");
	CheckAccount(info, account, who);
	return Make(input, info, Scope(input, info, who), key, account);
}

inline duckdb::unique_ptr<duckdb::BaseSecret> CreateFromEnv(duckdb::ClientContext &, duckdb::CreateSecretInput &input) {
	auto who = input.name.GetIdentifierName();
	auto &info = CheckService(input, who);
	if (!*info.env_key) {
		Fail(who, string("SERVICE '") + info.id + "' has no environment variable; use PROVIDER config with API_KEY");
	}
	auto read = [&](const char *var) {
		const char *v = std::getenv(var);
		if (!v || !*v) {
			Fail(who, string("PROVIDER env reads ") + var + ", and it is not set or empty");
		}
		string value(v);
		if (HasControl(value)) {
			Fail(who, string(var) + " contains a control character such as a line break");
		}
		return value;
	};
	auto key = read(info.env_key);
	auto account = Option(input, "account_id");
	if (account.empty() && *info.env_account) {
		account = read(info.env_account);
	}
	CheckAccount(info, account, who);
	return Make(input, info, Scope(input, info, who), key, account);
}

inline ResolvedSecret FromEntry(const duckdb::KeyValueSecret &s) {
	ResolvedSecret r;
	r.found = true;
	r.name = s.GetName().GetIdentifierName();
	r.service = Value(s, "service");
	r.provider = s.GetProvider().GetIdentifierName();
	r.api_key = Value(s, "api_key");
	r.account_id = Value(s, "account_id");
	r.scope = s.GetScope();
	return r;
}

} // namespace detail

//! Registers the type and its providers config and env, each only if it is not registered yet (another DataZooDE
//! extension may have done it). Never throws for an existing registration.
inline void RegisterIfAbsent(duckdb::ExtensionLoader &loader) {
	auto &manager = duckdb::SecretManager::Get(loader.GetDatabaseInstance());
	bool has_type = false;
	for (auto &t : manager.AllSecretTypes()) {
		has_type = has_type || duckdb::StringUtil::CIEquals(t.name.GetIdentifierName(), kType);
	}
	if (!has_type) {
		duckdb::SecretType type;
		type.name = kType;
		type.deserializer = duckdb::KeyValueSecret::Deserialize<duckdb::KeyValueSecret>;
		type.default_provider = "config";
		try {
			manager.RegisterSecretType(type);
		} catch (std::exception &) { // registered meanwhile by another extension: theirs serves
		}
	}
	for (auto *provider : {"config", "env"}) {
		duckdb::CreateSecretFunction f;
		f.secret_type = kType;
		f.provider = provider;
		f.function = string(provider) == "config" ? detail::CreateFromConfig : detail::CreateFromEnv;
		f.named_parameters["service"] = duckdb::LogicalType::VARCHAR;
		f.named_parameters["account_id"] = duckdb::LogicalType::VARCHAR;
		if (string(provider) == "config") {
			f.named_parameters["api_key"] = duckdb::LogicalType::VARCHAR;
		}
		manager.RegisterSecretFunction(std::move(f), duckdb::OnCreateConflict::IGNORE_ON_CONFLICT);
	}
}

//! Every datazoo_ai secret of `service`, sorted by name.
inline vector<ResolvedSecret> List(duckdb::ClientContext &context, const string &service) {
	auto &manager = duckdb::SecretManager::Get(context);
	auto transaction = duckdb::CatalogTransaction::GetSystemCatalogTransaction(context);
	vector<ResolvedSecret> out;
	for (auto &entry : manager.AllSecrets(transaction)) {
		if (!entry.secret || !duckdb::StringUtil::CIEquals(entry.secret->GetType().GetIdentifierName(), kType)) {
			continue;
		}
		auto &kv = entry.secret->Cast<duckdb::KeyValueSecret>();
		if (duckdb::StringUtil::CIEquals(detail::Value(kv, "service"), service)) {
			out.push_back(detail::FromEntry(kv));
		}
	}
	std::sort(out.begin(), out.end(), [](const ResolvedSecret &a, const ResolvedSecret &b) { return a.name < b.name; });
	return out;
}

//! The secret for a request to `url` of `service`. With `secret_name`: that secret, which must be of the service (and,
//! when `url` is not empty, cover it). Without: the secret of the service whose scope is the longest prefix of `url`
//! (DuckDB's BaseSecret::MatchScore, the rule of SecretManager::LookupSecret, filtered by SERVICE); a tie is
//! `ambiguous`. `found` false with a `message` otherwise. Copies the key: keep the result short-lived.
inline ResolvedSecret Resolve(duckdb::ClientContext &context, const string &service, const string &url,
                              const string &secret_name) {
	auto &manager = duckdb::SecretManager::Get(context);
	auto transaction = duckdb::CatalogTransaction::GetSystemCatalogTransaction(context);
	ResolvedSecret none;
	int64_t best = duckdb::NumericLimits<int64_t>::Minimum();
	vector<const duckdb::KeyValueSecret *> best_secrets;
	auto entries = manager.AllSecrets(transaction);
	for (auto &entry : entries) {
		if (!entry.secret || !duckdb::StringUtil::CIEquals(entry.secret->GetType().GetIdentifierName(), kType)) {
			continue;
		}
		auto &kv = entry.secret->Cast<duckdb::KeyValueSecret>();
		if (!secret_name.empty()) {
			if (!duckdb::StringUtil::CIEquals(kv.GetName().GetIdentifierName(), secret_name)) {
				continue;
			}
			if (!duckdb::StringUtil::CIEquals(detail::Value(kv, "service"), service)) {
				none.message = "the datazoo_ai secret " + secret_name + " is for SERVICE '" +
				               detail::Value(kv, "service") + "', not '" + service + "'";
				return none;
			}
			if (!url.empty() && kv.MatchScore(url) == duckdb::NumericLimits<int64_t>::Minimum()) {
				none.message = "the datazoo_ai secret " + secret_name + " does not cover " + url + " (its SCOPE)";
				return none;
			}
			return detail::FromEntry(kv);
		}
		if (!duckdb::StringUtil::CIEquals(detail::Value(kv, "service"), service)) {
			continue;
		}
		auto score = kv.MatchScore(url);
		if (score == duckdb::NumericLimits<int64_t>::Minimum() || score < best) {
			continue;
		}
		if (score > best) {
			best = score;
			best_secrets.clear();
		}
		best_secrets.push_back(&kv);
	}
	if (!secret_name.empty()) {
		none.message = "there is no datazoo_ai secret named " + secret_name;
		return none;
	}
	if (best_secrets.empty()) {
		none.message = "there is no datazoo_ai secret for SERVICE '" + service + "' whose SCOPE covers " + url;
		return none;
	}
	if (best_secrets.size() > 1) {
		vector<string> names;
		for (auto *s : best_secrets) {
			names.push_back(s->GetName().GetIdentifierName());
		}
		std::sort(names.begin(), names.end());
		none.ambiguous = true;
		none.message = "the datazoo_ai secrets " + duckdb::StringUtil::Join(names, ", ") + " cover " + url +
		               " equally well";
		return none;
	}
	return detail::FromEntry(*best_secrets[0]);
}

} // namespace datazoo_ai
