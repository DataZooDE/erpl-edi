// ksef_auth_request (ADR 0009 decision 15). The expected document is the committed vector test/data/xades/src/auth.xml,
// which the KSeF C# client and EU DSS signed (test/data/xades/positive): written by hand from the API's example.

#include "catch.hpp"
#include "edi_ksef_auth.hpp"
#include "edi_xades.hpp"

#include <fstream>
#include <sstream>

using namespace edi;

namespace {

std::string Slurp(const std::string &path) {
	std::ifstream in(path, std::ios::binary);
	std::stringstream s;
	s << in.rdbuf();
	return s.str();
}

std::string Code(const std::string &challenge, const std::string &type, const std::string &value,
                 const std::string &subject = "certificateSubject") {
	try {
		KsefAuthTokenRequest(challenge, type, value, subject);
	} catch (xades::XadesError &e) {
		return e.code + ": " + e.what();
	}
	return "ok";
}

const char *const CHALLENGE = "20250604-CR-461EA5B000-537A6BA15D-D7";

} // namespace

TEST_CASE("ksef_auth_request: the NIP request is the committed vector byte for byte", "[ksef][auth]") {
	CHECK(KsefAuthTokenRequest(CHALLENGE, "nip", "1111111111") == Slurp("test/data/xades/src/auth.xml"));
	// the element names and any case
	CHECK(KsefAuthTokenRequest(CHALLENGE, "Nip", "1111111111") == KsefAuthTokenRequest(CHALLENGE, "NIP", "1111111111"));
}

TEST_CASE("ksef_auth_request: internal id, VAT UE, fingerprint subject", "[ksef][auth]") {
	auto internal = KsefAuthTokenRequest(CHALLENGE, "internal_id", "1111111111-12345", "CertificateFingerprint");
	CHECK(internal.find("<InternalId>1111111111-12345</InternalId>") != std::string::npos);
	CHECK(internal.find("<SubjectIdentifierType>certificateFingerprint</SubjectIdentifierType>") != std::string::npos);
	auto ue = KsefAuthTokenRequest(CHALLENGE, "NipVatUe", "1111111111-DE123456789");
	CHECK(ue.find("<NipVatUe>1111111111-DE123456789</NipVatUe>") != std::string::npos);
}

TEST_CASE("ksef_auth_request: what KSeF would refuse is bad_option, naming the argument", "[ksef][auth]") {
	CHECK(Code("short", "nip", "1111111111").rfind("bad_option: challenge", 0) == 0);
	CHECK(Code(CHALLENGE, "pesel", "1111111111").rfind("bad_option: context_type", 0) == 0);
	CHECK(Code(CHALLENGE, "nip", "1111111112").rfind("bad_option: context_value", 0) == 0); // check digit
	CHECK(Code(CHALLENGE, "nip", "11111111").rfind("bad_option: context_value", 0) == 0);
	CHECK(Code(CHALLENGE, "internal_id", "").rfind("bad_option: context_value", 0) == 0);
	CHECK(Code(CHALLENGE, "internal_id", std::string(65, '1')).rfind("bad_option: context_value", 0) == 0);
	CHECK(Code(CHALLENGE, "nip", "1111111111", "pesel").rfind("bad_option: subject_type", 0) == 0);
	// markup in a value is text, never structure
	auto x = KsefAuthTokenRequest(CHALLENGE, "internal_id", "1<a>&\"'");
	CHECK(x.find("<InternalId>1&lt;a&gt;&amp;\"'</InternalId>") != std::string::npos);
	CHECK(Code(CHALLENGE, "internal_id", std::string("1\x01")).rfind("bad_option: context_value", 0) == 0);
}

TEST_CASE("ksef_auth_request: signs and verifies with the committed test key", "[ksef][auth][xades]") {
	auto key = xades::SigningKey::FromPem(Slurp("test/data/xades/keys/rsa.key"), Slurp("test/data/xades/keys/rsa.crt"));
	xades::SignOptions o;
	o.signing_time = "2026-12-16T09:00:00Z";
	auto request = KsefAuthTokenRequest(CHALLENGE, "nip", "1111111111");
	auto signed_xml = xades::Sign(ByteView(reinterpret_cast<const uint8_t *>(request.data()), request.size()), key, o);
	auto v = xades::Verify(ByteView(reinterpret_cast<const uint8_t *>(signed_xml.data()), signed_xml.size()));
	CHECK(v.intact);
	CHECK(v.shape.value_or("") == "erpl");
}
