// KSeF login signatures from SQL (ADR 0009 decisions 12-15): the secret type ksef, ksef_auth_request, xades_sign and
// xades_verify. The signature code is in src/edi/edi_xades.cpp (no DuckDB); this file only binds it.
//
// Key material never leaves the secret: it is redacted in duckdb_secrets(), every error is built from the core's
// XadesError messages (which never contain key material) and fixed text, nothing is logged, and the bind data holds
// the loaded key, not its text, so EXPLAIN shows the secret's name only.

#include "duckdb.hpp"
#include "duckdb/catalog/catalog_transaction.hpp"
#include "duckdb/common/types/blob.hpp"
#include "duckdb/common/types/timestamp.hpp"
#include "duckdb/function/scalar_function.hpp"
#include "duckdb/main/extension/extension_loader.hpp"
#include "duckdb/main/secret/secret.hpp"
#include "duckdb/main/secret/secret_manager.hpp"
#include "duckdb/main/settings.hpp"
#include "duckdb/planner/expression/bound_function_expression.hpp"
#include "duckdb/transaction/meta_transaction.hpp"
#include "edi_ksef_auth.hpp"
#include "edi_xades.hpp"
#include "erpl_edi_functions.hpp"

#include <algorithm>
#include <memory>

namespace duckdb {

namespace {

using edi::xades::SigningKey;
using edi::xades::XadesError;

const char *const KSEF = "ksef";

string Str(const Value &v) {
	return v.IsNull() ? string() : v.ToString();
}

string Option(const KeyValueSecret &s, const char *key) {
	Value v;
	return s.TryGetValue(key, v) ? Str(v) : string();
}

edi::ByteView Bytes(const string &s) {
	return edi::ByteView(reinterpret_cast<const uint8_t *>(s.data()), s.size());
}

//! The whole file at `path`, a local file only (decision 15).
string ReadLocal(ClientContext &context, const string &path, const string &who) {
	if (path.find("://") != string::npos) {
		throw InvalidInputException("%s: pkcs12_path must be a local file; give a remote file's bytes as pkcs12_base64",
		                            who);
	}
	if (!Settings::Get<EnableExternalAccessSetting>(context)) {
		throw PermissionException("%s: pkcs12_path reads a file, and enable_external_access is false", who);
	}
	auto &fs = FileSystem::GetFileSystem(context);
	auto handle = fs.OpenFile(path, FileFlags::FILE_FLAGS_READ);
	auto size = handle->GetFileSize();
	if (size > 1024 * 1024) {
		throw InvalidInputException("%s: pkcs12_path is larger than 1 MiB; a PKCS#12 key file is a few KiB", who);
	}
	string bytes(size, '\0');
	handle->Read(&bytes[0], size);
	return bytes;
}

//! The key of a ksef secret, checked (decision 15). `who` prefixes every message.
SigningKey LoadKey(ClientContext &context, const KeyValueSecret &s, const string &who) {
	auto private_key = Option(s, "private_key"), certificate = Option(s, "certificate"),
	     password = Option(s, "password"), path = Option(s, "pkcs12_path"), b64 = Option(s, "pkcs12_base64");
	const bool pem = !private_key.empty() || !certificate.empty();
	const bool p12 = !path.empty() || !b64.empty();
	if (pem == p12 || (!path.empty() && !b64.empty())) {
		throw InvalidInputException("%s: give either private_key and certificate (PEM), or pkcs12_path or "
		                            "pkcs12_base64 with password [xades.bad_option]",
		                            who);
	}
	if (pem && (private_key.empty() || certificate.empty())) {
		throw InvalidInputException("%s: a PEM key needs both private_key and certificate [xades.bad_option]", who);
	}
	string der;
	try {
		if (pem) {
			auto key = SigningKey::FromPem(private_key, certificate, password);
			std::fill(private_key.begin(), private_key.end(), '\0');
			std::fill(password.begin(), password.end(), '\0');
			return key;
		}
		if (!path.empty()) {
			der = ReadLocal(context, path, who);
		} else {
			try {
				der = Blob::FromBase64(string_t(b64));
			} catch (std::exception &) { // a base64 that does not decode: say so, never show it
				throw XadesError("key_invalid", "pkcs12_base64 is not base64");
			}
		}
		auto key = SigningKey::FromPkcs12(Bytes(der), password);
		std::fill(der.begin(), der.end(), '\0');
		std::fill(password.begin(), password.end(), '\0');
		return key;
	} catch (XadesError &e) {
		std::fill(private_key.begin(), private_key.end(), '\0');
		std::fill(password.begin(), password.end(), '\0');
		std::fill(der.begin(), der.end(), '\0');
		throw InvalidInputException("%s: %s%s [xades.%s]", who, pem ? "" : "PKCS#12 key: ", e.what(), e.code);
	}
}

identifier_set_t RedactedKeys() {
	return {"private_key", "password", "pkcs12_base64"};
}

unique_ptr<BaseSecret> CreateKsefSecret(ClientContext &context, CreateSecretInput &input) {
	auto secret = make_uniq<KeyValueSecret>(input.scope, input.type, input.provider, input.name);
	for (auto *key : {"private_key", "certificate", "password", "pkcs12_path", "pkcs12_base64", "sign_roots"}) {
		secret->TrySetValue(key, input);
	}
	secret->redact_keys = RedactedKeys();
	auto who = "ksef secret " + input.name.GetIdentifierName();
	LoadKey(context, *secret, who); // refuse a key that cannot sign at CREATE, not at the first login
	return std::move(secret);
}

//! The ksef secret named `name`, or the only one when `name` is empty (decision 15).
unique_ptr<KeyValueSecret> FindSecret(ClientContext &context, const string &name, const string &caller) {
	auto &manager = SecretManager::Get(context);
	auto transaction = CatalogTransaction::GetSystemCatalogTransaction(context);
	vector<string> names;
	unique_ptr<KeyValueSecret> found;
	for (auto &entry : manager.AllSecrets(transaction)) {
		if (!entry.secret || entry.secret->GetType() != KSEF) {
			continue;
		}
		auto secret_name = entry.secret->GetName().GetIdentifierName();
		names.push_back(secret_name);
		if (name.empty() || StringUtil::CIEquals(secret_name, name)) {
			found = make_uniq<KeyValueSecret>(entry.secret->Cast<KeyValueSecret>());
		}
	}
	std::sort(names.begin(), names.end());
	if (!name.empty() && !found) {
		throw InvalidInputException("%s: no ksef secret named '%s'%s", caller, name,
		                            names.empty() ? string("; CREATE TEMPORARY SECRET … (TYPE ksef, …) first")
		                                          : "; the ksef secrets are " + StringUtil::Join(names, ", "));
	}
	if (name.empty() && names.empty()) {
		throw InvalidInputException("%s: no ksef secret; CREATE TEMPORARY SECRET … (TYPE ksef, pkcs12_path …, password "
		                            "…) first",
		                            caller);
	}
	if (name.empty() && names.size() > 1) {
		throw InvalidInputException("%s: two or more ksef secrets (%s): name one with secret := '…'", caller,
		                            StringUtil::Join(names, ", "));
	}
	return found;
}

//! xsd:dateTime in UTC, seconds (and the fraction when there is one).
string XsdDateTime(timestamp_t t) {
	auto s = Timestamp::ToString(t); // "YYYY-MM-DD HH:MM:SS[.ffffff]"
	s[10] = 'T';
	return s + "Z";
}

// ---- xades_sign(xml, secret := …, signing_time := …, rsa_padding := …) --------------------------------------------

struct SignData : public FunctionData {
	string secret_name; // the name only: never the key in a plan
	std::shared_ptr<SigningKey> key;
	edi::xades::SignOptions options;
	unique_ptr<FunctionData> Copy() const override {
		auto r = make_uniq<SignData>();
		r->secret_name = secret_name;
		r->key = key;
		r->options = options;
		return std::move(r);
	}
	bool Equals(const FunctionData &other) const override {
		auto &o = other.Cast<SignData>();
		return key == o.key && options.signing_time == o.options.signing_time && options.rsa_pss == o.options.rsa_pss;
	}
};

Value Constant(BindScalarFunctionInput &input, idx_t i, const char *caller, const char *name) {
	auto &args = input.GetArguments();
	if (i >= args.size()) {
		return Value();
	}
	if (!args[i]->IsFoldable()) {
		throw BinderException("%s: %s must be a constant", caller, name);
	}
	return input.GetConstant(i);
}

unique_ptr<FunctionData> SignBind(BindScalarFunctionInput &input) {
	auto &context = input.GetClientContext();
	auto r = make_uniq<SignData>();
	r->secret_name = Str(Constant(input, 1, "xades_sign", "secret"));
	auto secret = FindSecret(context, r->secret_name, "xades_sign");
	auto who = "xades_sign: ksef secret " + secret->GetName().GetIdentifierName();
	r->key = std::make_shared<SigningKey>(LoadKey(context, *secret, who));
	Value roots;
	if (secret->TryGetValue("sign_roots", roots) && !roots.IsNull()) {
		r->options.sign_roots.clear();
		for (auto &v : ListValue::GetChildren(roots)) {
			r->options.sign_roots.push_back(Str(v));
		}
	}
	auto at = Constant(input, 2, "xades_sign", "signing_time");
	if (at.IsNull()) {
		r->options.signing_time =
		    XsdDateTime(timestamp_t(MetaTransaction::Get(context).GetCurrentTransactionStartTimestamp().value));
	} else {
		auto tz = at.DefaultCastAs(LogicalType::TIMESTAMP_TZ).GetValue<timestamp_tz_t>();
		if (!Value::IsFinite(timestamp_t(tz.value))) {
			throw BinderException("xades_sign: signing_time must be a finite timestamp");
		}
		r->options.signing_time = XsdDateTime(timestamp_t(tz.value));
	}
	auto padding = StringUtil::Lower(Str(Constant(input, 3, "xades_sign", "rsa_padding")));
	if (padding == "pss") {
		r->options.rsa_pss = true;
	} else if (!padding.empty() && padding != "pkcs1") {
		throw BinderException("xades_sign: rsa_padding is 'pkcs1' (the default) or 'pss'");
	}
	return std::move(r);
}

void SignFunction(DataChunk &args, ExpressionState &state, Vector &result) {
	auto &bind = state.expr.Cast<BoundFunctionExpression>().BindInfo()->Cast<SignData>();
	for (idx_t i = 0; i < args.size(); i++) {
		auto xml = args.data[0].GetValue(i);
		if (xml.IsNull()) {
			result.SetValue(i, Value(LogicalType::VARCHAR));
			continue;
		}
		auto text = StringValue::Get(xml);
		try {
			result.SetValue(i, Value(edi::xades::Sign(Bytes(text), *bind.key, bind.options)));
		} catch (XadesError &e) {
			string roots;
			if (e.code == "root_not_allowed") {
				roots = "; it signs " + StringUtil::Join(vector<string>(bind.options.sign_roots.begin(), bind.options.sign_roots.end()), ", ") +
				        " (widen the secret's sign_roots to sign more)";
			}
			throw InvalidInputException("xades_sign: %s%s [xades.%s]", e.what(), roots, e.code);
		}
	}
	if (args.AllConstant()) {
		result.SetVectorType(VectorType::CONSTANT_VECTOR);
	}
}

// ---- xades_verify(xml, certificate := …) --------------------------------------------------------------------------

LogicalType SignerType() {
	child_list_t<LogicalType> s {{"subject", LogicalType::VARCHAR},
	                             {"issuer", LogicalType::VARCHAR},
	                             {"serial", LogicalType::VARCHAR},
	                             {"sha256", LogicalType::VARCHAR},
	                             {"not_before", LogicalType::TIMESTAMP_TZ},
	                             {"not_after", LogicalType::TIMESTAMP_TZ},
	                             {"nip", LogicalType::VARCHAR},
	                             {"pesel", LogicalType::VARCHAR},
	                             {"organization_identifier", LogicalType::VARCHAR}};
	return LogicalType::STRUCT(std::move(s));
}

LogicalType VerifyType() {
	child_list_t<LogicalType> s {{"intact", LogicalType::BOOLEAN},    {"reason", LogicalType::VARCHAR},
	                             {"detail", LogicalType::VARCHAR},    {"shape", LogicalType::VARCHAR},
	                             {"algorithm", LogicalType::VARCHAR}, {"digest", LogicalType::VARCHAR},
	                             {"signing_time", LogicalType::VARCHAR}, {"signer", SignerType()},
	                             {"signed_xml", LogicalType::VARCHAR}};
	return LogicalType::STRUCT(std::move(s));
}

Value Opt(const std::optional<string> &v) {
	return v ? Value(*v) : Value(LogicalType::VARCHAR);
}

Value Time(const string &s) {
	try {
		return Value(s).DefaultCastAs(LogicalType::TIMESTAMP_TZ);
	} catch (std::exception &) {
		return Value(LogicalType::TIMESTAMP_TZ);
	}
}

Value VerifyValue(const edi::xades::VerifyResult &v) {
	Value signer(SignerType());
	if (v.signer) {
		auto &s = *v.signer;
		signer = Value::STRUCT({{"subject", Value(s.subject)},
		                        {"issuer", Value(s.issuer)},
		                        {"serial", Value(s.serial)},
		                        {"sha256", Value(s.sha256)},
		                        {"not_before", Time(s.not_before)},
		                        {"not_after", Time(s.not_after)},
		                        {"nip", Opt(s.nip)},
		                        {"pesel", Opt(s.pesel)},
		                        {"organization_identifier", Opt(s.organization_identifier)}});
	}
	return Value::STRUCT({{"intact", Value::BOOLEAN(v.intact)},
	                      {"reason", Value(edi::xades::ToString(v.reason))},
	                      {"detail", v.detail.empty() ? Value(LogicalType::VARCHAR) : Value(v.detail)},
	                      {"shape", Opt(v.shape)},
	                      {"algorithm", Opt(v.algorithm)},
	                      {"digest", Opt(v.digest)},
	                      {"signing_time", Opt(v.signing_time)},
	                      {"signer", signer},
	                      {"signed_xml", Opt(v.signed_xml)}});
}

//! The document as VARCHAR or as BLOB (read_blob: a file whose encoding read_text refuses is verified too).
unique_ptr<FunctionData> VerifyBind(BindScalarFunctionInput &input) {
	auto &args = input.GetArguments();
	auto id = args[0]->GetReturnType().id();
	if (id != LogicalTypeId::VARCHAR && id != LogicalTypeId::BLOB && id != LogicalTypeId::SQLNULL) {
		throw BinderException("xades_verify: the document is VARCHAR or BLOB, not %s", args[0]->GetReturnType().ToString());
	}
	return nullptr;
}

void VerifyFunction(DataChunk &args, ExpressionState &state, Vector &result) {
	for (idx_t i = 0; i < args.size(); i++) {
		auto xml = args.data[0].GetValue(i);
		if (xml.IsNull()) {
			result.SetValue(i, Value(VerifyType()));
			continue;
		}
		edi::xades::VerifyOptions options;
		if (args.ColumnCount() > 1) {
			auto cert = args.data[1].GetValue(i);
			if (!cert.IsNull()) {
				options.certificate = StringValue::Get(cert.DefaultCastAs(LogicalType::VARCHAR));
			}
		}
		auto text = StringValue::Get(xml);
		result.SetValue(i, VerifyValue(edi::xades::Verify(Bytes(text), options)));
	}
	if (args.AllConstant()) {
		result.SetVectorType(VectorType::CONSTANT_VECTOR);
	}
}

// ---- ksef_auth_request(challenge, context_type, context_value, subject_type := 'certificateSubject') -----------

void AuthRequestFunction(DataChunk &args, ExpressionState &, Vector &result) {
	for (idx_t i = 0; i < args.size(); i++) {
		vector<Value> v;
		bool null = false;
		for (idx_t c = 0; c < args.ColumnCount(); c++) {
			v.push_back(args.data[c].GetValue(i));
			null = null || v.back().IsNull();
		}
		if (null) {
			result.SetValue(i, Value(LogicalType::VARCHAR));
			continue;
		}
		try {
			result.SetValue(i, Value(edi::KsefAuthTokenRequest(Str(v[0]), Str(v[1]), Str(v[2]),
			                                                   v.size() > 3 ? Str(v[3]) : "certificateSubject")));
		} catch (XadesError &e) {
			throw InvalidInputException("ksef_auth_request: %s [xades.%s]", e.what(), e.code);
		}
	}
	if (args.AllConstant()) {
		result.SetVectorType(VectorType::CONSTANT_VECTOR);
	}
}

} // namespace

void RegisterXadesFunctions(ExtensionLoader &loader) {
	SecretType type;
	type.name = KSEF;
	type.deserializer = KeyValueSecret::Deserialize<KeyValueSecret>;
	type.default_provider = "config";
	loader.RegisterSecretType(type);

	CreateSecretFunction create;
	create.secret_type = KSEF;
	create.provider = "config";
	create.function = CreateKsefSecret;
	create.named_parameters["private_key"] = LogicalType::VARCHAR;
	create.named_parameters["certificate"] = LogicalType::VARCHAR;
	create.named_parameters["password"] = LogicalType::VARCHAR;
	create.named_parameters["pkcs12_path"] = LogicalType::VARCHAR;
	create.named_parameters["pkcs12_base64"] = LogicalType::VARCHAR;
	create.named_parameters["sign_roots"] = LogicalType::LIST(LogicalType::VARCHAR);
	loader.RegisterFunction(create);

	ScalarFunction sign(Identifier("xades_sign"),
	                    {FunctionParameter(Identifier("xml"), LogicalType::VARCHAR),
	                     FunctionParameter(Identifier("secret"), LogicalType::VARCHAR, Value(LogicalType::VARCHAR)),
	                     FunctionParameter(Identifier("signing_time"), LogicalType::TIMESTAMP_TZ,
	                                       Value(LogicalType::TIMESTAMP_TZ)),
	                     FunctionParameter(Identifier("rsa_padding"), LogicalType::VARCHAR, Value(LogicalType::VARCHAR))},
	                    LogicalType::VARCHAR, SignFunction, SignBind);
	sign.SetNullHandling(FunctionNullHandling::SPECIAL_HANDLING);
	sign.SetFallible();
	sign.SetStability(FunctionStability::VOLATILE); // reads a secret; a signature is not a constant to fold
	loader.RegisterFunction(sign);

	ScalarFunction verify(Identifier("xades_verify"),
	                      {FunctionParameter(Identifier("xml"), LogicalType::ANY),
	                       FunctionParameter(Identifier("certificate"), LogicalType::VARCHAR, Value(LogicalType::VARCHAR))},
	                      VerifyType(), VerifyFunction, VerifyBind);
	verify.SetNullHandling(FunctionNullHandling::SPECIAL_HANDLING);
	loader.RegisterFunction(verify);

	ScalarFunction auth(Identifier("ksef_auth_request"),
	                    {FunctionParameter(Identifier("challenge"), LogicalType::VARCHAR),
	                     FunctionParameter(Identifier("context_type"), LogicalType::VARCHAR),
	                     FunctionParameter(Identifier("context_value"), LogicalType::VARCHAR),
	                     FunctionParameter(Identifier("subject_type"), LogicalType::VARCHAR,
	                                       Value("certificateSubject"))},
	                    LogicalType::VARCHAR, AuthRequestFunction);
	auth.SetNullHandling(FunctionNullHandling::SPECIAL_HANDLING);
	auth.SetFallible();
	loader.RegisterFunction(auth);
}

} // namespace duckdb
