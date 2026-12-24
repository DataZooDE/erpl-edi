// LLM extraction, the DuckDB layer (ADR 0010 decisions 1, 4, 5, 8, 9): the llm* arguments, the provider call over
// datazoo-http, and the extraction column. The secret is in register_llm_secret.cpp, the hook in register_read.cpp
// (ParseFile), request and response in the core (edi_llm).
//
// The key goes into the provider's auth header (Gemini x-goog-api-key, OpenAI Authorization: Bearer) and nowhere
// else. One transport for both providers; only the request body, path, auth header and response envelope differ.
// Every error is a fixed text per HTTP status, transport error or provider error code; a response body is never
// quoted, and any message is scrubbed of the key once more.

#include "edi_llm_sql.hpp"
#include "edi_llm_secret.hpp"
#include "erpl_edi_rs.h"
#include "edi_files.hpp"
#include "edi_raw.hpp"

#include "datazoo/http/exchange.hpp"
#include "datazoo/http/httplib_transport.hpp"
#include "datazoo/http_duckdb/query.hpp"
#include "datazoo/oauth2/provider.hpp"

#include "duckdb/common/error_data.hpp"
#include "duckdb/logging/logger.hpp"
#include "duckdb/main/config.hpp"
#include "duckdb/main/http/http_util.hpp"
#include "duckdb/main/settings.hpp"

#ifndef _WIN32
#include <pthread.h>
#endif
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <mutex>

namespace duckdb {

namespace http = datazoo::http;
using Clock = std::chrono::steady_clock;

struct LlmSession {
	unique_ptr<LlmSecret> secret;
	string model;      // llm_model or the release's default
	string schema;     // the provider dialect's response schema
	http::Origin origin;
	unique_ptr<http::Transport> transport;
	http::SharedGovernor *governor = nullptr; // the process's, for this origin, key and model
	http::Redactor secrets;                   // what no message and no log entry may contain
	bool proxied = false;                     // https only; loopback never goes through a proxy
	string helper_dir; // the guarded helper's directory for the text layer and page images
	string helper_error; // why there is none (HelperDir's message): every PDF is then llm.inspect, nothing is sent

	// Per scan (crew review F6): the first request goes alone; until a provider answered one, the other files wait for
	// it. After an llm.auth, llm.model or llm.quota answer every later file of the scan fails at once with that rule,
	// nothing more is sent.
	enum class Probe { Open, Probing, Answered };
	mutable std::mutex mutex;
	mutable std::condition_variable cv;
	mutable Probe probe = Probe::Open;
	mutable string tripped; // the rule that stops the scan, "" while none did
};

namespace {

constexpr int kMaxRetries = 3;      // decision 8: at most 3 retries
constexpr std::chrono::seconds kConnectCap {10};
constexpr std::chrono::hours kMaxRetryAfter {24};

// ---- arguments ------------------------------------------------------------------------------------------------------

[[noreturn]] void Config(const string &caller, const string &message) {
	throw BinderException("%s: %s [llm.config]", caller, message);
}

} // namespace

bool IsLlmOption(const string &key) {
	return key == "llm" || key == "llm_secret" || key == "llm_model" || key == "llm_input" ||
	       key == "llm_concurrency" || key == "llm_timeout" || key == "llm_max_pages" || key == "llm_min_confidence";
}

void LlmParseOption(const string &caller, const string &key, const Value &value, LlmOptions &o) {
	if (key != "llm") {
		o.given.push_back(key); // F8: named when llm := 'fallback' is missing
	}
	if (key == "llm") {
		o.mode = StringUtil::Lower(value.ToString());
		if (o.mode != "off" && o.mode != "fallback") {
			Config(caller, "llm is 'off' (the default) or 'fallback'");
		}
	} else if (key == "llm_secret") {
		o.secret = value.ToString();
		if (o.secret.empty()) {
			Config(caller, "llm_secret names a datazoo_ai secret; leave it out to use the only one for SERVICE 'gemini' or "
			               "'openai'");
		}
	} else if (key == "llm_model") {
		o.model = value.ToString();
		try {
			edi::llm::CheckModelId(o.model); // the model id shape, never quoted back
		} catch (edi::EdiError &e) {
			Config(caller, "llm_model: must be 1 to 64 letters, digits, '.', '_' or '-'");
		}
	} else if (key == "llm_input") {
		o.input = StringUtil::Lower(value.ToString());
		if (o.input != "pdf" && o.input != "images") {
			Config(caller, "llm_input is 'pdf' (the default: the whole file) or 'images' (page images plus the text layer)");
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
	} else if (key == "llm_max_pages") {
		auto v = value.GetValue<int64_t>();
		if (v < 1 || v > 1000) {
			Config(caller, "llm_max_pages is 1 to 1000 (default 20)");
		}
		o.max_pages = static_cast<idx_t>(v);
	} else if (key == "llm_min_confidence") {
		auto v = value.GetValue<double>();
		if (!(v >= 0 && v <= 1)) {
			Config(caller, "llm_min_confidence is a number from 0 to 1 (default 0.8)");
		}
		o.min_confidence = v;
	}
}

void LlmBindCheck(ClientContext &context, const string &caller, const string &format, const LlmOptions &o) {
	if (!o.Enabled()) {
		if (!o.given.empty()) { // never silently ignored: the user believes the LLM ran (crew review F8)
			Config(caller, o.given[0] + " has no effect without llm := 'fallback'");
		}
		return;
	}
	if (format != "auto") {
		Config(caller, "format := '" + format +
		                   "' asserts an embedded e-invoice, llm := 'fallback' reads PDFs without one: use one of them");
	}
	try {
		ResolveLlmSecret(context, o.secret, caller, false);
	} catch (InvalidInputException &e) { // a bind error, never a row (decision 1)
		throw BinderException(ErrorData(e).RawMessage());
	}
}

namespace {

// ---- the way to the provider (decision 4) ---------------------------------------------------------------------------

//! The PEM text of SSL_CERT_FILE; "" without the variable or without such a file: the system's roots. A file that is
//! there and empty gives a line end, which is no certificate and thus an error: never other roots than the user named.
string TrustedRoots() {
	const char *path = std::getenv("SSL_CERT_FILE");
	if (!path || !*path) {
		return string();
	}
	std::ifstream file(path, std::ios::binary);
	if (!file.good()) {
		return string();
	}
	return string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()) + "\n";
}

//! How many requests at a time and when, for one origin, key and model, as both providers limit by model. One for the
//! process: a pause that a provider asked for outlives the scan. The limit of a scan stays llm_concurrency.
http::SharedGovernor &GovernorOf(const http::Origin &origin, const string &key, const string &model) {
	static constexpr uint32_t no_limit_of_ours = 256; // static: MSVC wants it captured otherwise
	// never destroyed; the child of a fork starts anew, because another thread may have held the lock at that moment
	static std::atomic<http::Governors *> governors {nullptr};
	static std::once_flag once;
	std::call_once(once, [] {
		governors = new http::Governors(no_limit_of_ours);
#ifndef _WIN32
		pthread_atfork(nullptr, nullptr, [] { governors = new http::Governors(no_limit_of_ours); });
#endif
	});
	datazoo::oauth2::LoginParts who; // hashed
	who.provider = "erpl_edi";
	who.scope = model;
	who.login = key;
	return governors.load()->Of(origin, LoginIdentity(who));
}

//! OpenAI's key, for its origin only.
class BearerKey : public http::Authenticator {
public:
	explicit BearerKey(const LlmSession &s) : s(s) {
	}
	const http::Origin &For() const override {
		return s.origin;
	}
	std::string Authorization(const std::string &, const http::Canceller &) override {
		return "Bearer " + s.secret->api_key;
	}
	std::string Identity() const override {
		return string(); // no connection is used twice
	}

private:
	const LlmSession &s;
};

// ---- errors ---------------------------------------------------------------------------------------------------------

[[noreturn]] void Fail(const LlmSession &s, const char *rule, const string &message) {
	edi::Diagnostic d;
	d.kind = edi::DiagKind::Llm;
	d.severity = edi::Severity::Error;
	d.rule = rule;
	d.message = s.secrets.Redact(message);
	throw edi::EdiError(std::move(d));
}

//! Throws when the query is over: DuckDB's own error for Ctrl-C or max_execution_time. `noticed`: a callback saw it.
void CheckQuery(ClientContext &context, bool noticed = false) {
	http::QueryCanceller(context).Check();
	if (noticed) {
		throw InterruptException();
	}
}

// ---- one request ----------------------------------------------------------------------------------------------------

constexpr const char *kMayBeBilled = "; the provider may have received the request and may bill it";

//! A request costs money once the provider works on it, so it is sent again only after an answer that says it did not
//! (decision 8): REFUSED. FAILED: it may have.
http::Verdict JudgeStatus(edi::llm::Provider provider, int status, const string &body) {
	switch (status) {
	case 429:
		return edi::llm::ParseErrorBody(provider, edi::ByteView(body)).quota ? http::Verdict::FINAL : http::Verdict::REFUSED;
	case 503:
		return http::Verdict::REFUSED;
	case 500:
	case 502:
	case 504: // Gemini bills no 4xx and 5xx (ai.google.dev/gemini-api/docs/billing); OpenAI does not say
		return provider == edi::llm::Provider::Gemini ? http::Verdict::REFUSED : http::Verdict::FAILED;
	default:
		return http::Verdict::FINAL;
	}
}

//! No answer: why, in the words of the library after ours.
string TransportMessage(const LlmSession &s, const http::Attempt &a) {
	auto where = s.secret->endpoint.Origin();
	if (a.distrusted) {
		return "the TLS certificate of " + where + " could not be verified (" + a.error +
		       "); point SSL_CERT_FILE at a PEM bundle of the trusted roots";
	}
	if (s.proxied && a.failure == http::Failure::CONNECT) {
		return "no connection to " + where + " through the proxy (http_proxy): " + a.error;
	}
	return "the request to " + where + " failed: " + a.error + (a.sent == http::Sent::NO ? "" : kMayBeBilled);
}

//! The words an error body may name (fixed lists in the core, edi::llm::ParseErrorBody), as "HTTP 429 code".
string StatusText(const http::Response &r, const edi::llm::ProviderError &e) {
	return "HTTP " + std::to_string(r.status) + (e.code.empty() ? "" : " " + e.code);
}

//! A refusal for want of credit or a spending limit (OpenAI's insufficient_quota family, Gemini's spending cap and
//! Prepay credit, HTTP 402): no retry can cure it, so it is llm.quota, never llm.rate_limit (crew review F7).
[[noreturn]] void FailQuota(const LlmSession &s, const http::Response &r, const edi::llm::ProviderError &e) {
	Fail(s, "llm.quota", "the provider refuses for lack of quota (" + StatusText(r, e) +
	                         "): the account has no credit left or reached a spending limit; not retried. Add "
	                         "credit or raise the limit for the key of the datazoo_ai secret " + s.secret->name);
}

[[noreturn]] void FailStatus(const LlmSession &s, const http::Response &r) {
	auto e = edi::llm::ParseErrorBody(s.secret->provider, edi::ByteView(r.body));
	bool key_invalid = e.key_invalid;
	if (e.quota || r.status == 402) {
		FailQuota(s, r, e);
	}
	auto status = StatusText(r, e);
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
	if (r.status == 404) { // a configuration error like llm.auth: it stops the scan (F6)
		Fail(s, "llm.model", "the provider does not know the model " + s.model + " (" + status +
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

} // namespace

shared_ptr<const LlmSession> LlmResolve(ClientContext &context, const string &caller, const LlmOptions &o) {
	http::RequireExternalAccess(context, caller + " with llm := 'fallback'"); // the statement fails, not a row
	auto s = make_shared_ptr<LlmSession>();
	s->secret = ResolveLlmSecret(context, o.secret, caller, true);
	auto provider = s->secret->provider;
	s->model = o.model.empty() ? string(edi::llm::DefaultModel(provider)) : o.model;
	s->schema = provider == edi::llm::Provider::OpenAi ? edi::llm::OpenAiResponseSchema()
	                                                   : edi::llm::GeminiResponseSchema();
	try { // no helper directory: kept as the reason; every PDF is then llm.inspect (or llm.render), nothing is sent
		s->helper_dir = HelperDir(context, caller);
	} catch (Exception &e) {
		s->helper_error = ErrorData(e).RawMessage();
		if (s->helper_error.empty()) {
			s->helper_error = "no helper directory";
		}
	}
	auto &endpoint = s->secret->endpoint;
	s->origin = {endpoint.scheme, endpoint.host, endpoint.port};
	s->governor = &GovernorOf(s->origin, s->secret->api_key, s->model);
	s->secrets.Add(s->secret->api_key);
	http::TransportConfig config;
	config.user_agent = "erpl_edi";
	config.connect_timeout = kConnectCap;
	config.read_timeout = kMaxRetryAfter; // a model may think for minutes without a word: only llm_timeout ends that
	if (s->origin.Secure()) {
		config.ca_pem = TrustedRoots();
		auto proxy = DBConfig::GetConfig(context).options.http_proxy;
		if (!proxy.empty()) {
			idx_t port = 0;
			HTTPUtil::ParseHTTPProxyHost(proxy, config.proxy_host, port);
			config.proxy_port = static_cast<int>(port);
			config.proxy_user = Settings::Get<HTTPProxyUsernameSetting>(context);
			config.proxy_password = Settings::Get<HTTPProxyPasswordSetting>(context);
			s->secrets.Add(config.proxy_password);
			s->secrets.Add(config.proxy_host.substr(0, config.proxy_host.rfind('@') + 1)); // a login that does not belong there
			s->proxied = true;
		}
	}
	try {
		s->transport = make_uniq<http::HttplibTransport>(std::move(config));
	} catch (std::invalid_argument &) {
		throw InvalidInputException("%s: the file that the environment variable SSL_CERT_FILE names (%s) holds no usable PEM "
		                            "certificate [llm.config]", caller, std::getenv("SSL_CERT_FILE"));
	}
	return std::move(s);
}

namespace {

//! "300 s" for the configured llm_timeout.
string Seconds(double v) {
	char buf[32];
	snprintf(buf, sizeof buf, "%g s", v);
	return buf;
}

//! A ParseContext whose CheckCancel also stops at the file's deadline (crew review F10): parsing the answer and
//! rating it count against llm_timeout like the network time.
struct DeadlineCheck {
	ClientContext &context;
	Clock::time_point deadline;
	bool timed_out = false;
	void Arm(edi::ParseContext &ctx) {
		ctx.SetCancelCheck([this] {
			if (http::QueryCanceller(context).Stopped()) {
				return true;
			}
			if (Clock::now() >= deadline) {
				timed_out = true;
				return true;
			}
			return false;
		});
	}
	//! After a limit.cancelled: the end of the query throws, a passed deadline is llm.timeout.
	[[noreturn]] void Raise(const LlmSession &s, double timeout, const char *what) { // the answer is here, so it is billed
		CheckQuery(context, !timed_out);
		Fail(s, "llm.timeout", string(what) + " was not done within llm_timeout = " + Seconds(timeout) +
		                           "; the provider may bill the request; raise llm_timeout");
	}
};

//! Sends one request (generateContent or responses), again if that costs nothing, until `deadline`, and parses the
//! answer. `answered` is set once the provider sent a status line (it has the request).
edi::llm::Extraction Send(ClientContext &context, const LlmSession &s, const string &path, string body,
                          Clock::time_point deadline, double timeout, bool &answered) {
	const auto provider = s.secret->provider;
	http::Request request;
	request.method = "POST";
	request.origin = s.origin;
	request.target = s.secret->endpoint.base_path + path;
	request.headers = {{"Accept", "application/json"}, {"Accept-Encoding", "identity"}};
	if (provider == edi::llm::Provider::Gemini) {
		request.headers.emplace_back("x-goog-api-key", s.secret->api_key);
	}
	request.content_type = "application/json";
	request.body = std::move(body);
	request.repeat = http::Repeat::NOT_PROCESSED_ONLY;
	request.leave_when_stopped = true;
	request.max_body_bytes = edi::llm::kMaxResponseBytes;

	http::Policy policy;
	policy.max_retries = kMaxRetries;
	policy.first_delay = std::chrono::seconds(1); // 1, 2, 4 s
	policy.longest_retry_after = kMaxRetryAfter;
	policy.judge = [provider](const http::Attempt &a) {
		auto verdict = JudgeStatus(provider, a.response.status, a.response.body);
		return http::Judgement {verdict, verdict == http::Verdict::REFUSED && (a.response.status == 429 || a.response.status == 503)};
	};
	policy.give_up = [&s](const http::Attempt &a, int) {
		// no connection in all that time; or a proxy that refuses: a wrong password sent again and again locks an account
		return !a.Answered() && (a.took >= kConnectCap - std::chrono::milliseconds(100) ||
		                         (s.proxied && a.failure == http::Failure::CONNECT));
	};
	policy.observe = [&](const http::Request &sent, const http::Attempt &a) {
		answered |= a.response.status != 0;
		http::LogAttempt(Logger::Get(context), &s.secrets, sent, a);
	};
	auto canceller = http::QueryCanceller(context).Get();
	canceller.deadline = deadline;
	http::ConnectionPool pool; // stays empty: a request that may be billed gets a connection of its own
	BearerKey bearer(s);
	http::Outcome outcome;
	try {
		outcome = http::Exchange({*s.transport, pool, *s.governor, http::Clock::System()}, std::move(request), canceller, policy,
		                         provider == edi::llm::Provider::OpenAi ? &bearer : nullptr).Run();
	} catch (std::invalid_argument &) { // the key is the only part of the request that we do not check ourselves
		Fail(s, "llm.auth", "the API key of the datazoo_ai secret " + s.secret->name +
		                        " contains a line break or another control character; nothing was sent");
	}
	auto &a = outcome.attempt;
	auto &r = a.response;
	CheckQuery(context, a.failure == http::Failure::CANCELLED);

	if (a.failure == http::Failure::DEADLINE) {
		if (outcome.attempts == 0 && Clock::now() < deadline) { // the governor's pause, or its turn behind other files
			Fail(s, "llm.rate_limit", "the provider asked for fewer requests (HTTP 429 or 503), and this file's turn would come "
			                          "after llm_timeout = " + Seconds(timeout) + "; it was not sent; try later, raise llm_timeout "
			                          "or lower llm_concurrency");
		}
		Fail(s, "llm.timeout", "no complete answer within llm_timeout = " + Seconds(timeout) + " (" +
		                           (outcome.attempts == 0 ? string("not sent") : std::to_string(outcome.attempts) +
		                                (outcome.attempts > 1 ? " attempts" : " attempt")) +
		                           "); raise llm_timeout or lower llm_concurrency" +
		                           (a.sent == http::Sent::NO ? "" : kMayBeBilled));
	}
	if (a.failure == http::Failure::TOO_LARGE) {
		Fail(s, "llm.limit", "the provider's answer is larger than " + std::to_string(edi::llm::kMaxResponseBytes >> 20) + " MiB");
	}
	if (!a.Answered()) {
		Fail(s, "llm.http", TransportMessage(s, a));
	}
	if (r.status >= 200 && r.status < 300) {
		edi::ParseContext ctx;
		DeadlineCheck check {context, deadline};
		check.Arm(ctx);
		try {
			return edi::llm::ParseResponse(provider, edi::ByteView(r.body), ctx);
		} catch (edi::EdiError &e) {
			if (e.diag.rule == "limit.cancelled") {
				check.Raise(s, timeout, "reading the provider's answer");
			}
			e.diag.message = s.secrets.Redact(e.diag.message);
			throw;
		}
	}
	const auto verdict = JudgeStatus(provider, r.status, r.body);
	if (verdict == http::Verdict::FAILED) {
		Fail(s, "llm.http", "the provider failed (" + StatusText(r, edi::llm::ParseErrorBody(provider, edi::ByteView(r.body))) +
		                        "); it may bill the request, so it was not sent again");
	}
	if (verdict == http::Verdict::REFUSED) {
		const char *rule = r.status == 429 ? "llm.rate_limit" : "llm.http";
		auto what = r.status == 429 ? string("the provider limits the rate (HTTP 429)")
		                            : "the provider failed (HTTP " + std::to_string(r.status) + ")";
		if (outcome.attempts > kMaxRetries) {
			Fail(s, rule, what + " " + std::to_string(outcome.attempts) + " times; try later or lower llm_concurrency");
		}
		auto asked = http::ParseRetryAfter(r.Header("retry-after"), http::Clock::System().UnixSeconds());
		const bool too_long = asked.count() >= 0 && Clock::now() + asked >= deadline; // else another file got a longer pause
		Fail(s, rule, what + (too_long ? ", and the wait it asks for (Retry-After " + std::to_string(asked.count() / 1000) +
		                                               " s) passes llm_timeout = " + Seconds(timeout)
		                                         : ", and the next attempt would pass llm_timeout = " + Seconds(timeout)) +
		                  "; raise llm_timeout or lower llm_concurrency");
	}
	FailStatus(s, r);
}

// ---- the guarded helper: text layer and page images (decision 7) --------------------------------------------------

//! What the cancel callback sees: the end of the query and the file's deadline. Polled by the Rust side every 100 ms on
//! this thread.
struct CancelState {
	ClientContext *context;
	Clock::time_point deadline;
	bool interrupted = false, timed_out = false;
};

int32_t PollCancel(void *ctx) {
	auto &c = *static_cast<CancelState *>(ctx);
	try {
		c.interrupted = c.interrupted || http::QueryCanceller(*c.context).Stopped();
	} catch (...) { // must not throw across the C ABI
		c.interrupted = true;
	}
	if (c.interrupted) {
		return 1;
	}
	if (Clock::now() >= c.deadline) {
		c.timed_out = true;
		return 1;
	}
	return 0;
}

class RustBuf {
public:
	RustBuf() : buf_ {nullptr, 0} {
	}
	~RustBuf() {
		erpl_edi_free_buf(buf_);
	}
	RustBuf(const RustBuf &) = delete;
	RustBuf &operator=(const RustBuf &) = delete;
	erpl_buf_out *out() {
		return &buf_;
	}
	string str() const {
		return buf_.ptr ? string(reinterpret_cast<const char *>(buf_.ptr), buf_.len) : string();
	}

private:
	erpl_buf_out buf_;
};

struct PdfOutcome {
	int32_t status = ERPL_PDF_INTERNAL;
	vector<string> items; // one per page: UTF-8 text or a PNG
	string rule, cause, message;
	bool interrupted = false, timed_out = false;
};

//! "ERPLP1\n", count u32 LE, per item length u64 LE + bytes (erpl_edi_rs.h); false for anything else.
bool ParseItems(const string &b, idx_t max_count, vector<string> &out) {
	static const char magic[] = "ERPLP1\n";
	if (b.size() < 11 || b.compare(0, 7, magic, 7) != 0) {
		return false;
	}
	auto le = [&](size_t at, int n) {
		uint64_t v = 0;
		for (int i = n - 1; i >= 0; i--) {
			v = (v << 8) | static_cast<unsigned char>(b[at + i]);
		}
		return v;
	};
	auto count = le(7, 4);
	if (count > max_count) {
		return false;
	}
	size_t pos = 11;
	for (uint64_t i = 0; i < count; i++) {
		if (b.size() - pos < 8) {
			return false;
		}
		auto len = le(pos, 8);
		pos += 8;
		if (len > b.size() - pos) {
			return false;
		}
		out.emplace_back(b, pos, static_cast<size_t>(len));
		pos += static_cast<size_t>(len);
	}
	return pos == b.size();
}

//! A string member of the helper's flat error object; "" when absent or not a string.
string ErrorField(const edi::llm::JsonValue &json, const char *key) {
	auto *v = json.Get(key);
	return v && v->type == edi::llm::JsonValue::String ? v->text : string();
}

PdfOutcome CallPdf(bool pages, ClientContext &context, const LlmSession &s, const LlmOptions &o, const string &pdf,
                   Clock::time_point deadline) {
	PdfOutcome r;
	if (s.helper_dir.empty() && !s.helper_error.empty()) { // HelperDir failed when the scan started (F1)
		r.status = ERPL_PDF_FAILED;
		r.rule = "llm.render";
		r.cause = "helper";
		r.message = s.helper_error.size() > 300 ? s.helper_error.substr(0, 300) + "..." : s.helper_error;
		return r;
	}
	static const bool abi_ok = erpl_edi_rs_abi_version() == ERPL_EDI_RS_ABI;
	if (!abi_ok) {
		r.rule = "internal";
		r.cause = "internal";
		r.message = "the PDF reader linked into erpl_edi has another ABI version";
		return r;
	}
	string options = "{";
	edi::AppendJsonString(options, "helper_dir");
	options += ':';
	edi::AppendJsonString(options, s.helper_dir);
	options += ",\"max_pages\":" + std::to_string(o.max_pages) + "}";
	CancelState cancel {&context, deadline};
	RustBuf out, error;
	erpl_buf_in in_pdf {reinterpret_cast<const uint8_t *>(pdf.data()), pdf.size()};
	erpl_buf_in in_options {reinterpret_cast<const uint8_t *>(options.data()), options.size()};
	r.status = pages ? erpl_edi_pdf_pages(in_pdf, in_options, PollCancel, &cancel, out.out(), error.out())
	                 : erpl_edi_pdf_text(in_pdf, in_options, PollCancel, &cancel, out.out(), error.out());
	r.interrupted = cancel.interrupted;
	r.timed_out = cancel.timed_out;
	if (r.status == ERPL_PDF_OK) {
		if (!ParseItems(out.str(), o.max_pages, r.items)) {
			r.status = ERPL_PDF_INTERNAL;
			r.rule = "internal";
			r.cause = "internal";
			r.message = "the helper's page list is malformed";
		}
		return r;
	}
	try {
		edi::ParseContext ctx;
		auto json = edi::llm::ParseJson(edi::ByteView(error.str()), ctx);
		r.rule = ErrorField(json, "rule");
		r.cause = ErrorField(json, "cause");
		r.message = ErrorField(json, "message");
	} catch (std::exception &) {
	}
	if (r.message.size() > 300) { // CONTRACTS §4: no unbounded text in errors
		r.message = r.message.substr(0, 300) + "...";
	}
	if (r.cause.empty()) {
		r.cause = "internal";
	}
	return r;
}

//! The guarded helper inspects every PDF before anything is sent (ADR 0010 decision 6, fail closed since crew review
//! F1): its page count and size within the limits, and its text layer, for the confidence and for 'images'. A limit
//! (no pages, more than llm_max_pages, an image or drawing bomb, more than 64 MiB) is the error row llm.limit; a
//! passed deadline llm.timeout; anything else that keeps the helper from reading the PDF (no helper directory, a
//! noexec directory, a crash, its memory or time limit, a damaged PDF, a bug) is llm.inspect. Each says that nothing
//! was sent. An inspected PDF without any text (a scan) gives the info llm.no_text and no pages. An interrupt throws.
vector<string> TextLayer(ClientContext &context, const LlmSession &s, const LlmOptions &o, const string &pdf,
                         Clock::time_point deadline, vector<edi::Diagnostic> &notes) {
	auto r = CallPdf(false, context, s, o, pdf, deadline);
	CheckQuery(context, r.interrupted);
	if (r.status == ERPL_PDF_OK) {
		bool any = false;
		for (auto &page : r.items) {
			any |= page.find_first_not_of(" \t\r\n\f\v") != string::npos;
		}
		if (!any) {
			edi::Diagnostic d;
			d.kind = edi::DiagKind::Llm;
			d.severity = edi::Severity::Info;
			d.rule = "llm.no_text";
			d.message = "the PDF has no text layer (a scan?); the values are rated without text evidence";
			notes.push_back(std::move(d));
			return {};
		}
		return std::move(r.items);
	}
	if (r.timed_out) {
		Fail(s, "llm.timeout", "the PDF was not inspected within llm_timeout = " + Seconds(o.timeout) +
		                           "; nothing was sent; raise llm_timeout");
	}
	auto detail = r.message.empty() ? string() : ": " + r.message;
	if (r.status == ERPL_PDF_LIMIT) {
		Fail(s, "llm.limit", "the PDF was not sent (cause: " + r.cause + ")" + detail);
	}
	Fail(s, "llm.inspect", "could not inspect the PDF (cause: " + r.cause + ")" + detail + "; nothing was sent" +
	                           (r.status == ERPL_PDF_INTERNAL ? "; this is a bug in erpl_edi, please report it" : ""));
}

//! The scan's gate (F6): waits while another file's first request is out, then fails at once when an earlier file got
//! llm.auth, llm.model or llm.quota. Returns true when this call is the one to probe the provider.
bool Enter(ClientContext &context, const LlmSession &s) {
	std::unique_lock<std::mutex> lock(s.mutex);
	while (s.tripped.empty() && s.probe == LlmSession::Probe::Probing) {
		s.cv.wait_for(lock, std::chrono::milliseconds(100));
		CheckQuery(context);
	}
	if (!s.tripped.empty()) {
		auto rule = s.tripped;
		lock.unlock();
		Fail(s, rule.c_str(), "this file was not sent (not sent: an earlier file got " + rule +
		                          "); fix the cause named there and read the files again");
	}
	if (s.probe == LlmSession::Probe::Open) {
		s.probe = LlmSession::Probe::Probing;
		return true;
	}
	return false;
}

//! Leaves the gate: an answered request opens it for good; a probe that sent nothing passes the role on. A
//! configuration rule stops the scan.
void Leave(const LlmSession &s, bool probing, bool answered, const string &rule) {
	{
		std::lock_guard<std::mutex> lock(s.mutex);
		if (s.tripped.empty() && (rule == "llm.auth" || rule == "llm.model" || rule == "llm.quota")) {
			s.tripped = rule;
		}
		if (probing) {
			s.probe = answered ? LlmSession::Probe::Answered : LlmSession::Probe::Open;
		}
	}
	s.cv.notify_all();
}

LlmResult LlmReadOne(ClientContext &context, const LlmSession &s, const LlmOptions &o, const string &pdf,
                     bool &answered) {
	auto deadline = Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(o.timeout));
	LlmResult result;
	vector<string> texts;
	string path, body;
	bool openai = s.secret->provider == edi::llm::Provider::OpenAi;
	try {
		path = openai ? string(edi::llm::OpenAiPath()) : edi::llm::GeminiPath(s.model);
	} catch (edi::EdiError &e) {
		Fail(s, e.diag.rule.c_str(), e.diag.message);
	}
	if (o.input == "images") {
		auto pages = CallPdf(true, context, s, o, pdf, deadline);
		CheckQuery(context, pages.interrupted);
		if (pages.timed_out) {
			Fail(s, "llm.timeout", "the page images were not ready within llm_timeout = " + Seconds(o.timeout) +
			                           "; nothing was sent; raise llm_timeout");
		}
		if (pages.status != ERPL_PDF_OK) {
			const char *rule = pages.status == ERPL_PDF_LIMIT ? "llm.limit"
			                   : pages.status == ERPL_PDF_FAILED ? "llm.render"
			                                                     : "internal";
			Fail(s, rule,
			     "the page images could not be made (cause: " + pages.cause + ")" +
			         (pages.message.empty() ? string() : ": " + pages.message) + "; nothing was sent" +
			         (pages.status == ERPL_PDF_INTERNAL ? "; this is a bug in erpl_edi, please report it" : ""));
		}
		texts = TextLayer(context, s, o, pdf, deadline, result.notes);
		try {
			body = openai ? edi::llm::OpenAiImagesRequestBody(s.model, pages.items, texts, edi::llm::Prompt(), s.schema)
			              : edi::llm::GeminiImagesRequestBody(pages.items, texts, edi::llm::Prompt(), s.schema);
		} catch (edi::EdiError &e) {
			Fail(s, e.diag.rule.c_str(), e.diag.message);
		}
	} else {
		// bounds before sending (decision 6): the helper inspects the PDF first; the same page texts serve the confidence
		texts = TextLayer(context, s, o, pdf, deadline, result.notes);
		try {
			body = openai ? edi::llm::OpenAiRequestBody(s.model, edi::ByteView(pdf), edi::llm::Prompt(), s.schema)
			              : edi::llm::GeminiRequestBody(edi::ByteView(pdf), edi::llm::Prompt(), s.schema);
		} catch (edi::EdiError &e) {
			Fail(s, e.diag.rule.c_str(), e.diag.message);
		}
	}
	result.extraction = Send(context, s, path, std::move(body), deadline, o.timeout, answered);
	if (result.extraction.document_kind == "other") {
		result.notes.clear(); // no invoice: nothing extracted, nothing to rate
		return result;
	}
	edi::ParseContext ctx;
	DeadlineCheck check {context, deadline};
	check.Arm(ctx);
	try {
		result.confidence = edi::llm::Assess(result.extraction, texts, o.min_confidence, &ctx);
	} catch (edi::EdiError &e) {
		if (e.diag.rule == "limit.cancelled") {
			check.Raise(s, o.timeout, "rating the answer");
		}
		throw;
	}
	result.assessed = true;
	return result;
}

} // namespace

LlmResult LlmRead(ClientContext &context, const LlmSession &s, const LlmOptions &o, const string &pdf) {
	bool probing = Enter(context, s);
	bool answered = false;
	string rule;
	try {
		auto result = LlmReadOne(context, s, o, pdf, answered);
		Leave(s, probing, answered, rule);
		return result;
	} catch (edi::EdiError &e) {
		rule = e.diag.rule;
		Leave(s, probing, answered, rule);
		throw;
	} catch (...) {
		Leave(s, probing, answered, rule);
		throw;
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

Value ExtractionValue(const LlmSession &s, const LlmResult *r) {
	Value confidence(LogicalType::DOUBLE);
	Value fields(LogicalType::MAP(LogicalType::VARCHAR, LogicalType::DOUBLE));
	if (r && r->assessed) {
		confidence = Value::DOUBLE(r->confidence.document);
		vector<Value> keys, values;
		for (auto &kv : r->confidence.fields) {
			keys.emplace_back(ValidUtf8(kv.first));
			values.push_back(Value::DOUBLE(kv.second));
		}
		fields = Value::MAP(LogicalType::VARCHAR, LogicalType::DOUBLE, std::move(keys), std::move(values));
	}
	return Value::STRUCT({{"method", Value("llm")},
	                      {"provider", Value(s.secret->provider_name)},
	                      {"model", Value(s.model)},
	                      {"prompt_version", Value(edi::llm::kPromptVersion)},
	                      {"confidence", std::move(confidence)},
	                      {"field_confidence", std::move(fields)}});
}

} // namespace duckdb
