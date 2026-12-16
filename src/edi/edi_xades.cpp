// XAdES verify and sign, narrow profile (ADR 0009 decisions 12-16). See edi_xades.hpp.
//
// Verification walks the normative grammar of decision 14 top-down and stops at the first violation, with one
// closed reason code. Nothing is computed over a signature the grammar has rejected, nothing is fetched, and every
// value the result reports is read from the one node the references resolved to.

#include "edi_xades.hpp"
#include "edi_xml.hpp"

#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/ec.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/params.h>
#include <openssl/pem.h>
#include <openssl/pkcs12.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

#if OPENSSL_VERSION_NUMBER < 0x30200000L
#error "erpl_edi XAdES needs OpenSSL >= 3.2: ECDSA signatures use deterministic nonces (RFC 6979)"
#endif

#include <algorithm>
#include <cctype>
#include <cstring>
#include <ctime>
#include <functional>
#include <unordered_map>

namespace edi {
namespace xades {

namespace {

const char *const kDs = "http://www.w3.org/2000/09/xmldsig#";
const char *const kXades = "http://uri.etsi.org/01903/v1.3.2#";
const char *const kF2 = "http://www.w3.org/2002/06/xmldsig-filter2";
const char *const kXmlNs = "http://www.w3.org/XML/1998/namespace";
const char *const kSignedPropertiesType = "http://uri.etsi.org/01903#SignedProperties";
const char *const kC14n = "http://www.w3.org/TR/2001/REC-xml-c14n-20010315";
const char *const kExc = "http://www.w3.org/2001/10/xml-exc-c14n#";
const char *const kExcComments = "http://www.w3.org/2001/10/xml-exc-c14n#WithComments";
const char *const kEnveloped = "http://www.w3.org/2000/09/xmldsig#enveloped-signature";
const char *const kF2Xpath = "/descendant::ds:Signature";

struct DigestAlg {
	const char *uri, *name;
	const EVP_MD *(*md)();
	size_t len;
};
const DigestAlg kDigests[] = {
    {"http://www.w3.org/2001/04/xmlenc#sha256", "SHA-256", EVP_sha256, 32},
    {"http://www.w3.org/2001/04/xmldsig-more#sha384", "SHA-384", EVP_sha384, 48},
    {"http://www.w3.org/2001/04/xmlenc#sha512", "SHA-512", EVP_sha512, 64},
};

enum class Family { Rsa, RsaPss, Ecdsa };
struct SigAlg {
	const char *uri;
	Family family;
	const DigestAlg *digest;
	const char *name;
};
const SigAlg kSigs[] = {
    {"http://www.w3.org/2001/04/xmldsig-more#rsa-sha256", Family::Rsa, &kDigests[0], "RSA-SHA256"},
    {"http://www.w3.org/2001/04/xmldsig-more#rsa-sha384", Family::Rsa, &kDigests[1], "RSA-SHA384"},
    {"http://www.w3.org/2001/04/xmldsig-more#rsa-sha512", Family::Rsa, &kDigests[2], "RSA-SHA512"},
    {"http://www.w3.org/2007/05/xmldsig-more#sha256-rsa-MGF1", Family::RsaPss, &kDigests[0], "RSA-PSS-SHA256"},
    {"http://www.w3.org/2007/05/xmldsig-more#sha384-rsa-MGF1", Family::RsaPss, &kDigests[1], "RSA-PSS-SHA384"},
    {"http://www.w3.org/2007/05/xmldsig-more#sha512-rsa-MGF1", Family::RsaPss, &kDigests[2], "RSA-PSS-SHA512"},
    {"http://www.w3.org/2001/04/xmldsig-more#ecdsa-sha256", Family::Ecdsa, &kDigests[0], "ECDSA-SHA256"},
    {"http://www.w3.org/2001/04/xmldsig-more#ecdsa-sha384", Family::Ecdsa, &kDigests[1], "ECDSA-SHA384"},
    {"http://www.w3.org/2001/04/xmldsig-more#ecdsa-sha512", Family::Ecdsa, &kDigests[2], "ECDSA-SHA512"},
};

const DigestAlg *FindDigest(const std::string &uri) {
	for (auto &d : kDigests) {
		if (uri == d.uri) {
			return &d;
		}
	}
	return nullptr;
}
const SigAlg *FindSig(const std::string &uri) {
	for (auto &s : kSigs) {
		if (uri == s.uri) {
			return &s;
		}
	}
	return nullptr;
}

const char *const kReasons[] = {"ok",
                                "malformed",
                                "limit",
                                "no_signature",
                                "multiple_signatures",
                                "not_enveloped",
                                "duplicate_id",
                                "unresolved_reference",
                                "external_reference",
                                "reference_not_allowed",
                                "transform_not_allowed",
                                "c14n_not_allowed",
                                "algorithm_not_allowed",
                                "key_too_small",
                                "signed_properties_missing",
                                "cert_digest_mismatch",
                                "digest_mismatch",
                                "signature_mismatch",
                                "signer_mismatch"};

struct Fail {
	Reason reason;
	std::string detail;
};
[[noreturn]] void Reject(Reason r, const std::string &detail) {
	throw Fail {r, detail};
}

std::string Snip(const std::string &s) {
	return BoundedSnippet(s, 64);
}

// ---- OpenSSL RAII ----
struct X509Free {
	void operator()(X509 *p) const { X509_free(p); }
};
struct BioFree {
	void operator()(BIO *p) const { BIO_free(p); }
};
struct MdCtxFree {
	void operator()(EVP_MD_CTX *p) const { EVP_MD_CTX_free(p); }
};
using X509Ptr = std::unique_ptr<X509, X509Free>;
using BioPtr = std::unique_ptr<BIO, BioFree>;
using MdCtxPtr = std::unique_ptr<EVP_MD_CTX, MdCtxFree>;

std::string Digest(const DigestAlg &d, const std::string &data) {
	unsigned char md[EVP_MAX_MD_SIZE];
	unsigned int n = 0;
	if (EVP_Digest(data.data(), data.size(), md, &n, d.md(), nullptr) != 1) {
		throw std::runtime_error("digest failed");
	}
	return std::string(reinterpret_cast<char *>(md), n);
}

bool Same(const std::string &a, const std::string &b) {
	return a.size() == b.size() && CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}

bool IsXmlWs(char c) {
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

//! Strict base64 (white space allowed between characters). False if it is not base64; `limit` above `max_decoded`.
bool Base64Decode(const std::string &in, std::string &out, size_t max_decoded, const char *what) {
	std::string s;
	s.reserve(in.size());
	for (char c : in) {
		if (!IsXmlWs(c)) {
			s.push_back(c);
		}
	}
	if (s.size() / 4 * 3 > max_decoded + 2) {
		Reject(Reason::limit, std::string(what) + " above " + std::to_string(max_decoded) + " bytes");
	}
	if (s.empty() || s.size() % 4 != 0) {
		return false;
	}
	out.clear();
	out.reserve(s.size() / 4 * 3);
	auto val = [](char c) -> int {
		if (c >= 'A' && c <= 'Z') {
			return c - 'A';
		}
		if (c >= 'a' && c <= 'z') {
			return c - 'a' + 26;
		}
		if (c >= '0' && c <= '9') {
			return c - '0' + 52;
		}
		return c == '+' ? 62 : c == '/' ? 63 : -1;
	};
	for (size_t i = 0; i < s.size(); i += 4) {
		int v[4];
		int pad = 0;
		for (int k = 0; k < 4; k++) {
			char c = s[i + k];
			if (c == '=') {
				if (i + 4 != s.size() || k < 2) {
					return false;
				}
				pad++;
				v[k] = 0;
				continue;
			}
			if (pad) {
				return false; // data after padding
			}
			v[k] = val(c);
			if (v[k] < 0) {
				return false;
			}
		}
		uint32_t w = ((uint32_t)v[0] << 18) | ((uint32_t)v[1] << 12) | ((uint32_t)v[2] << 6) | (uint32_t)v[3];
		out.push_back((char)((w >> 16) & 0xFF));
		if (pad < 2) {
			out.push_back((char)((w >> 8) & 0xFF));
		}
		if (pad < 1) {
			out.push_back((char)(w & 0xFF));
		}
	}
	if (out.size() > max_decoded) {
		Reject(Reason::limit, std::string(what) + " above " + std::to_string(max_decoded) + " bytes");
	}
	return true;
}

std::string Base64Encode(const std::string &in) {
	std::string out(4 * ((in.size() + 2) / 3) + 1, '\0');
	int n = EVP_EncodeBlock(reinterpret_cast<unsigned char *>(&out[0]),
	                        reinterpret_cast<const unsigned char *>(in.data()), (int)in.size());
	out.resize((size_t)n);
	return out;
}

std::string XmlEscape(const std::string &s) {
	std::string o;
	for (char c : s) {
		switch (c) {
		case '&': o += "&amp;"; break;
		case '<': o += "&lt;"; break;
		case '>': o += "&gt;"; break;
		case '"': o += "&quot;"; break;
		default: o.push_back(c);
		}
	}
	return o;
}

std::string NameRfc2253(const X509_NAME *nm) {
	BioPtr b(BIO_new(BIO_s_mem()));
	X509_NAME_print_ex(b.get(), nm, 0, XN_FLAG_RFC2253 & ~ASN1_STRFLGS_ESC_MSB);
	char *p = nullptr;
	long n = BIO_get_mem_data(b.get(), &p);
	return n > 0 ? std::string(p, (size_t)n) : std::string();
}

std::string TimeIso(const ASN1_TIME *t) {
	struct tm tm;
	std::memset(&tm, 0, sizeof tm);
	if (!t || ASN1_TIME_to_tm(t, &tm) != 1) {
		return std::string();
	}
	char buf[32];
	std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
	return buf;
}

std::optional<std::string> NameEntry(const X509_NAME *nm, int nid) {
	int i = X509_NAME_get_index_by_NID(nm, nid, -1);
	if (i < 0) {
		return std::nullopt;
	}
	unsigned char *u = nullptr;
	int n = ASN1_STRING_to_UTF8(&u, X509_NAME_ENTRY_get_data(X509_NAME_get_entry(nm, i)));
	if (n < 0) {
		return std::nullopt;
	}
	std::string s(reinterpret_cast<char *>(u), (size_t)n);
	OPENSSL_free(u);
	return s;
}

std::string Hex(const std::string &b) {
	static const char *h = "0123456789abcdef";
	std::string o;
	for (unsigned char c : b) {
		o.push_back(h[c >> 4]);
		o.push_back(h[c & 15]);
	}
	return o;
}

std::string Decimal(const ASN1_INTEGER *i) {
	std::string out;
	BIGNUM *bn = ASN1_INTEGER_to_BN(i, nullptr);
	if (bn) {
		char *dec = BN_bn2dec(bn);
		if (dec) {
			out = dec;
			OPENSSL_free(dec);
		}
		BN_free(bn);
	}
	return out;
}

X509Ptr ParseDer(const std::string &der) {
	const unsigned char *p = reinterpret_cast<const unsigned char *>(der.data());
	X509Ptr x(d2i_X509(nullptr, &p, (long)der.size()));
	if (x && p != reinterpret_cast<const unsigned char *>(der.data()) + der.size()) {
		x.reset(); // trailing bytes
	}
	ERR_clear_error();
	return x;
}

std::string Der(X509 *x) {
	unsigned char *buf = nullptr;
	int n = i2d_X509(x, &buf);
	if (n <= 0) {
		return std::string();
	}
	std::string s(reinterpret_cast<char *>(buf), (size_t)n);
	OPENSSL_free(buf);
	return s;
}

Signer SignerOf(X509 *x, const std::string &der) {
	Signer s;
	s.der = der;
	s.subject = NameRfc2253(X509_get_subject_name(x));
	s.issuer = NameRfc2253(X509_get_issuer_name(x));
	s.serial = Decimal(X509_get0_serialNumber(x));
	s.sha256 = Hex(Digest(kDigests[0], der));
	s.not_before = TimeIso(X509_get0_notBefore(x));
	s.not_after = TimeIso(X509_get0_notAfter(x));
	auto subj = X509_get_subject_name(x);
	auto serial_number = NameEntry(subj, NID_serialNumber);
	auto org_id = NameEntry(subj, NID_organizationIdentifier);
	if (serial_number && serial_number->rfind("TINPL-", 0) == 0) {
		s.nip = serial_number->substr(6);
	}
	if (serial_number && serial_number->rfind("PNOPL-", 0) == 0) {
		s.pesel = serial_number->substr(6);
	}
	if (org_id) {
		s.organization_identifier = org_id;
		if (!s.nip && org_id->rfind("VATPL-", 0) == 0) {
			s.nip = org_id->substr(6);
		}
	}
	return s;
}

//! Key policy of decision 14: RSA >= 2048 bits, ECDSA on P-256/384/521. On success returns true and the EC field
//! size in bytes (0 for RSA); otherwise false with the reason and a detail.
bool KeyPolicy(EVP_PKEY *pk, size_t &ec_bytes, Reason &why, std::string &detail) {
	ec_bytes = 0;
	int id = EVP_PKEY_get_base_id(pk);
	if (id == EVP_PKEY_RSA) {
		int bits = EVP_PKEY_get_bits(pk);
		if (bits < 2048) {
			why = Reason::key_too_small;
			detail = "RSA key of " + std::to_string(bits) + " bits (at least 2048)";
			return false;
		}
		return true;
	}
	why = Reason::algorithm_not_allowed;
	if (id != EVP_PKEY_EC) {
		detail = "key type (RSA or ECDSA only)";
		return false;
	}
	char group[80] = {0};
	size_t len = 0;
	if (EVP_PKEY_get_utf8_string_param(pk, OSSL_PKEY_PARAM_GROUP_NAME, group, sizeof group, &len) != 1) {
		ERR_clear_error();
		detail = "EC key without a named curve";
		return false;
	}
	std::string g(group, len);
	ec_bytes = g == "prime256v1" ? 32 : g == "secp384r1" ? 48 : g == "secp521r1" ? 66 : 0;
	if (!ec_bytes) {
		detail = "EC curve " + Snip(g) + " (P-256, P-384 or P-521 only)";
		return false;
	}
	return true;
}

bool VerifyRaw(EVP_PKEY *pk, const SigAlg &alg, size_t ec_bytes, const std::string &data, const std::string &sig) {
	std::string der;
	if (alg.family == Family::Ecdsa) {
		if (sig.size() != 2 * ec_bytes) {
			return false;
		}
		ECDSA_SIG *es = ECDSA_SIG_new();
		BIGNUM *r = BN_bin2bn(reinterpret_cast<const unsigned char *>(sig.data()), (int)ec_bytes, nullptr);
		BIGNUM *s = BN_bin2bn(reinterpret_cast<const unsigned char *>(sig.data()) + ec_bytes, (int)ec_bytes, nullptr);
		if (!es || !r || !s || ECDSA_SIG_set0(es, r, s) != 1) {
			BN_free(r);
			BN_free(s);
			ECDSA_SIG_free(es);
			return false;
		}
		unsigned char *buf = nullptr;
		int n = i2d_ECDSA_SIG(es, &buf);
		ECDSA_SIG_free(es);
		if (n <= 0) {
			return false;
		}
		der.assign(reinterpret_cast<char *>(buf), (size_t)n);
		OPENSSL_free(buf);
	}
	const std::string &s = alg.family == Family::Ecdsa ? der : sig;
	MdCtxPtr m(EVP_MD_CTX_new());
	EVP_PKEY_CTX *pctx = nullptr;
	if (!m || EVP_DigestVerifyInit(m.get(), &pctx, alg.digest->md(), nullptr, pk) != 1) {
		ERR_clear_error();
		return false;
	}
	if (alg.family == Family::RsaPss) {
		if (EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PSS_PADDING) != 1 ||
		    EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, RSA_PSS_SALTLEN_DIGEST) != 1 ||
		    EVP_PKEY_CTX_set_rsa_mgf1_md(pctx, alg.digest->md()) != 1) {
			ERR_clear_error();
			return false;
		}
	}
	int rc = EVP_DigestVerify(m.get(), reinterpret_cast<const unsigned char *>(s.data()), s.size(),
	                          reinterpret_cast<const unsigned char *>(data.data()), data.size());
	ERR_clear_error();
	return rc == 1;
}

// ---- the grammar of decision 14 ----

struct Walk {
	const C14nDocument &d;

	bool Is(pugi::xml_node n, const char *ns, const char *local) const {
		return n.type() == pugi::node_element && d.NsOf(n) == ns &&
		       std::strcmp(C14nDocument::Local(n.name()), local) == 0;
	}
	static std::string Name(pugi::xml_node n) { return Snip(n.name()); }

	//! The element children of `n`. White-space-only text between them is ignored; any other text, a comment, a
	//! PI or a CDATA section rejects with `bad`.
	std::vector<pugi::xml_node> Kids(pugi::xml_node n, Reason bad) const {
		std::vector<pugi::xml_node> out;
		for (auto c : n.children()) {
			if (c.type() == pugi::node_element) {
				out.push_back(c);
			} else if (c.type() == pugi::node_pcdata) {
				for (const char *p = c.value(); *p; p++) {
					if (!IsXmlWs(*p)) {
						Reject(bad, "text in " + Name(n));
					}
				}
			} else {
				Reject(bad, "a comment, PI or CDATA section in " + Name(n));
			}
		}
		return out;
	}

	//! Attributes other than namespace declarations must be unprefixed and listed.
	void Attrs(pugi::xml_node n, std::initializer_list<const char *> allowed, Reason bad) const {
		for (auto a : n.attributes()) {
			const char *name = a.name();
			if (std::strcmp(name, "xmlns") == 0 || std::strncmp(name, "xmlns:", 6) == 0) {
				continue;
			}
			bool ok = std::any_of(allowed.begin(), allowed.end(), [&](const char *x) { return std::strcmp(x, name) == 0; });
			if (!ok) {
				Reject(bad, "attribute " + Snip(name) + " on " + Name(n));
			}
		}
	}

	//! Text content of a leaf element (text and CDATA only).
	std::string Text(pugi::xml_node n, Reason bad) const {
		std::string s;
		for (auto c : n.children()) {
			if (c.type() == pugi::node_pcdata || c.type() == pugi::node_cdata) {
				s += c.value();
			} else {
				Reject(bad, "markup inside " + Name(n));
			}
		}
		return s;
	}

	void Empty(pugi::xml_node n, Reason bad, const std::string &detail) const {
		if (!Kids(n, bad).empty()) {
			Reject(bad, detail);
		}
	}

	void Expect(const std::vector<pugi::xml_node> &kids, size_t i, const char *ns, const char *local, Reason bad,
	            const std::string &where) const {
		if (i >= kids.size() || !Is(kids[i], ns, local)) {
			Reject(bad, std::string("expected ") + local + " in " + where);
		}
	}
};

std::string Trim(const std::string &s) {
	size_t a = 0, b = s.size();
	while (a < b && IsXmlWs(s[a])) {
		a++;
	}
	while (b > a && IsXmlWs(s[b - 1])) {
		b--;
	}
	return s.substr(a, b - a);
}

struct Ref {
	const DigestAlg *digest = nullptr;
	std::string value;
};

struct Parsed {
	pugi::xml_node sig, signed_info, signed_props;
	bool inclusive_si = false, si_comments = false, filter2 = false;
	const SigAlg *sig_alg = nullptr;
	Ref r1, r2;
	std::string r2_id;
	std::string signature_value;
	std::vector<std::string> certs;
	const DigestAlg *cert_digest_alg = nullptr;
	std::string cert_digest;
	std::string signing_time;
};

void ParseDigest(const Walk &w, const std::vector<pugi::xml_node> &kids, Ref &out, const char *which) {
	w.Expect(kids, 1, kDs, "DigestMethod", Reason::malformed, which);
	w.Expect(kids, 2, kDs, "DigestValue", Reason::malformed, which);
	if (kids.size() != 3) {
		Reject(Reason::malformed, std::string("unexpected children in ") + which);
	}
	w.Attrs(kids[1], {"Algorithm"}, Reason::malformed);
	out.digest = FindDigest(kids[1].attribute("Algorithm").value());
	if (!out.digest) {
		Reject(Reason::algorithm_not_allowed,
		       std::string(which) + " DigestMethod " + Snip(kids[1].attribute("Algorithm").value()));
	}
	w.Empty(kids[1], Reason::algorithm_not_allowed, std::string(which) + " DigestMethod parameters");
	w.Attrs(kids[2], {}, Reason::malformed);
	if (!Base64Decode(w.Text(kids[2], Reason::malformed), out.value, 64, "DigestValue")) {
		Reject(Reason::malformed, std::string(which) + " DigestValue is not base64");
	}
}

//! R1: URI="" and the transforms of one of the two shapes.
void ParseR1(const Walk &w, pugi::xml_node ref, Parsed &p) {
	w.Attrs(ref, {"URI", "Id"}, Reason::reference_not_allowed);
	auto uri = ref.attribute("URI");
	if (!uri) {
		Reject(Reason::reference_not_allowed, "Reference 1 without URI");
	}
	std::string u = uri.value();
	if (!u.empty()) {
		Reject(u[0] == '#' ? Reason::reference_not_allowed : Reason::external_reference, "Reference 1 URI " + Snip(u));
	}
	auto kids = w.Kids(ref, Reason::malformed);
	w.Expect(kids, 0, kDs, "Transforms", Reason::transform_not_allowed, "Reference 1");
	w.Attrs(kids[0], {}, Reason::malformed);
	auto ts = w.Kids(kids[0], Reason::transform_not_allowed);
	if (ts.size() != 2) {
		Reject(Reason::transform_not_allowed, "Reference 1 needs exactly two transforms");
	}
	for (auto t : ts) {
		if (!w.Is(t, kDs, "Transform")) {
			Reject(Reason::malformed, "Reference 1 Transforms");
		}
		w.Attrs(t, {"Algorithm"}, Reason::transform_not_allowed);
	}
	std::string a0 = ts[0].attribute("Algorithm").value();
	std::string a1 = ts[1].attribute("Algorithm").value();
	if (a0 == kEnveloped) {
		w.Empty(ts[0], Reason::transform_not_allowed, "enveloped-signature with parameters");
	} else if (a0 == kF2) {
		auto x = w.Kids(ts[0], Reason::transform_not_allowed);
		if (x.size() != 1 || !w.Is(x[0], kF2, "XPath")) {
			Reject(Reason::transform_not_allowed, "XPath-Filter2 needs exactly one f2:XPath");
		}
		w.Attrs(x[0], {"Filter"}, Reason::transform_not_allowed);
		if (std::string(x[0].attribute("Filter").value()) != "subtract") {
			Reject(Reason::transform_not_allowed, "XPath-Filter2 Filter " + Snip(x[0].attribute("Filter").value()));
		}
		if (Trim(w.Text(x[0], Reason::transform_not_allowed)) != kF2Xpath) {
			Reject(Reason::transform_not_allowed, "XPath-Filter2 expression other than /descendant::ds:Signature");
		}
		if (w.d.LookupNs(x[0], "ds") != kDs) {
			Reject(Reason::transform_not_allowed, "XPath-Filter2: prefix ds not bound to XML-DSig");
		}
		p.filter2 = true;
	} else {
		Reject(Reason::transform_not_allowed, "Reference 1 transform " + Snip(a0));
	}
	if (a1 != kExc) {
		Reject(Reason::transform_not_allowed, "Reference 1 transform " + Snip(a1));
	}
	w.Empty(ts[1], Reason::transform_not_allowed, "exc-c14n with InclusiveNamespaces");
	ParseDigest(w, kids, p.r1, "Reference 1");
}

//! R2: URI="#x", Type SignedProperties, transforms [exc-c14n].
void ParseR2(const Walk &w, pugi::xml_node ref, Parsed &p) {
	w.Attrs(ref, {"URI", "Id", "Type"}, Reason::reference_not_allowed);
	if (std::string(ref.attribute("Type").value()) != kSignedPropertiesType) {
		Reject(Reason::reference_not_allowed, "Reference 2 Type " + Snip(ref.attribute("Type").value()));
	}
	std::string u = ref.attribute("URI").value();
	if (u.size() < 2 || u[0] != '#') {
		Reject(u.empty() || u[0] == '#' ? Reason::reference_not_allowed : Reason::external_reference,
		       "Reference 2 URI " + Snip(u));
	}
	p.r2_id = u.substr(1);
	auto kids = w.Kids(ref, Reason::malformed);
	w.Expect(kids, 0, kDs, "Transforms", Reason::transform_not_allowed, "Reference 2");
	w.Attrs(kids[0], {}, Reason::malformed);
	auto ts = w.Kids(kids[0], Reason::transform_not_allowed);
	if (ts.size() != 1 || !w.Is(ts[0], kDs, "Transform")) {
		Reject(Reason::transform_not_allowed, "Reference 2 needs exactly one transform");
	}
	w.Attrs(ts[0], {"Algorithm"}, Reason::transform_not_allowed);
	if (std::string(ts[0].attribute("Algorithm").value()) != kExc) {
		Reject(Reason::transform_not_allowed, "Reference 2 transform " + Snip(ts[0].attribute("Algorithm").value()));
	}
	w.Empty(ts[0], Reason::transform_not_allowed, "exc-c14n with InclusiveNamespaces");
	ParseDigest(w, kids, p.r2, "Reference 2");
}

void ParseSignedInfo(const Walk &w, pugi::xml_node si, Parsed &p) {
	w.Attrs(si, {}, Reason::malformed);
	auto kids = w.Kids(si, Reason::malformed);
	w.Expect(kids, 0, kDs, "CanonicalizationMethod", Reason::malformed, "SignedInfo");
	w.Expect(kids, 1, kDs, "SignatureMethod", Reason::malformed, "SignedInfo");
	w.Attrs(kids[0], {"Algorithm"}, Reason::c14n_not_allowed);
	std::string cm = kids[0].attribute("Algorithm").value();
	if (cm == kC14n) {
		p.inclusive_si = true;
	} else if (cm == kExcComments) {
		p.si_comments = true;
	} else if (cm != kExc) {
		Reject(Reason::c14n_not_allowed, "CanonicalizationMethod " + Snip(cm));
	}
	w.Empty(kids[0], Reason::c14n_not_allowed, "CanonicalizationMethod with InclusiveNamespaces or parameters");
	w.Attrs(kids[1], {"Algorithm"}, Reason::algorithm_not_allowed);
	p.sig_alg = FindSig(kids[1].attribute("Algorithm").value());
	if (!p.sig_alg) {
		Reject(Reason::algorithm_not_allowed, "SignatureMethod " + Snip(kids[1].attribute("Algorithm").value()));
	}
	w.Empty(kids[1], Reason::algorithm_not_allowed, "SignatureMethod with parameters");
	for (size_t i = 2; i < kids.size(); i++) {
		if (!w.Is(kids[i], kDs, "Reference")) {
			Reject(Reason::malformed, "unexpected element in SignedInfo");
		}
	}
	size_t refs = kids.size() - 2;
	if (refs > 2) {
		Reject(Reason::limit, std::to_string(refs) + " References (at most 2)");
	}
	if (refs == 0) {
		Reject(Reason::malformed, "SignedInfo without References");
	}
	ParseR1(w, kids[2], p);
	if (refs < 2) {
		Reject(Reason::signed_properties_missing, "no SignedProperties Reference");
	}
	ParseR2(w, kids[3], p);
}

void ParseKeyInfo(const Walk &w, pugi::xml_node ki, Parsed &p) {
	w.Attrs(ki, {}, Reason::malformed);
	auto kids = w.Kids(ki, Reason::malformed);
	for (auto k : kids) {
		if (w.Is(k, kDs, "RetrievalMethod")) {
			Reject(Reason::reference_not_allowed, "KeyInfo RetrievalMethod");
		}
	}
	if (kids.size() != 1 || !w.Is(kids[0], kDs, "X509Data")) {
		Reject(Reason::malformed, "KeyInfo must hold exactly one X509Data");
	}
	w.Attrs(kids[0], {}, Reason::malformed);
	auto certs = w.Kids(kids[0], Reason::malformed);
	if (certs.empty()) {
		Reject(Reason::malformed, "X509Data without X509Certificate");
	}
	if (certs.size() > 10) {
		Reject(Reason::limit, std::to_string(certs.size()) + " certificates (at most 10)");
	}
	for (auto c : certs) {
		if (!w.Is(c, kDs, "X509Certificate")) {
			Reject(Reason::malformed, "X509Data may hold only X509Certificate");
		}
		w.Attrs(c, {}, Reason::malformed);
		std::string der;
		if (!Base64Decode(w.Text(c, Reason::malformed), der, 64u << 10, "X509Certificate")) {
			Reject(Reason::malformed, "X509Certificate is not base64");
		}
		p.certs.push_back(std::move(der));
	}
}

void ParseSigningCertificate(const Walk &w, pugi::xml_node sc, bool v2, Parsed &p) {
	w.Attrs(sc, {}, Reason::malformed);
	auto certs = w.Kids(sc, Reason::malformed);
	if (certs.size() != 1 || !w.Is(certs[0], kXades, "Cert")) {
		Reject(Reason::malformed, "SigningCertificate must hold exactly one Cert");
	}
	w.Attrs(certs[0], {}, Reason::malformed);
	auto ck = w.Kids(certs[0], Reason::malformed);
	w.Expect(ck, 0, kXades, "CertDigest", Reason::malformed, "Cert");
	if (ck.size() > 2 || (ck.size() == 2 && !w.Is(ck[1], kXades, v2 ? "IssuerSerialV2" : "IssuerSerial"))) {
		Reject(Reason::malformed, "unexpected element in Cert");
	}
	if (ck.size() == 2) { // informational only (decision 14)
		w.Attrs(ck[1], {}, Reason::malformed);
		if (v2) {
			w.Text(ck[1], Reason::malformed);
		} else {
			auto is = w.Kids(ck[1], Reason::malformed);
			w.Expect(is, 0, kDs, "X509IssuerName", Reason::malformed, "IssuerSerial");
			w.Expect(is, 1, kDs, "X509SerialNumber", Reason::malformed, "IssuerSerial");
			if (is.size() != 2) {
				Reject(Reason::malformed, "unexpected element in IssuerSerial");
			}
			for (auto x : is) {
				w.Attrs(x, {}, Reason::malformed);
				w.Text(x, Reason::malformed);
			}
		}
	}
	w.Attrs(ck[0], {}, Reason::malformed);
	auto cd = w.Kids(ck[0], Reason::malformed);
	w.Expect(cd, 0, kDs, "DigestMethod", Reason::malformed, "CertDigest");
	w.Expect(cd, 1, kDs, "DigestValue", Reason::malformed, "CertDigest");
	if (cd.size() != 2) {
		Reject(Reason::malformed, "unexpected element in CertDigest");
	}
	w.Attrs(cd[0], {"Algorithm"}, Reason::malformed);
	p.cert_digest_alg = FindDigest(cd[0].attribute("Algorithm").value());
	if (!p.cert_digest_alg) {
		Reject(Reason::algorithm_not_allowed, "CertDigest DigestMethod " + Snip(cd[0].attribute("Algorithm").value()));
	}
	w.Empty(cd[0], Reason::algorithm_not_allowed, "CertDigest DigestMethod parameters");
	w.Attrs(cd[1], {}, Reason::malformed);
	if (!Base64Decode(w.Text(cd[1], Reason::malformed), p.cert_digest, 64, "CertDigest")) {
		Reject(Reason::malformed, "CertDigest DigestValue is not base64");
	}
}

//! ds:Object = exactly one QualifyingProperties (Target = #SignatureId) = one SignedProperties [+ Unsigned].
void ParseObject(const Walk &w, pugi::xml_node obj, const std::string &sig_id, Parsed &p) {
	const Reason missing = Reason::signed_properties_missing;
	w.Attrs(obj, {}, Reason::malformed);
	auto q = w.Kids(obj, Reason::malformed);
	if (q.size() != 1 || !w.Is(q[0], kXades, "QualifyingProperties")) {
		Reject(missing, "ds:Object must hold exactly one QualifyingProperties");
	}
	w.Attrs(q[0], {"Target", "Id"}, Reason::malformed);
	if (std::string(q[0].attribute("Target").value()) != "#" + sig_id) {
		Reject(missing, "QualifyingProperties Target is not the Signature");
	}
	auto qk = w.Kids(q[0], Reason::malformed);
	if (qk.empty() || !w.Is(qk[0], kXades, "SignedProperties") || qk.size() > 2 ||
	    (qk.size() == 2 && !w.Is(qk[1], kXades, "UnsignedProperties"))) {
		Reject(missing, "QualifyingProperties must hold one SignedProperties (and UnsignedProperties)");
	}
	auto sp = qk[0];
	w.Attrs(sp, {"Id"}, Reason::malformed);
	if (!sp.attribute("Id")) {
		Reject(missing, "SignedProperties without Id");
	}
	auto spk = w.Kids(sp, Reason::malformed);
	if (spk.empty() || !w.Is(spk[0], kXades, "SignedSignatureProperties")) {
		Reject(missing, "no SignedSignatureProperties");
	}
	if (spk.size() > 2 || (spk.size() == 2 && !w.Is(spk[1], kXades, "SignedDataObjectProperties"))) {
		Reject(Reason::malformed, "unexpected element in SignedProperties");
	}
	w.Attrs(spk[0], {}, Reason::malformed);
	auto ssp = w.Kids(spk[0], Reason::malformed);
	if (ssp.size() < 2 || !w.Is(ssp[0], kXades, "SigningTime") ||
	    !(w.Is(ssp[1], kXades, "SigningCertificate") || w.Is(ssp[1], kXades, "SigningCertificateV2"))) {
		Reject(missing, "SignedSignatureProperties needs SigningTime and SigningCertificate");
	}
	if (ssp.size() > 2) {
		Reject(Reason::malformed, "unexpected element in SignedSignatureProperties");
	}
	w.Attrs(ssp[0], {}, Reason::malformed);
	p.signing_time = Trim(w.Text(ssp[0], Reason::malformed));
	ParseSigningCertificate(w, ssp[1], w.Is(ssp[1], kXades, "SigningCertificateV2"), p);
	if (spk.size() == 2) {
		w.Attrs(spk[1], {}, Reason::malformed);
		auto dofs = w.Kids(spk[1], Reason::malformed);
		if (dofs.empty()) {
			Reject(Reason::malformed, "empty SignedDataObjectProperties");
		}
		for (auto f : dofs) {
			if (!w.Is(f, kXades, "DataObjectFormat")) {
				Reject(Reason::malformed, "SignedDataObjectProperties may hold only DataObjectFormat");
			}
			w.Attrs(f, {"ObjectReference"}, Reason::malformed);
			size_t next = 0;
			for (auto c : w.Kids(f, Reason::malformed)) {
				const char *names[] = {"Description", "MimeType", "Encoding"};
				size_t k = 0;
				while (k < 3 && !w.Is(c, kXades, names[k])) {
					k++;
				}
				if (k == 3 || k < next) {
					Reject(Reason::malformed, "unexpected element in DataObjectFormat");
				}
				next = k + 1;
				w.Attrs(c, {}, Reason::malformed);
				w.Text(c, Reason::malformed);
			}
		}
	}
	p.signed_props = sp;
}

bool IdAttr(pugi::xml_attribute a, const C14nDocument &d, pugi::xml_node e) {
	const char *n = a.name();
	if (std::strcmp(n, "Id") == 0 || std::strcmp(n, "ID") == 0 || std::strcmp(n, "id") == 0) {
		return true;
	}
	return std::strcmp(C14nDocument::Local(n), "id") == 0 && d.AttrNs(e, a) == kXmlNs;
}

void Elements(pugi::xml_node n, std::vector<pugi::xml_node> &out) {
	for (auto c : n.children()) {
		if (c.type() == pugi::node_element) {
			out.push_back(c);
			Elements(c, out);
		}
	}
}

std::vector<pugi::xml_node> AllElements(const C14nDocument &d) {
	std::vector<pugi::xml_node> all {d.root()};
	Elements(d.root(), all);
	return all;
}

} // namespace

const char *ToString(Reason r) {
	return kReasons[(size_t)r];
}

bool ReasonFromString(const std::string &s, Reason &out) {
	for (size_t i = 0; i < sizeof(kReasons) / sizeof(kReasons[0]); i++) {
		if (s == kReasons[i]) {
			out = (Reason)i;
			return true;
		}
	}
	return false;
}

VerifyResult Verify(ByteView xml, const VerifyOptions &options, const ParseContext *ctx) {
	Crypto crypto = Crypto::NotReached;
	// the expected signer, as DER: a certificate that does not parse is the caller's mistake (crew F14)
	std::string want_der;
	if (options.certificate) {
		auto &want = *options.certificate;
		X509Ptr x;
		if (want.find("-----BEGIN") != std::string::npos) {
			BioPtr b(BIO_new_mem_buf(want.data(), (int)want.size()));
			x.reset(PEM_read_bio_X509(b.get(), nullptr, nullptr, nullptr));
		} else if (!want.empty() && want.size() <= (1u << 20)) {
			auto *p = reinterpret_cast<const unsigned char *>(want.data());
			x.reset(d2i_X509(nullptr, &p, (long)want.size()));
			if (x && p != reinterpret_cast<const unsigned char *>(want.data()) + want.size()) {
				x.reset(); // bytes after the certificate
			}
		}
		ERR_clear_error();
		if (!x) {
			throw XadesError("bad_option", "certificate is not an X.509 certificate (PEM or DER)");
		}
		want_der = Der(x.get());
	}
	try {
		std::unique_ptr<C14nDocument> d;
		try {
			d = C14nDocument::Parse(xml, options.limits, ctx);
		} catch (C14nError &e) {
			Reject(e.kind == C14nError::Kind::Limit ? Reason::limit : Reason::malformed, e.what());
		}
		Walk w {*d};
		auto all = AllElements(*d);

		// exactly one ds:Signature, a child of the document element
		std::vector<pugi::xml_node> sigs;
		for (auto e : all) {
			if (w.Is(e, kDs, "Signature")) {
				sigs.push_back(e);
			}
		}
		if (sigs.empty()) {
			Reject(Reason::no_signature, "no ds:Signature");
		}
		if (sigs.size() > 1) {
			Reject(Reason::multiple_signatures, std::to_string(sigs.size()) + " ds:Signature elements");
		}
		Parsed p;
		p.sig = sigs[0];
		if (p.sig == d->root() || p.sig.parent() != d->root()) {
			Reject(Reason::not_enveloped, "ds:Signature is not a child of the document element");
		}

		// Ids are Id, ID, id and xml:id; a value that occurs twice anywhere is duplicate_id
		std::unordered_map<std::string, pugi::xml_node> ids;
		for (auto e : all) {
			for (auto a : e.attributes()) {
				if (IdAttr(a, *d, e) && !ids.emplace(a.value(), e).second) {
					Reject(Reason::duplicate_id, "Id " + Snip(a.value()) + " occurs twice");
				}
			}
		}

		// ds:Signature = SignedInfo, SignatureValue, KeyInfo, Object
		w.Attrs(p.sig, {"Id"}, Reason::malformed);
		std::string sig_id = p.sig.attribute("Id").value();
		if (sig_id.empty()) {
			Reject(Reason::malformed, "ds:Signature without Id");
		}
		auto sk = w.Kids(p.sig, Reason::malformed);
		const char *order[] = {"SignedInfo", "SignatureValue", "KeyInfo", "Object"};
		for (size_t i = 0; i < 4; i++) {
			w.Expect(sk, i, kDs, order[i], Reason::malformed, "ds:Signature");
		}
		if (sk.size() != 4) {
			Reject(Reason::malformed, "ds:Signature must hold SignedInfo, SignatureValue, KeyInfo, Object");
		}
		p.signed_info = sk[0];
		ParseSignedInfo(w, sk[0], p);
		auto target = ids.find(p.r2_id);
		if (target == ids.end()) {
			Reject(Reason::unresolved_reference, "Reference 2 URI #" + Snip(p.r2_id));
		}
		w.Attrs(sk[1], {"Id"}, Reason::malformed);
		if (!Base64Decode(w.Text(sk[1], Reason::malformed), p.signature_value, 1024, "SignatureValue")) {
			Reject(Reason::malformed, "SignatureValue is not base64");
		}
		ParseKeyInfo(w, sk[2], p);
		ParseObject(w, sk[3], sig_id, p);
		if (target->second != p.signed_props) {
			Reject(Reason::reference_not_allowed, "Reference 2 does not point to the SignedProperties");
		}

		// the signer: exactly one certificate whose digest is CertDigest
		int match = -1;
		for (size_t i = 0; i < p.certs.size(); i++) {
			if (Same(Digest(*p.cert_digest_alg, p.certs[i]), p.cert_digest)) {
				if (match >= 0) {
					Reject(Reason::cert_digest_mismatch, "CertDigest matches more than one certificate");
				}
				match = (int)i;
			}
		}
		if (match < 0) {
			Reject(Reason::cert_digest_mismatch, "CertDigest matches no certificate in KeyInfo");
		}
		const std::string &signer_der = p.certs[(size_t)match];
		X509Ptr cert = ParseDer(signer_der);
		if (!cert) {
			Reject(Reason::malformed, "the signer certificate is not DER X.509");
		}
		EVP_PKEY *pk = X509_get0_pubkey(cert.get());
		if (!pk) {
			ERR_clear_error();
			Reject(Reason::malformed, "the signer certificate has no usable public key");
		}
		size_t ec_bytes = 0;
		Reason why = Reason::malformed;
		std::string kd;
		if (!KeyPolicy(pk, ec_bytes, why, kd)) {
			Reject(why, kd);
		}
		if ((ec_bytes != 0) != (p.sig_alg->family == Family::Ecdsa)) {
			Reject(Reason::algorithm_not_allowed, std::string(p.sig_alg->name) + " with a key of the other type");
		}

		// cryptography: both references, then the signature over SignedInfo
		auto budget = C14nBudget::ForInput(xml.size, ctx);
		std::string signed_xml;
		try {
			signed_xml = CanonicalDocument(*d, C14nMethod::Exclusive, false, p.sig, budget);
			if (!Same(Digest(*p.r1.digest, signed_xml), p.r1.value)) {
				crypto = Crypto::Invalid;
				Reject(Reason::digest_mismatch, "Reference 1 (URI=\"\")");
			}
			auto spc = CanonicalSubtree(*d, p.signed_props, C14nMethod::Exclusive, false, budget);
			if (!Same(Digest(*p.r2.digest, spc), p.r2.value)) {
				crypto = Crypto::Invalid;
				Reject(Reason::digest_mismatch, "Reference 2 (SignedProperties)");
			}
			auto sic = CanonicalSubtree(*d, p.signed_info, p.inclusive_si ? C14nMethod::Inclusive : C14nMethod::Exclusive,
			                            p.si_comments, budget);
			if (!VerifyRaw(pk, *p.sig_alg, ec_bytes, sic, p.signature_value)) {
				crypto = Crypto::Invalid;
				Reject(Reason::signature_mismatch, p.sig_alg->name);
			}
			crypto = Crypto::Valid;
		} catch (C14nError &e) {
			Reject(e.kind == C14nError::Kind::Limit ? Reason::limit : Reason::malformed, e.what());
		}

		if (options.certificate) {
			if (want_der != signer_der) {
				Reject(Reason::signer_mismatch, "the signer is not the given certificate");
			}
		}
		VerifyResult res;
		res.intact = true;
		res.reason = Reason::ok;
		res.crypto = crypto;
		res.shape = p.filter2 ? "dss" : p.inclusive_si ? "csharp" : "erpl";
		res.algorithm = p.sig_alg->name;
		res.digest = p.r1.digest->name;
		res.signing_time = p.signing_time;
		res.signer = SignerOf(cert.get(), signer_der);
		res.signed_xml = std::move(signed_xml);
		return res;
	} catch (Fail &f) {
		VerifyResult out; // decision 14: no metadata on any failure
		out.reason = f.reason;
		out.detail = f.detail;
		out.crypto = crypto;
		return out;
	}
}

// ---------------------------------------------------------------------------------------------------------------
// Keys and signing
// ---------------------------------------------------------------------------------------------------------------

struct SigningKeyImpl {
	EVP_PKEY *pkey = nullptr; // OpenSSL clears private key material when it frees the key
	X509 *cert = nullptr;
	std::string der;
	size_t ec_bytes = 0; // 0 for RSA
	~SigningKeyImpl() {
		EVP_PKEY_free(pkey);
		X509_free(cert);
	}
};

namespace {

int PasswordCb(char *buf, int size, int, void *u) {
	auto *pw = static_cast<const std::string *>(u);
	if (!pw || pw->empty() || size <= 0) {
		return 0; // never prompt on a terminal
	}
	int n = (int)std::min<size_t>((size_t)size, pw->size());
	std::memcpy(buf, pw->data(), (size_t)n);
	return n;
}

std::unique_ptr<SigningKeyImpl> Finish(EVP_PKEY *pkey, X509 *cert) {
	std::unique_ptr<SigningKeyImpl> k(new SigningKeyImpl());
	k->pkey = pkey;
	k->cert = cert;
	if (!pkey || !cert) {
		ERR_clear_error();
		throw XadesError("key_invalid", "the private key or the certificate could not be read (wrong password?)");
	}
	if (X509_check_private_key(cert, pkey) != 1) {
		ERR_clear_error();
		throw XadesError("key_mismatch", "the private key does not belong to the certificate");
	}
	Reason why = Reason::malformed;
	std::string detail;
	if (!KeyPolicy(pkey, k->ec_bytes, why, detail)) {
		throw XadesError(ToString(why), detail);
	}
	k->der = Der(cert);
	return k;
}

const DigestAlg &DigestFor(const SigningKeyImpl &k) {
	return k.ec_bytes == 48 ? kDigests[1] : k.ec_bytes == 66 ? kDigests[2] : kDigests[0];
}

const SigAlg &SigFor(const SigningKeyImpl &k, bool pss) {
	switch (k.ec_bytes) {
	case 32: return kSigs[6];
	case 48: return kSigs[7];
	case 66: return kSigs[8];
	default: return pss ? kSigs[3] : kSigs[0];
	}
}

std::string RawSign(const SigningKeyImpl &k, const SigAlg &alg, const std::string &data) {
	MdCtxPtr m(EVP_MD_CTX_new());
	EVP_PKEY_CTX *pctx = nullptr;
	auto fail = [](const char *what) {
		ERR_clear_error();
		throw XadesError("key_invalid", std::string("signing failed: ") + what);
	};
	if (!m || EVP_DigestSignInit(m.get(), &pctx, alg.digest->md(), nullptr, k.pkey) != 1) {
		fail("init");
	}
	if (alg.family == Family::RsaPss) {
		if (EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PSS_PADDING) != 1 ||
		    EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, RSA_PSS_SALTLEN_DIGEST) != 1 ||
		    EVP_PKEY_CTX_set_rsa_mgf1_md(pctx, alg.digest->md()) != 1) {
			fail("PSS parameters");
		}
	}
	if (alg.family == Family::Ecdsa) {
		unsigned int deterministic = 1; // RFC 6979 nonces (OpenSSL >= 3.2), so golden files are stable
		OSSL_PARAM params[] = {OSSL_PARAM_construct_uint(OSSL_SIGNATURE_PARAM_NONCE_TYPE, &deterministic),
		                       OSSL_PARAM_construct_end()};
		if (EVP_PKEY_CTX_set_params(pctx, params) != 1) {
			fail("deterministic ECDSA (RFC 6979) is not available");
		}
	}
	size_t len = 0;
	auto data_p = reinterpret_cast<const unsigned char *>(data.data());
	if (EVP_DigestSign(m.get(), nullptr, &len, data_p, data.size()) != 1) {
		fail("size");
	}
	std::string sig(len, '\0');
	if (EVP_DigestSign(m.get(), reinterpret_cast<unsigned char *>(&sig[0]), &len, data_p, data.size()) != 1) {
		fail("sign");
	}
	sig.resize(len);
	if (alg.family != Family::Ecdsa) {
		return sig;
	}
	const unsigned char *p = reinterpret_cast<const unsigned char *>(sig.data());
	ECDSA_SIG *es = d2i_ECDSA_SIG(nullptr, &p, (long)sig.size());
	if (!es) {
		fail("ECDSA signature");
	}
	std::string rs(2 * k.ec_bytes, '\0');
	const BIGNUM *r = nullptr, *s = nullptr;
	ECDSA_SIG_get0(es, &r, &s);
	bool ok = BN_bn2binpad(r, reinterpret_cast<unsigned char *>(&rs[0]), (int)k.ec_bytes) == (int)k.ec_bytes &&
	          BN_bn2binpad(s, reinterpret_cast<unsigned char *>(&rs[k.ec_bytes]), (int)k.ec_bytes) == (int)k.ec_bytes;
	ECDSA_SIG_free(es);
	if (!ok) {
		fail("ECDSA R||S");
	}
	return rs;
}

//! xsd:dateTime: YYYY-MM-DDThh:mm:ss(.s+)?(Z|(+|-)hh:mm)?
bool IsDateTime(const std::string &s) {
	size_t i = 0;
	auto digits = [&](size_t n) {
		for (size_t k = 0; k < n; k++, i++) {
			if (i >= s.size() || !std::isdigit((unsigned char)s[i])) {
				return false;
			}
		}
		return true;
	};
	auto lit = [&](char c) { return i < s.size() && s[i++] == c; };
	if (!(digits(4) && lit('-') && digits(2) && lit('-') && digits(2) && lit('T') && digits(2) && lit(':') &&
	      digits(2) && lit(':') && digits(2))) {
		return false;
	}
	if (i < s.size() && s[i] == '.') {
		size_t start = ++i;
		while (i < s.size() && std::isdigit((unsigned char)s[i])) {
			i++;
		}
		if (i == start) {
			return false;
		}
	}
	if (i == s.size()) {
		return true;
	}
	if (s[i] == 'Z') {
		return i + 1 == s.size();
	}
	if (s[i] != '+' && s[i] != '-') {
		return false;
	}
	i++;
	return digits(2) && lit(':') && digits(2) && i == s.size();
}

std::string SignedPropertiesXml(const SigningKeyImpl &k, const std::string &time) {
	const auto &dg = DigestFor(k);
	return std::string("<xades:SignedProperties Id=\"SignedProperties\"><xades:SignedSignatureProperties>") +
	       "<xades:SigningTime>" + time + "</xades:SigningTime><xades:SigningCertificate><xades:Cert>" +
	       "<xades:CertDigest><ds:DigestMethod Algorithm=\"" + dg.uri + "\"/><ds:DigestValue>" +
	       Base64Encode(Digest(dg, k.der)) + "</ds:DigestValue></xades:CertDigest><xades:IssuerSerial>" +
	       "<ds:X509IssuerName>" + XmlEscape(NameRfc2253(X509_get_issuer_name(k.cert))) +
	       "</ds:X509IssuerName><ds:X509SerialNumber>" + Decimal(X509_get0_serialNumber(k.cert)) +
	       "</ds:X509SerialNumber></xades:IssuerSerial></xades:Cert></xades:SigningCertificate>" +
	       "</xades:SignedSignatureProperties></xades:SignedProperties>";
}

std::string SignedInfoXml(const SigningKeyImpl &k, const SigAlg &alg, const std::string &d1, const std::string &d2) {
	const auto &dg = DigestFor(k);
	return std::string("<ds:SignedInfo><ds:CanonicalizationMethod Algorithm=\"") + kExc +
	       "\"/><ds:SignatureMethod Algorithm=\"" + alg.uri + "\"/><ds:Reference URI=\"\"><ds:Transforms>" +
	       "<ds:Transform Algorithm=\"" + kEnveloped + "\"/><ds:Transform Algorithm=\"" + kExc +
	       "\"/></ds:Transforms><ds:DigestMethod Algorithm=\"" + dg.uri + "\"/><ds:DigestValue>" + Base64Encode(d1) +
	       "</ds:DigestValue></ds:Reference><ds:Reference Type=\"" + kSignedPropertiesType +
	       "\" URI=\"#SignedProperties\"><ds:Transforms><ds:Transform Algorithm=\"" + kExc +
	       "\"/></ds:Transforms><ds:DigestMethod Algorithm=\"" + dg.uri + "\"/><ds:DigestValue>" + Base64Encode(d2) +
	       "</ds:DigestValue></ds:Reference></ds:SignedInfo>";
}

std::string SignatureXml(const SigningKeyImpl &k, const std::string &signed_info, const std::string &value,
                         const std::string &signed_props) {
	return std::string("<ds:Signature xmlns:ds=\"") + kDs + "\" Id=\"Signature\">" + signed_info +
	       "<ds:SignatureValue>" + value + "</ds:SignatureValue><ds:KeyInfo><ds:X509Data><ds:X509Certificate>" +
	       Base64Encode(k.der) + "</ds:X509Certificate></ds:X509Data></ds:KeyInfo><ds:Object>" +
	       "<xades:QualifyingProperties xmlns:xades=\"" + kXades + "\" Target=\"#Signature\">" + signed_props +
	       "</xades:QualifyingProperties></ds:Object></ds:Signature>";
}

std::unique_ptr<C14nDocument> ParseForSign(const std::string &bytes, const C14nLimits &limits,
                                           const ParseContext *ctx) {
	try {
		return C14nDocument::Parse(ByteView(bytes), limits, ctx);
	} catch (C14nError &e) {
		throw XadesError(e.kind == C14nError::Kind::Limit ? "limit" : "malformed", e.what());
	}
}

pugi::xml_node FindElement(const C14nDocument &d, const char *ns, const char *local) {
	for (auto e : AllElements(d)) {
		if (d.NsOf(e) == ns && std::strcmp(C14nDocument::Local(e.name()), local) == 0) {
			return e;
		}
	}
	throw XadesError("internal", std::string("the new signature lost its ") + local);
}

std::string Canonical(const std::function<std::string(C14nBudget &)> &f, size_t input, const ParseContext *ctx) {
	auto b = C14nBudget::ForInput(input, ctx);
	try {
		return f(b);
	} catch (C14nError &e) {
		throw XadesError(e.kind == C14nError::Kind::Limit ? "limit" : "malformed", e.what());
	}
}

} // namespace

SigningKey::SigningKey(std::unique_ptr<SigningKeyImpl> p) : impl_(std::move(p)) {}
SigningKey::~SigningKey() = default;
SigningKey::SigningKey(SigningKey &&) noexcept = default;
SigningKey &SigningKey::operator=(SigningKey &&) noexcept = default;

SigningKey SigningKey::FromPem(const std::string &private_key_pem, const std::string &certificate_pem,
                               const std::string &password) {
	BioPtr kb(BIO_new_mem_buf(private_key_pem.data(), (int)private_key_pem.size()));
	EVP_PKEY *pkey = PEM_read_bio_PrivateKey(kb.get(), nullptr, PasswordCb, const_cast<std::string *>(&password));
	BioPtr cb(BIO_new_mem_buf(certificate_pem.data(), (int)certificate_pem.size()));
	X509 *cert = PEM_read_bio_X509(cb.get(), nullptr, nullptr, nullptr);
	return SigningKey(Finish(pkey, cert));
}

SigningKey SigningKey::FromPkcs12(ByteView pkcs12, const std::string &password) {
	const unsigned char *p = pkcs12.data;
	PKCS12 *p12 = d2i_PKCS12(nullptr, &p, (long)pkcs12.size);
	EVP_PKEY *pkey = nullptr;
	X509 *cert = nullptr;
	STACK_OF(X509) *ca = nullptr;
	if (p12) {
		if (PKCS12_parse(p12, password.c_str(), &pkey, &cert, &ca) != 1) {
			pkey = nullptr;
			cert = nullptr;
		}
		PKCS12_free(p12);
	}
	sk_X509_pop_free(ca, X509_free);
	return SigningKey(Finish(pkey, cert));
}

std::string SigningKey::subject() const {
	return NameRfc2253(X509_get_subject_name(impl_->cert));
}

std::string SigningKey::not_after() const {
	return TimeIso(X509_get0_notAfter(impl_->cert));
}

std::vector<std::string> DefaultSignRoots() {
	return {"{http://ksef.mf.gov.pl/auth/token/2.0}AuthTokenRequest",
	        "{http://ksef.mf.gov.pl/auth/token/2.1}AuthTokenRequest"};
}

std::string Sign(ByteView xml, const SigningKey &key, const SignOptions &options, const ParseContext *ctx) {
	const auto &k = key.impl();
	if (!IsDateTime(options.signing_time)) {
		throw XadesError("bad_option", "signing_time must be an xsd:dateTime such as 2026-12-16T09:00:00Z");
	}
	if (options.rsa_pss && k.ec_bytes) {
		throw XadesError("bad_option", "rsa_padding 'pss' needs an RSA key");
	}
	std::string src = xml.str();
	auto d = ParseForSign(src, options.limits, ctx);
	auto root = "{" + d->NsOf(d->root()) + "}" + C14nDocument::Local(d->root().name());
	if (std::find(options.sign_roots.begin(), options.sign_roots.end(), root) == options.sign_roots.end()) {
		throw XadesError("root_not_allowed", "this key does not sign " + Snip(root) + " (sign_roots)");
	}
	std::unordered_map<std::string, int> ids;
	for (auto e : AllElements(*d)) {
		if (d->NsOf(e) == kDs && std::strcmp(C14nDocument::Local(e.name()), "Signature") == 0) {
			throw XadesError("multiple_signatures", "the document is already signed");
		}
		for (auto a : e.attributes()) {
			if (IdAttr(a, *d, e) && (++ids[a.value()] > 1 || std::strcmp(a.value(), "Signature") == 0 ||
			                         std::strcmp(a.value(), "SignedProperties") == 0)) {
				throw XadesError("duplicate_id", "Id " + Snip(a.value()) +
				                                     " is used twice or by the signature (Signature, SignedProperties)");
			}
		}
	}
	// decision 13: the signature goes before the root's end tag; an empty-element root becomes <R>...</R>
	auto splice = [&](const std::string &sig) {
		if (d->root_empty) {
			return src.substr(0, d->root_end) + ">" + sig + "</" + d->root().name() + ">" + src.substr(d->root_end + 2);
		}
		return src.substr(0, d->root_end) + sig + src.substr(d->root_end);
	};
	const auto &dg = DigestFor(k);
	const auto &alg = SigFor(k, options.rsa_pss);
	auto d1 = Digest(dg, Canonical([&](C14nBudget &b) {
		                 return CanonicalDocument(*d, C14nMethod::Exclusive, false, pugi::xml_node(), b);
	                 },
	                 src.size(), ctx));
	auto props = SignedPropertiesXml(k, options.signing_time);
	auto pass1 = splice(SignatureXml(k, SignedInfoXml(k, alg, d1, d1), "", props));
	auto doc1 = ParseForSign(pass1, options.limits, ctx);
	auto sp = FindElement(*doc1, kXades, "SignedProperties");
	auto d2 = Digest(dg, Canonical([&](C14nBudget &b) {
		                 return CanonicalSubtree(*doc1, sp, C14nMethod::Exclusive, false, b);
	                 },
	                 pass1.size(), ctx));
	auto si = SignedInfoXml(k, alg, d1, d2);
	auto pass2 = splice(SignatureXml(k, si, "", props));
	auto doc2 = ParseForSign(pass2, options.limits, ctx);
	auto si_node = FindElement(*doc2, kDs, "SignedInfo");
	auto sic = Canonical([&](C14nBudget &b) {
		return CanonicalSubtree(*doc2, si_node, C14nMethod::Exclusive, false, b);
	}, pass2.size(), ctx);
	auto out = splice(SignatureXml(k, si, Base64Encode(RawSign(k, alg, sic)), props));
	// fail closed: what we return must pass our own verifier as shape erpl
	VerifyOptions vo;
	vo.limits = options.limits;
	vo.limits.max_input_bytes += 1u << 20; // room for the signature itself
	auto check = Verify(ByteView(out), vo, ctx);
	if (!check.intact || check.shape != std::optional<std::string>("erpl")) {
		throw XadesError("internal", std::string("the new signature does not verify: ") + ToString(check.reason));
	}
	return out;
}

} // namespace xades
} // namespace edi
