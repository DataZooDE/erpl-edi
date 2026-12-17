// LLM extraction, the DuckDB layer (ADR 0010 decisions 1, 4, 5, 8, 9): the llm* arguments, the provider call over
// httplib + OpenSSL, deadlines, retries and interrupts, and the extraction column. The secret is in
// register_llm_secret.cpp, the hook in register_read.cpp (ParseFile), request and response in the core (edi_llm).
//
// The key goes into the x-goog-api-key header and nowhere else. Every error is a fixed text per HTTP status, transport
// error or provider error code; a response body is never quoted, and any message is scrubbed of the key once more.

// httplib with OpenSSL first, as in posthog-telemetry/src/telemetry.cpp (the same macros: one definition of its
// inline functions across both translation units).
#include <openssl/ssl.h>
#define CPPHTTPLIB_OPENSSL_SUPPORT
#include "httplib.hpp"

#include "edi_llm_sql.hpp"
#include "edi_llm_secret.hpp"

#include "duckdb/common/error_data.hpp"
#include "duckdb/main/config.hpp"
#include "duckdb/main/http/http_util.hpp"
#include "duckdb/main/settings.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <thread>

namespace duckdb {

namespace http = duckdb_httplib_openssl;
using Clock = std::chrono::steady_clock;

struct LlmSession {
	unique_ptr<LlmSecret> secret;
	string model;      // llm_model or the release's default
	string schema;     // the provider dialect's response schema
	string ca_bundle;  // https: the PEM bundle used ("" = the platform store through httplib)
	string proxy_host; // https only; loopback never goes through a proxy
	idx_t proxy_port = 0;
	string proxy_user, proxy_password;
	~LlmSession() {
		if (!proxy_password.empty()) {
			OPENSSL_cleanse(&proxy_password[0], proxy_password.size());
		}
	}
};

namespace {

constexpr int kMaxRetries = 3;      // decision 8: at most 3 retries
constexpr double kConnectCap = 10;  // seconds, decision 8
constexpr double kMaxRetryAfter = 86400;

// ---- arguments ------------------------------------------------------------------------------------------------------

[[noreturn]] void Config(const string &caller, const string &message) {
	throw BinderException("%s: %s [llm.config]", caller, message);
}

} // namespace

bool IsLlmOption(const string &key) {
	return key == "llm" || key == "llm_secret" || key == "llm_model" || key == "llm_input" ||
	       key == "llm_concurrency" || key == "llm_timeout";
}

void LlmParseOption(const string &caller, const string &key, const Value &value, LlmOptions &o) {
	if (key == "llm") {
		o.mode = StringUtil::Lower(value.ToString());
		if (o.mode != "off" && o.mode != "fallback") {
			Config(caller, "llm is 'off' (the default) or 'fallback'");
		}
	} else if (key == "llm_secret") {
		o.secret = value.ToString();
		if (o.secret.empty()) {
			Config(caller, "llm_secret names a datazoo_ai secret; leave it out to use the only one for SERVICE 'gemini'");
		}
	} else if (key == "llm_model") {
		o.model = value.ToString();
		try {
			edi::llm::GeminiPath(o.model); // the model id shape, never quoted back
		} catch (edi::EdiError &e) {
			Config(caller, "llm_model: must be 1 to 64 letters, digits, '.', '_' or '-'");
		}
	} else if (key == "llm_input") {
		o.input = StringUtil::Lower(value.ToString());
		if (o.input == "images") {
			Config(caller, "llm_input := 'images' is not available yet; use 'pdf' (the default)");
		}
		if (o.input != "pdf") {
			Config(caller, "llm_input is 'pdf' (the default)");
		}
	} else if (key == "llm_concurrency") {
		auto v = value.GetValue<int64_t>();
		if (v < 1 || v > 32) {
			Config(caller, "llm_concurrency is 1 to 32 (default 4)");
		}
		o.concurrency = static_cast<idx_t>(v);
	} else if (key == "llm_timeout") {
		auto v = value.GetValue<double>();
		if (!(v > 0) || v > 86400) {
			Config(caller, "llm_timeout is a number of seconds per file, more than 0 and at most 86400 (default 300)");
		}
		o.timeout = v;
	}
}

void LlmBindCheck(ClientContext &context, const string &caller, const string &format, const LlmOptions &o) {
	if (!o.Enabled()) {
		return;
	}
	if (format != "auto") {
		Config(caller, "format := '" + format +
		                   "' asserts an embedded e-invoice, llm := 'fallback' reads PDFs without one: use one of them");
	}
	unique_ptr<LlmSecret> secret;
	try {
		secret = ResolveLlmSecret(context, o.secret, caller, false);
	} catch (InvalidInputException &e) { // a bind error, never a row (decision 1)
		throw BinderException(ErrorData(e).RawMessage());
	}
	if (secret->provider != edi::llm::Provider::Gemini) {
		Config(caller, "datazoo_ai secret " + secret->name + ": SERVICE '" + secret->provider_name +
		                   "' is not available yet; use SERVICE 'gemini'");
	}
}

namespace {

// ---- TLS roots and proxy (decision 4) -------------------------------------------------------------------------------

bool IsFile(const string &path) {
	std::ifstream f(path, std::ios::binary);
	return f.good();
}

//! The PEM bundle for https: SSL_CERT_FILE, then the usual locations of the Linux distributions, Alpine, the BSDs and
//! macOS (/etc/ssl/cert.pem). "" on Windows without SSL_CERT_FILE: httplib loads the ROOT and CA system stores.
string FindCaBundle() {
	const char *env = std::getenv("SSL_CERT_FILE");
	if (env && *env && IsFile(env)) {
		return env;
	}
#ifdef _WIN32
	return string();
#else
	static const char *const probes[] = {
	    "/etc/ssl/certs/ca-certificates.crt",                // Debian, Ubuntu, Arch, Gentoo
	    "/etc/pki/tls/certs/ca-bundle.crt",                  // Fedora, RHEL, CentOS
	    "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem", // RHEL 7+
	    "/etc/ssl/ca-bundle.pem",                            // openSUSE
	    "/etc/pki/tls/cacert.pem",                           // OpenELEC
	    "/etc/ssl/cert.pem",                                 // Alpine, macOS, the BSDs
	    "/usr/local/etc/openssl/cert.pem",                   // Homebrew
	    "/usr/local/share/certs/ca-root-nss.crt",            // FreeBSD
	};
	for (auto *p : probes) {
		if (IsFile(p)) {
			return p;
		}
	}
	return string();
#endif
}

// ---- errors ---------------------------------------------------------------------------------------------------------

string Scrub(string message, const string &key) {
	if (key.size() >= 4) {
		for (auto pos = message.find(key); pos != string::npos; pos = message.find(key, pos + 3)) {
			message.replace(pos, key.size(), "***");
		}
	}
	return message;
}

[[noreturn]] void Fail(const LlmSession &s, const char *rule, const string &message) {
	edi::Diagnostic d;
	d.kind = edi::DiagKind::Llm;
	d.severity = edi::Severity::Error;
	d.rule = rule;
	d.message = Scrub(message, s.secret->api_key);
	throw edi::EdiError(std::move(d));
}

//! Sleeps until `until`, polling the query's interrupt every 100 ms.
void Sleep(ClientContext &context, Clock::time_point until) {
	while (Clock::now() < until) {
		if (context.IsInterrupted()) {
			throw InterruptException();
		}
		auto step = std::min<Clock::duration>(std::chrono::milliseconds(100), until - Clock::now());
		if (step.count() > 0) {
			std::this_thread::sleep_for(step);
		}
	}
	if (context.IsInterrupted()) {
		throw InterruptException();
	}
}

// ---- one request ----------------------------------------------------------------------------------------------------

struct Reply {
	bool answered = false; // a status line and headers arrived, and the body was read
	http::Error error = http::Error::Success;
	int status = 0;
	string body;
	string retry_after;
	bool too_large = false, compressed = false, interrupted = false, timed_out = false;
};

//! Calls stop() on the client when the query is interrupted or the file's deadline passes (decision 4: a watcher that
//! polls every 100 ms). Joined on destruction, also when the request throws.
class Watcher {
public:
	Watcher(ClientContext &context, http::ClientImpl &client, Clock::time_point deadline, Reply &reply)
	    : thread_([this, &context, &client, deadline, &reply] {
		      std::unique_lock<std::mutex> lock(mutex_);
		      while (!done_) {
			      cv_.wait_for(lock, std::chrono::milliseconds(100));
			      if (done_) {
				      break;
			      }
			      if (context.IsInterrupted()) {
				      reply.interrupted = true;
				      client.stop();
				      break;
			      }
			      if (Clock::now() >= deadline) {
				      reply.timed_out = true;
				      client.stop();
				      break;
			      }
		      }
	      }) {
	}
	~Watcher() {
		{
			std::lock_guard<std::mutex> lock(mutex_);
			done_ = true;
		}
		cv_.notify_all();
		thread_.join();
	}

private:
	std::mutex mutex_;
	std::condition_variable cv_;
	bool done_ = false;
	std::thread thread_;
};

string HostForSocket(const string &host) { // "[::1]" -> "::1"
	return host.size() > 2 && host.front() == '[' && host.back() == ']' ? host.substr(1, host.size() - 2) : host;
}

Reply Post(ClientContext &context, const LlmSession &s, const string &path, const string &body,
           Clock::time_point deadline) {
	auto &e = s.secret->endpoint;
	std::unique_ptr<http::ClientImpl> client;
	if (e.scheme == "https") {
		auto ssl = std::unique_ptr<http::SSLClient>(new http::SSLClient(HostForSocket(e.host), e.port));
		ssl->enable_server_certificate_verification(true);
		ssl->enable_server_hostname_verification(true);
		if (!s.ca_bundle.empty()) {
			ssl->set_ca_cert_path(s.ca_bundle);
		}
		client = std::move(ssl);
		if (!s.proxy_host.empty()) {
			client->set_proxy(s.proxy_host, static_cast<int>(s.proxy_port));
			if (!s.proxy_user.empty()) {
				client->set_proxy_basic_auth(s.proxy_user, s.proxy_password);
			}
		}
	} else { // plain http only to the validated loopback endpoint (ParseEndpoint)
		client = std::unique_ptr<http::ClientImpl>(new http::ClientImpl(HostForSocket(e.host), e.port));
	}
	auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
	auto connect = std::min<std::chrono::milliseconds>(left, std::chrono::milliseconds(int64_t(kConnectCap * 1000)));
	client->set_connection_timeout(std::max<std::chrono::milliseconds>(connect, std::chrono::milliseconds(1)));
	client->set_read_timeout(std::max<std::chrono::milliseconds>(left, std::chrono::milliseconds(1)));
	client->set_write_timeout(std::max<std::chrono::milliseconds>(left, std::chrono::milliseconds(1)));
	client->set_follow_location(false); // never: a redirect is an error (decision 4)
	client->set_keep_alive(false);
	client->set_decompress(false);

	Reply reply;
	http::Request req;
	req.method = "POST";
	req.path = e.base_path + path;
	req.headers = {{"x-goog-api-key", s.secret->api_key},
	               {"Content-Type", "application/json"},
	               {"Accept", "application/json"},
	               {"Accept-Encoding", "identity"},
	               {"User-Agent", "erpl_edi"}};
	req.body = body;
	req.response_handler = [&reply](const http::Response &r) {
		reply.status = r.status;
		auto encoding = StringUtil::Lower(r.get_header_value("Content-Encoding"));
		StringUtil::Trim(encoding);
		if (!encoding.empty() && encoding != "identity") {
			reply.compressed = true;
			return false;
		}
		if (r.has_header("Content-Length") && r.get_header_value_u64("Content-Length") > edi::llm::kMaxResponseBytes) {
			reply.too_large = true;
			return false;
		}
		reply.retry_after = r.get_header_value("Retry-After");
		return true;
	};
	req.content_receiver = [&reply](const char *data, size_t n, size_t, size_t) {
		if (reply.body.size() + n > edi::llm::kMaxResponseBytes) {
			reply.too_large = true;
			return false;
		}
		reply.body.append(data, n);
		return true;
	};
	http::Response res;
	http::Error error = http::Error::Success;
	bool ok;
	{
		Watcher watcher(context, *client, deadline, reply);
		ok = client->send(req, res, error);
	}
	reply.answered = ok;
	reply.error = error;
	if (ok) {
		reply.status = res.status;
	}
	return reply;
}

//! A fixed text per transport error (httplib's own names are fixed texts, too).
string TransportMessage(const LlmSession &s, http::Error error) {
	auto where = s.secret->endpoint.Origin();
	switch (error) {
	case http::Error::SSLServerVerification:
	case http::Error::SSLServerHostnameVerification:
		return "the TLS certificate of " + where + " could not be verified (CA bundle: " +
		       (s.ca_bundle.empty() ? string("the platform default") : s.ca_bundle) +
		       "); point SSL_CERT_FILE at a PEM bundle of the trusted roots";
	case http::Error::SSLLoadingCerts:
		return "the CA bundle " + s.ca_bundle + " could not be loaded; point SSL_CERT_FILE at a PEM bundle";
	case http::Error::ConnectionTimeout:
		return "no connection to " + where + " within " + std::to_string(int(kConnectCap)) + " s";
	case http::Error::ProxyConnection:
		return "the proxy (http_proxy) could not be reached or refused the connection to " + where;
	default:
		return "the request to " + where + " failed: " + http::to_string(error);
	}
}

bool Retryable(int status) {
	return status == 429 || status == 500 || status == 502 || status == 503 || status == 504;
}

//! Google's canonical error codes (google.rpc.Code): the one part of an error body that may be named.
const char *const kGoogleCodes[] = {"INVALID_ARGUMENT", "FAILED_PRECONDITION", "OUT_OF_RANGE", "UNAUTHENTICATED",
                                    "PERMISSION_DENIED", "NOT_FOUND",          "RESOURCE_EXHAUSTED", "INTERNAL",
                                    "UNAVAILABLE",      "DEADLINE_EXCEEDED",   "UNIMPLEMENTED",      nullptr};

//! The google.rpc status word and whether a detail says the key is invalid, from an error body. Never throws.
string GoogleCode(const string &body, bool &key_invalid) {
	key_invalid = false;
	try {
		edi::ParseContext ctx;
		auto json = edi::llm::ParseJson(edi::ByteView(body), ctx);
		auto *err = json.Get("error");
		if (!err) {
			return string();
		}
		if (auto *details = err->Get("details")) {
			for (auto &d : details->items) {
				auto *reason = d.Get("reason");
				key_invalid |= reason && reason->type == edi::llm::JsonValue::String && reason->text == "API_KEY_INVALID";
			}
		}
		auto *status = err->Get("status");
		if (status && status->type == edi::llm::JsonValue::String) {
			for (auto c = kGoogleCodes; *c; c++) {
				if (status->text == *c) {
					return *c;
				}
			}
		}
	} catch (std::exception &) {
	}
	return string();
}

[[noreturn]] void FailStatus(const LlmSession &s, const Reply &r) {
	auto code = std::to_string(r.status);
	bool key_invalid = false;
	auto word = GoogleCode(r.body, key_invalid);
	auto status = "HTTP " + code + (word.empty() ? "" : " " + word);
	if (r.status >= 300 && r.status < 400) {
		Fail(s, "llm.http", "the provider answered with a redirect (" + status + "); redirects are never followed");
	}
	if (r.status == 401 || key_invalid) {
		Fail(s, "llm.auth", "the provider refused the API key (" + status + "); check the datazoo_ai secret " + s.secret->name);
	}
	if (r.status == 403) {
		Fail(s, "llm.auth", "the API key of the datazoo_ai secret " + s.secret->name +
		                        " may not use this API or model (" + status + ")");
	}
	if (r.status == 404) {
		Fail(s, "llm.http", "the provider does not know the model " + s.model + " (" + status +
		                        "); check llm_model");
	}
	if (r.status == 413) {
		Fail(s, "llm.limit", "the request is larger than the provider accepts (" + status + ")");
	}
	if (r.status == 400) {
		Fail(s, "llm.http", "the provider rejected the request (" + status + ")");
	}
	Fail(s, "llm.http", "unexpected answer from the provider (" + status + ")");
}

bool ParseRetryAfter(const string &text, double &seconds) {
	auto t = text;
	StringUtil::Trim(t);
	if (t.empty() || t.size() > 9 || t.find_first_not_of("0123456789") != string::npos) {
		return false; // an HTTP-date: use the backoff
	}
	seconds = std::min<double>(std::stod(t), kMaxRetryAfter);
	return true;
}

} // namespace

shared_ptr<const LlmSession> LlmResolve(ClientContext &context, const string &caller, const LlmOptions &o) {
	auto s = make_shared_ptr<LlmSession>();
	s->secret = ResolveLlmSecret(context, o.secret, caller, true);
	if (s->secret->provider != edi::llm::Provider::Gemini) {
		throw InvalidInputException("%s: datazoo_ai secret %s: SERVICE '%s' is not available yet; use SERVICE "
		                            "'gemini' [llm.config]",
		                            caller, s->secret->name, s->secret->provider_name);
	}
	s->model = o.model.empty() ? string(edi::llm::kDefaultGeminiModel) : o.model;
	s->schema = edi::llm::GeminiResponseSchema();
	if (s->secret->endpoint.scheme == "https") {
		s->ca_bundle = FindCaBundle();
		auto proxy = DBConfig::GetConfig(context).options.http_proxy;
		if (!proxy.empty()) {
			HTTPUtil::ParseHTTPProxyHost(proxy, s->proxy_host, s->proxy_port);
			s->proxy_user = Settings::Get<HTTPProxyUsernameSetting>(context);
			s->proxy_password = Settings::Get<HTTPProxyPasswordSetting>(context);
		}
	}
	return std::move(s);
}

edi::llm::Extraction LlmExtract(ClientContext &context, const LlmSession &s, const LlmOptions &o, const string &pdf) {
	auto deadline = Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(o.timeout));
	string path, body;
	try {
		path = edi::llm::GeminiPath(s.model);
		body = edi::llm::GeminiRequestBody(edi::ByteView(pdf), edi::llm::PromptV1(), s.schema);
	} catch (edi::EdiError &e) {
		Fail(s, e.diag.rule.c_str(), e.diag.message);
	}
	for (int attempt = 0;; attempt++) {
		if (context.IsInterrupted()) {
			throw InterruptException();
		}
		if (Clock::now() >= deadline) {
			Fail(s, "llm.timeout", "no complete answer within llm_timeout");
		}
		auto r = Post(context, s, path, body, deadline);
		if (r.interrupted || context.IsInterrupted()) {
			throw InterruptException();
		}
		if (r.timed_out || (!r.answered && Clock::now() >= deadline)) {
			Fail(s, "llm.timeout", "no complete answer within llm_timeout (" + std::to_string(attempt + 1) +
			                           (attempt ? " attempts)" : " attempt)"));
		}
		if (r.compressed) {
			Fail(s, "llm.http", "the provider sent a compressed answer, which is refused");
		}
		if (r.too_large) {
			Fail(s, "llm.limit", "the provider's answer is larger than " +
			                         std::to_string(edi::llm::kMaxResponseBytes >> 20) + " MiB");
		}
		auto backoff = std::chrono::duration<double>(double(1 << attempt)); // 1, 2, 4 s
		if (!r.answered) {
			// a connection reset (read or write failed) is retried; the rest fails now
			bool retry = r.error == http::Error::Read || r.error == http::Error::Write;
			if (retry && attempt < kMaxRetries && Clock::now() + backoff < deadline) {
				Sleep(context, Clock::now() + std::chrono::duration_cast<Clock::duration>(backoff));
				continue;
			}
			Fail(s, "llm.http", TransportMessage(s, r.error));
		}
		if (r.status >= 200 && r.status < 300) {
			edi::ParseContext ctx;
			ctx.SetCancelCheck([&context] { return context.IsInterrupted(); });
			try {
				return edi::llm::ParseGeminiResponse(edi::ByteView(r.body), ctx);
			} catch (edi::EdiError &e) {
				if (e.diag.rule == "limit.cancelled") {
					throw InterruptException();
				}
				e.diag.message = Scrub(e.diag.message, s.secret->api_key);
				throw;
			}
		}
		if (Retryable(r.status)) {
			const char *rule = r.status == 429 ? "llm.rate_limit" : "llm.http";
			auto what = r.status == 429 ? string("the provider limits the rate (HTTP 429)")
			                            : "the provider failed (HTTP " + std::to_string(r.status) + ")";
			if (attempt >= kMaxRetries) {
				Fail(s, rule, what + " " + std::to_string(attempt + 1) + " times; try later or lower llm_concurrency");
			}
			double wait = backoff.count();
			bool asked = ParseRetryAfter(r.retry_after, wait);
			auto until = Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(wait));
			if (until >= deadline) {
				Fail(s, rule,
				     what + (asked ? ", and the wait it asks for (Retry-After " + std::to_string(int64_t(wait)) +
				                         " s) passes llm_timeout"
				                   : ", and the next attempt would pass llm_timeout"));
			}
			Sleep(context, until);
			continue;
		}
		FailStatus(s, r);
	}
}

LogicalType ExtractionType() {
	child_list_t<LogicalType> s {{"method", LogicalType::VARCHAR},
	                             {"provider", LogicalType::VARCHAR},
	                             {"model", LogicalType::VARCHAR},
	                             {"prompt_version", LogicalType::VARCHAR},
	                             {"confidence", LogicalType::DOUBLE},
	                             {"field_confidence", LogicalType::MAP(LogicalType::VARCHAR, LogicalType::DOUBLE)}};
	return LogicalType::STRUCT(std::move(s));
}

Value ExtractionValue(const LlmSession &s) {
	return Value::STRUCT({{"method", Value("llm")},
	                      {"provider", Value(s.secret->provider_name)},
	                      {"model", Value(s.model)},
	                      {"prompt_version", Value(edi::llm::kPromptVersion)},
	                      {"confidence", Value(LogicalType::DOUBLE)},
	                      {"field_confidence", Value(LogicalType::MAP(LogicalType::VARCHAR, LogicalType::DOUBLE))}});
}

} // namespace duckdb
