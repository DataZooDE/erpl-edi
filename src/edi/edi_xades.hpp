#pragma once

// XAdES verify and sign for the KSeF login (ADR 0009 decisions 12-16): a narrow, normative profile.
//
// xades::Verify accepts exactly the shapes of decision 14 (the KSeF C# client, the KSeF Java client = EU DSS, and our
// own) and fails closed with one reason code from a closed list. "Intact" means the signature and both references
// are cryptographically correct over what the caller reads; it never means trusted: no chain, no revocation, no
// network. All signer and signature metadata is empty on any failure.
//
// xades::Sign splices one ds:Signature before the document element's end tag; nothing else of the caller's bytes
// changes. It writes the C# shape with exclusive C14N for SignedInfo (shape "erpl").

#include "edi_c14n.hpp"
#include "edi_core.hpp"

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace edi {
namespace xades {

//! The closed reason codes of decision 14, in the order the verifier checks them.
enum class Reason {
	ok,
	malformed,
	limit,
	no_signature,
	multiple_signatures,
	not_enveloped,
	duplicate_id,
	unresolved_reference,
	external_reference,
	reference_not_allowed,
	transform_not_allowed,
	c14n_not_allowed,
	algorithm_not_allowed,
	key_too_small,
	signed_properties_missing,
	cert_digest_mismatch,
	digest_mismatch,
	signature_mismatch,
	signer_mismatch,
};
const char *ToString(Reason r);
//! The reason for a code string, or false if it is not one of the closed codes.
bool ReasonFromString(const std::string &s, Reason &out);

//! Whether the cryptographic checks (reference digests and SignatureValue) ran, and their outcome. Policy failures
//! before them leave NotReached: the verifier never computes over a signature it has already rejected.
enum class Crypto { NotReached, Valid, Invalid };

struct Signer {
	std::string subject;   // RFC 2253
	std::string issuer;    // RFC 2253
	std::string serial;    // decimal
	std::string sha256;    // lower-case hex of the DER certificate
	std::string not_before, not_after; // "YYYY-MM-DDTHH:MM:SSZ"
	std::optional<std::string> nip;    // serialNumber TINPL-<nip> or organizationIdentifier VATPL-<nip>
	std::optional<std::string> pesel;  // serialNumber PNOPL-<pesel>
	std::optional<std::string> organization_identifier; // 2.5.4.97 as written
	std::string der;       // the certificate (DER)
};

struct VerifyResult {
	bool intact = false;
	Reason reason = Reason::malformed;
	std::string detail;  // names the reference, URI or algorithm; never document text beyond a bounded snippet
	Crypto crypto = Crypto::NotReached;
	// Set only when intact:
	std::optional<std::string> shape;        // csharp | dss | erpl
	std::optional<std::string> algorithm;    // e.g. RSA-SHA256, RSA-PSS-SHA256, ECDSA-SHA384
	std::optional<std::string> digest;       // SHA-256 | SHA-384 | SHA-512 (of the document reference)
	std::optional<std::string> signing_time; // the SigningTime text of the signed properties
	std::optional<Signer> signer;
	std::optional<std::string> signed_xml;   // canonical bytes of the signed root without the signature
};

struct VerifyOptions {
	C14nLimits limits;
	//! When set (DER or PEM), the signer certificate must be exactly this one (else signer_mismatch).
	std::optional<std::string> certificate;
};

//! Verify one document. Never throws for document content; cancellation through `ctx` throws EdiError; a
//! `certificate` that is no X.509 certificate throws XadesError bad_option.
VerifyResult Verify(ByteView xml, const VerifyOptions &options = VerifyOptions(), const ParseContext *ctx = nullptr);

//! Why signing (or loading a key) was refused: `code` is a reason code where one fits (duplicate_id, malformed,
//! limit, key_too_small, algorithm_not_allowed, multiple_signatures) or one of key_mismatch, key_invalid,
//! root_not_allowed, bad_option. The message never contains key material.
class XadesError : public std::runtime_error {
public:
	XadesError(std::string c, const std::string &msg) : std::runtime_error(msg), code(std::move(c)) {}
	std::string code;
};

struct SigningKeyImpl;
//! A private key with its certificate, checked: the key matches the certificate, RSA >= 2048 bits or ECDSA
//! P-256/384/521. Key buffers are cleansed when it is destroyed.
class SigningKey {
public:
	static SigningKey FromPem(const std::string &private_key_pem, const std::string &certificate_pem,
	                          const std::string &password = std::string());
	static SigningKey FromPkcs12(ByteView pkcs12, const std::string &password);
	~SigningKey();
	SigningKey(SigningKey &&) noexcept;
	SigningKey &operator=(SigningKey &&) noexcept;
	const SigningKeyImpl &impl() const { return *impl_; }
	//! Subject (RFC 2253) and not_after of the certificate, for warnings in the caller.
	std::string subject() const;
	std::string not_after() const;

private:
	explicit SigningKey(std::unique_ptr<SigningKeyImpl> p);
	std::unique_ptr<SigningKeyImpl> impl_;
};

//! The default `sign_roots` of decision 15: the KSeF AuthTokenRequest 2.0 and 2.1 roots, as {ns}local.
std::vector<std::string> DefaultSignRoots();

struct SignOptions {
	//! xsd:dateTime written to SigningTime (the caller passes the transaction start in UTC, or the user's value).
	std::string signing_time;
	bool rsa_pss = false; // RSA only: RSASSA-PSS (MGF1, salt = digest length) instead of PKCS#1 v1.5
	std::vector<std::string> sign_roots = DefaultSignRoots();
	C14nLimits limits;
};

//! Sign `xml` with `key`: the caller's bytes with one ds:Signature spliced before the document element's end tag.
//! The result is verified before it is returned. Throws XadesError.
std::string Sign(ByteView xml, const SigningKey &key, const SignOptions &options, const ParseContext *ctx = nullptr);

} // namespace xades
} // namespace edi
