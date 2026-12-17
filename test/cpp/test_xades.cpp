// XAdES verify/sign and the canonicaliser (ADR 0009 decisions 13-16).
//
// Expectations come from outside erpl_edi: test/data/xades/expected.tsv (crypto_valid from EU DSS 6.3 and xmlsec1,
// profile_accepted/reason assigned by hand from the ADR), the W3C C14N 1.0 / exc-c14n examples (hand-copied, checked
// with xmllint and lxml), and certificate facts from `openssl x509`.
#include "catch.hpp"
#include "edi_c14n.hpp"
#include "edi_core.hpp"
#include "edi_xades.hpp"

#include <openssl/evp.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <random>
#include <fstream>
#include <sstream>

using namespace edi;
namespace xa = edi::xades;

namespace {

const std::string X = "test/data/xades/";

std::string Slurp(const std::string &path) {
	std::ifstream f(path, std::ios::binary);
	INFO(path);
	REQUIRE(f.good());
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

struct Row {
	std::string file, crypto, accepted, reason, source;
};

std::vector<Row> LoadExpected() {
	std::ifstream f(X + "expected.tsv");
	REQUIRE(f.good());
	std::vector<Row> rows;
	std::string line;
	while (std::getline(f, line)) {
		if (line.empty() || line[0] == '#' || line.rfind("file\t", 0) == 0) {
			continue;
		}
		std::vector<std::string> c;
		size_t s = 0;
		for (;;) {
			auto t = line.find('\t', s);
			c.push_back(line.substr(s, t == std::string::npos ? std::string::npos : t - s));
			if (t == std::string::npos) {
				break;
			}
			s = t + 1;
		}
		REQUIRE(c.size() == 5);
		rows.push_back({c[0], c[1], c[2], c[3], c[4]});
	}
	return rows;
}

std::string Sha256B64(const std::string &s) {
	unsigned char md[32];
	unsigned int n = 0;
	EVP_Digest(s.data(), s.size(), md, &n, EVP_sha256(), nullptr);
	unsigned char out[64];
	int len = EVP_EncodeBlock(out, md, (int)n);
	return std::string(reinterpret_cast<char *>(out), (size_t)len);
}

const char *CryptoStr(xa::Crypto c) {
	return c == xa::Crypto::Valid ? "true" : c == xa::Crypto::Invalid ? "false" : "-";
}

std::string ShapeOf(const std::string &file) {
	auto base = file.substr(file.find('/') + 1);
	if (base.rfind("dotnet-", 0) == 0) {
		return "csharp";
	}
	if (base.rfind("dss-", 0) == 0 || base.rfind("xmlsec-f2-", 0) == 0) {
		return "dss";
	}
	if (base.rfind("comment-split-dotnet", 0) == 0) {
		return "csharp";
	}
	return "erpl";
}

std::string Canon(const std::string &xml, C14nMethod m, bool comments) {
	auto d = C14nDocument::Parse(ByteView(xml));
	auto b = C14nBudget::ForInput(xml.size());
	return CanonicalDocument(*d, m, comments, pugi::xml_node(), b);
}

pugi::xml_node FindLocal(pugi::xml_node n, const char *local) {
	for (auto c : n.children()) {
		if (c.type() != pugi::node_element) {
			continue;
		}
		if (std::string(C14nDocument::Local(c.name())) == local) {
			return c;
		}
		auto r = FindLocal(c, local);
		if (r) {
			return r;
		}
	}
	return pugi::xml_node();
}

std::string CanonSub(const std::string &xml, const char *local, C14nMethod m, bool comments) {
	auto d = C14nDocument::Parse(ByteView(xml));
	auto b = C14nBudget::ForInput(xml.size());
	auto apex = std::string(C14nDocument::Local(d->root().name())) == local ? d->root() : FindLocal(d->root(), local);
	REQUIRE(apex);
	return CanonicalSubtree(*d, apex, m, comments, b);
}

xa::SigningKey Key(const std::string &name) {
	return xa::SigningKey::FromPem(Slurp(X + "keys/" + name + ".key"), Slurp(X + "keys/" + name + ".crt"));
}

xa::SignOptions Opts() {
	xa::SignOptions o;
	o.signing_time = "2026-12-16T09:00:00Z";
	return o;
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------
// The vector gate (decision 16)
// ---------------------------------------------------------------------------------------------------------------

TEST_CASE("XAdES vectors: profile and reason as assigned, crypto as the oracles say", "[xades]") {
	auto rows = LoadExpected();
	REQUIRE(rows.size() >= 85);
	const char *gate = std::getenv("ERPL_XADES_GATE_OUT");
	std::ofstream g;
	if (gate) {
		g.open(gate);
		g << "file\texp_crypto\tour_crypto\texp_accepted\tour_accepted\texp_reason\tour_reason\tdetail\n";
	}
	for (auto &row : rows) {
		INFO(row.file << " (" << row.source << ")");
		auto bytes = Slurp(X + row.file);
		auto r = xa::Verify(ByteView(bytes));
		if (gate) {
			g << row.file << '\t' << row.crypto << '\t' << CryptoStr(r.crypto) << '\t' << row.accepted << '\t'
			  << (r.intact ? "true" : "false") << '\t' << row.reason << '\t' << xa::ToString(r.reason) << '\t'
			  << r.detail << '\n';
		}
		INFO("ours: " << xa::ToString(r.reason) << " / " << r.detail);
		CHECK(std::string(xa::ToString(r.reason)) == row.reason);
		CHECK(r.intact == (row.accepted == "true"));
		// crypto agreement wherever our verifier reached the cryptographic checks
		if (r.crypto != xa::Crypto::NotReached && row.crypto != "disputed") {
			CHECK(CryptoStr(r.crypto) == row.crypto);
		}
		if (r.intact) {
			CHECK(r.crypto == xa::Crypto::Valid);
			REQUIRE(r.shape.has_value());
			CHECK(*r.shape == ShapeOf(row.file));
			CHECK(r.algorithm.has_value());
			CHECK(r.digest.has_value());
			CHECK(r.signing_time.has_value());
			CHECK(r.signer.has_value());
			CHECK(r.signed_xml.has_value());
		} else {
			// decision 14: on any failure the metadata is NULL
			CHECK_FALSE(r.shape.has_value());
			CHECK_FALSE(r.algorithm.has_value());
			CHECK_FALSE(r.digest.has_value());
			CHECK_FALSE(r.signing_time.has_value());
			CHECK_FALSE(r.signer.has_value());
			CHECK_FALSE(r.signed_xml.has_value());
		}
	}
}

TEST_CASE("XAdES: a real .NET signature yields the certificate's facts", "[xades]") {
	auto r = xa::Verify(ByteView(Slurp(X + "positive/dotnet-rsa.xml")));
	REQUIRE(r.intact);
	CHECK(*r.shape == "csharp");
	CHECK(*r.algorithm == "RSA-SHA256");
	CHECK(*r.digest == "SHA-256");
	REQUIRE(r.signer.has_value());
	// openssl x509 -nameopt RFC2253 -subject -serial -fingerprint -sha256 -dates
	CHECK(r.signer->subject == "C=PL,serialNumber=TINPL-1111111111,CN=Test RSA");
	CHECK(r.signer->issuer == "C=PL,serialNumber=TINPL-1111111111,CN=Test RSA");
	CHECK(r.signer->serial == "694463031843875234915231402705759098990422994350");
	CHECK(r.signer->sha256 == "8914e6126e9163adbaeda70aa52ba62cf42efefc5737260c6e9f2749b3f7ae45");
	CHECK(r.signer->not_before == "2026-12-16T14:56:18Z");
	CHECK(r.signer->not_after == "2027-12-16T14:56:18Z");
	CHECK(r.signer->nip == std::optional<std::string>("1111111111"));
	CHECK_FALSE(r.signer->pesel.has_value());
	// the SignedProperties reference digest is over the document as xmllint --exc-c14n sees it
	CHECK(*r.signed_xml == Slurp(X + "c14n/auth.exc-c14n"));
	CHECK(Sha256B64(*r.signed_xml) == "z1PX6ZYV00+S7OxtZGbCFOeMvDyDHwCfqtNgqOcnVWE=");
}

TEST_CASE("XAdES: DSS P-256 signature, organizationIdentifier and SigningTime", "[xades]") {
	auto r = xa::Verify(ByteView(Slurp(X + "positive/dss-ec.xml")));
	REQUIRE(r.intact);
	CHECK(*r.shape == "dss");
	CHECK(*r.algorithm == "ECDSA-SHA256");
	CHECK(*r.signing_time == "2026-12-16T14:56:19Z");
	CHECK(r.signer->subject == "C=PL,O=Test,organizationIdentifier=VATPL-1111111111,CN=Test EC");
	CHECK(r.signer->sha256 == "47617f726e895d05e2a5264e1c2ef8ce07bc505601e4535e77c5c42f88bddda6");
	CHECK(r.signer->organization_identifier == std::optional<std::string>("VATPL-1111111111"));
	CHECK(r.signer->nip == std::optional<std::string>("1111111111"));
	CHECK(*r.signed_xml == Slurp(X + "c14n/auth.exc-c14n"));
}

TEST_CASE("XAdES: comment-split signed text is intact and signed_xml shows the joined text", "[xades]") {
	auto r = xa::Verify(ByteView(Slurp(X + "policy/comment-split-dotnet.xml")));
	REQUIRE(r.intact);
	CHECK(r.signed_xml->find("<Nip>1111111111</Nip>") != std::string::npos);
	CHECK(r.signed_xml->find("99999") == std::string::npos);
}

TEST_CASE("XAdES: certificate := requires that exact signer", "[xades]") {
	auto bytes = Slurp(X + "positive/dotnet-rsa.xml");
	xa::VerifyOptions o;
	o.certificate = Slurp(X + "keys/rsa.crt");
	auto r = xa::Verify(ByteView(bytes), o);
	CHECK(r.reason == xa::Reason::ok);
	o.certificate = Slurp(X + "keys/ec.crt");
	r = xa::Verify(ByteView(bytes), o);
	CHECK(r.reason == xa::Reason::signer_mismatch);
	CHECK_FALSE(r.intact);
	CHECK(r.crypto == xa::Crypto::Valid);
	CHECK_FALSE(r.signer.has_value());
}

// crew F14: a certificate := that does not parse is the caller's mistake (bad_option), not another signer.
TEST_CASE("XAdES: an unparsable certificate := is bad_option, not signer_mismatch", "[xades]") {
	auto bytes = Slurp(X + "positive/dotnet-rsa.xml");
	for (auto *bad : {"-----BEGIN CERTIFICATE-----\nnot base64\n-----END CERTIFICATE-----\n", "not a certificate", ""}) {
		INFO(bad);
		xa::VerifyOptions o;
		o.certificate = std::string(bad);
		try {
			xa::Verify(ByteView(bytes), o);
			FAIL("no error");
		} catch (xa::XadesError &e) {
			CHECK(e.code == "bad_option");
			CHECK(std::string(e.what()).rfind("certificate", 0) == 0);
		}
	}
	// DER works as PEM does
	xa::VerifyOptions o;
	auto pem = Slurp(X + "keys/rsa.crt");
	o.certificate = pem;
	auto r = xa::Verify(ByteView(bytes), o);
	REQUIRE(r.signer.has_value());
	o.certificate = r.signer->der;
	CHECK(xa::Verify(ByteView(bytes), o).reason == xa::Reason::ok);
}

TEST_CASE("XAdES: reason codes round-trip", "[xades]") {
	const char *codes[] = {"ok", "malformed", "limit", "no_signature", "multiple_signatures", "not_enveloped",
	                       "duplicate_id", "unresolved_reference", "external_reference", "reference_not_allowed",
	                       "transform_not_allowed", "c14n_not_allowed", "algorithm_not_allowed", "key_too_small",
	                       "signed_properties_missing", "cert_digest_mismatch", "digest_mismatch",
	                       "signature_mismatch", "signer_mismatch"};
	for (auto c : codes) {
		xa::Reason r;
		REQUIRE(xa::ReasonFromString(c, r));
		CHECK(std::string(xa::ToString(r)) == c);
	}
	xa::Reason r;
	CHECK_FALSE(xa::ReasonFromString("cancelled", r));
}

// ---------------------------------------------------------------------------------------------------------------
// Canonicalisation: W3C examples (C14N 1.0 section 3, exc-c14n section 2.2), DTD parts removed (decision 13 rejects
// a DOCTYPE); expected bytes hand-copied from the specs and checked with xmllint --c14n/--exc-c14n and lxml.
// ---------------------------------------------------------------------------------------------------------------

TEST_CASE("C14N: W3C 3.1 PIs, comments and outside the document element", "[xades][c14n]") {
	auto in = Slurp(X + "c14n/w3c-3.1.xml");
	CHECK(Canon(in, C14nMethod::Inclusive, false) == Slurp(X + "c14n/w3c-3.1.c14n"));
	CHECK(Canon(in, C14nMethod::Inclusive, true) == Slurp(X + "c14n/w3c-3.1.c14n-comments"));
	CHECK(Canon(in, C14nMethod::Exclusive, false) == Slurp(X + "c14n/w3c-3.1.c14n"));
	CHECK(Canon(in, C14nMethod::Exclusive, true) == Slurp(X + "c14n/w3c-3.1.c14n-comments"));
}

TEST_CASE("C14N: W3C 3.2 whitespace in document content", "[xades][c14n]") {
	auto in = Slurp(X + "c14n/w3c-3.2.xml");
	CHECK(Canon(in, C14nMethod::Inclusive, false) == Slurp(X + "c14n/w3c-3.2.c14n"));
	CHECK(Canon(in, C14nMethod::Exclusive, false) == Slurp(X + "c14n/w3c-3.2.c14n"));
}

TEST_CASE("C14N: W3C 3.3 start and end tags, namespaces inclusive and exclusive", "[xades][c14n]") {
	auto in = Slurp(X + "c14n/w3c-3.3.xml");
	CHECK(Canon(in, C14nMethod::Inclusive, false) == Slurp(X + "c14n/w3c-3.3.c14n"));
	CHECK(Canon(in, C14nMethod::Exclusive, false) == Slurp(X + "c14n/w3c-3.3.exc-c14n"));
}

TEST_CASE("C14N: W3C 3.4 character modifications and references", "[xades][c14n]") {
	auto in = Slurp(X + "c14n/w3c-3.4.xml");
	CHECK(Canon(in, C14nMethod::Inclusive, false) == Slurp(X + "c14n/w3c-3.4.c14n"));
	CHECK(Canon(in, C14nMethod::Exclusive, false) == Slurp(X + "c14n/w3c-3.4.c14n"));
}

TEST_CASE("C14N: W3C 3.6 UTF-8 output of a character reference", "[xades][c14n]") {
	auto in = Slurp(X + "c14n/w3c-3.6.xml");
	CHECK(Canon(in, C14nMethod::Inclusive, false) == Slurp(X + "c14n/w3c-3.6.c14n"));
}

TEST_CASE("C14N: exc-c14n 2.2 subtree, inclusive vs exclusive", "[xades][c14n]") {
	auto in = Slurp(X + "c14n/exc-2.2.xml");
	CHECK(CanonSub(in, "elem2", C14nMethod::Inclusive, false) == Slurp(X + "c14n/exc-2.2.elem2.c14n"));
	CHECK(CanonSub(in, "elem2", C14nMethod::Exclusive, false) == Slurp(X + "c14n/exc-2.2.elem2.exc-c14n"));
}

TEST_CASE("C14N: a subtree inherits xml:* attributes only in inclusive C14N", "[xades][c14n]") {
	auto in = Slurp(X + "c14n/xml-attrs.xml");
	CHECK(CanonSub(in, "b", C14nMethod::Inclusive, false) == Slurp(X + "c14n/xml-attrs.b.c14n"));
	CHECK(CanonSub(in, "b", C14nMethod::Exclusive, true) == Slurp(X + "c14n/xml-attrs.b.exc-c14n-comments"));
}

TEST_CASE("C14N: the document minus one element", "[xades][c14n]") {
	std::string in = "<r xmlns=\"urn:r\"><a>1</a><s:Sig xmlns:s=\"urn:s\"><x/></s:Sig><b>2</b></r>";
	auto d = C14nDocument::Parse(ByteView(in));
	auto sig = FindLocal(d->root(), "Sig");
	REQUIRE(sig);
	auto b = C14nBudget::ForInput(in.size());
	CHECK(CanonicalDocument(*d, C14nMethod::Exclusive, false, sig, b) == "<r xmlns=\"urn:r\"><a>1</a><b>2</b></r>");
}

TEST_CASE("C14N parse: what XML 1.0 + Namespaces rejects is malformed", "[xades][c14n]") {
	const char *bad[] = {
	    "<!DOCTYPE r><r/>",
	    "<r><p:x/></r>",                                       // undeclared prefix
	    "<r a=\"1\" a=\"2\"/>",                                 // duplicate attribute
	    "<r xmlns:p=\"urn:u\" xmlns:q=\"urn:u\" p:x=\"1\" q:x=\"2\"/>", // duplicate expanded name
	    "<r>&nip;</r>",                                        // undeclared entity
	    "<r>&#0;</r>",                                         // not a Char
	    "<r>&#xD800;</r>",
	    "<r a=\"&#1;\"/>",
	    "<r a=\"<\"/>",
	    "<r>]]></r>",
	    "<r/><r/>",
	    "<r/>text",
	    "<r><a></b></r>",
	    "<r xmlns:p=\"\"/>",
	    "<r xmlns:xml=\"urn:other\"/>",
	    "<r xmlns:xmlns=\"urn:x\"/>",
	    "<r xmlns=\"relative\"/>",
	    "<?xml version=\"1.0\" encoding=\"ISO-8859-1\"?><r/>",
	    // XMLDecl grammar (XML 1.0 [23]); found by mutation fuzzing, libxml2 refuses all of these
	    "<?xml version=\"1.0\" encod7ng=\"UTF-8\"?><r/>",
	    "<?xml version=\"1.0\" encoding=\"utf-8\" standane=\"no\"?><r/>",
	    "<?xml version=\"1.0\" encoding=\"utf-8\" standalone=\"no>\"?><r/>",
	    "<?xml version=\"1.0\" standalone=\"no\" encoding=\"utf-8\"?><r/>",
	    "<?xml version=\"1.0\"encoding=\"utf-8\"?><r/>",
	    "<?xml encoding=\"utf-8\" version=\"1.0\"?><r/>",
	    "<?xml version=\"1.0\" standalone=\"maybe\"?><r/>",
	    "<?xml version=\"1.0\" x?><r/>",
	    "<r>\xC3\x28</r>",                                     // invalid UTF-8
	    "\xFF\xFE<\0r\0/\0>\0",                                // UTF-16 LE BOM
	    "<r>\x01</r>",
	    "<r><!-- a -- b --></r>",
	    "<r><?xml version=\"1.0\"?></r>",
	    "<r",
	    "",
	    "<a:b:c xmlns:a=\"urn:a\"/>",
	    "<r><![CDATA[x]]></r><![CDATA[y]]>",
	};
	for (auto s : bad) {
		std::string in(s, s[0] == '\xFF' ? 10 : std::strlen(s));
		INFO(in);
		try {
			C14nDocument::Parse(ByteView(in));
			FAIL("parsed");
		} catch (C14nError &e) {
			CHECK(e.kind == C14nError::Kind::Malformed);
		}
	}
	// and what it accepts
	const char *good[] = {"\xEF\xBB\xBF<r/>", "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<r/>\n", "<r xmlns=\"\"/>",
	                      "<?xml version='1.0' encoding = 'UTF-8' standalone='yes' ?><r/>",
	                      "<r xmlns:xml=\"http://www.w3.org/XML/1998/namespace\"/>", "<r a='&apos;&#x10FFFF;'/>"};
	for (auto s : good) {
		INFO(s);
		CHECK_NOTHROW(C14nDocument::Parse(ByteView(std::string(s))));
	}
}

// ---------------------------------------------------------------------------------------------------------------
// Budgets (decision 13)
// ---------------------------------------------------------------------------------------------------------------

TEST_CASE("XAdES budgets: input size, nodes and depth are limits", "[xades][budget]") {
	std::string big = "<r><!--" + std::string((16u << 20), 'x') + "--></r>";
	CHECK(xa::Verify(ByteView(big)).reason == xa::Reason::limit);

	xa::VerifyOptions o;
	o.limits.max_nodes = 1000;
	std::string many = "<r>";
	for (int i = 0; i < 600; i++) {
		many += "<a x=\"1\"/>"; // 1200 nodes: elements and attributes both count
	}
	many += "</r>";
	CHECK(xa::Verify(ByteView(many), o).reason == xa::Reason::limit);
	std::string comments = "<r>";
	for (int i = 0; i < 1001; i++) {
		comments += "<!---->"; // comments count too
	}
	comments += "</r>";
	CHECK(xa::Verify(ByteView(comments), o).reason == xa::Reason::limit);

	std::string deep;
	for (int i = 0; i < 300; i++) {
		deep += "<a>";
	}
	for (int i = 0; i < 300; i++) {
		deep += "</a>";
	}
	CHECK(xa::Verify(ByteView(deep)).reason == xa::Reason::limit);
}

TEST_CASE("XAdES budgets: canonical output above 4 x input + 64 KiB is a limit", "[xades][budget]") {
	auto bytes = Slurp(X + "positive/xmlsec-rsa.xml");
	// exclusive C14N renders a namespace on every element that uses it when no output ancestor did: a 1000-byte
	// namespace URI declared on the root and used by 10 000 empty children (60 KB) canonicalises to ~10 MB
	auto root = bytes.find("<AuthTokenRequest ");
	REQUIRE(root != std::string::npos);
	bytes.insert(root + 18, "xmlns:p=\"urn:" + std::string(1000, 'x') + "\" ");
	std::string kids;
	for (int i = 0; i < 10000; i++) {
		kids += "<p:a/>";
	}
	auto pos = bytes.find("<Challenge>");
	REQUIRE(pos != std::string::npos);
	bytes.insert(pos, kids);
	auto r = xa::Verify(ByteView(bytes));
	CHECK(r.reason == xa::Reason::limit);
	CHECK_FALSE(r.signed_xml.has_value());
}

TEST_CASE("XAdES budgets: a certificate above 64 KiB is a limit", "[xades][budget]") {
	auto bytes = Slurp(X + "positive/xmlsec-rsa.xml");
	auto a = bytes.find("<ds:X509Certificate>");
	auto b = bytes.find("</ds:X509Certificate>");
	REQUIRE(a != std::string::npos);
	REQUIRE(b != std::string::npos);
	bytes.replace(a + 20, b - a - 20, std::string(90000, 'A')); // 67 500 bytes decoded
	CHECK(xa::Verify(ByteView(bytes)).reason == xa::Reason::limit);
}

TEST_CASE("XAdES budgets: cancellation stops verification", "[xades][budget]") {
	std::atomic<bool> cancel(true);
	ParseContext ctx(Limits(), &cancel);
	auto bytes = Slurp(X + "positive/xmlsec-rsa.xml");
	CHECK_THROWS_AS(xa::Verify(ByteView(bytes), xa::VerifyOptions(), &ctx), EdiError);
}

// Hostile shapes (crew F7): canonicalisation stays linear in attributes and in namespace declarations. The old code
// merged attributes with one vector scan each and copied the namespace map per element: minutes for these inputs.
namespace {
//! xmlsec-rsa.xml with `attrs` inserted into the root's start tag and `kids` before <Challenge>.
std::string Hostile(const std::string &attrs, const std::string &kids) {
	auto bytes = Slurp(X + "positive/xmlsec-rsa.xml");
	auto root = bytes.find("<AuthTokenRequest ");
	REQUIRE(root != std::string::npos);
	bytes.insert(root + 18, attrs);
	auto pos = bytes.find("<Challenge>");
	REQUIRE(pos != std::string::npos);
	bytes.insert(pos, kids);
	return bytes;
}
double Seconds(const std::function<void()> &f) {
	auto t0 = std::chrono::steady_clock::now();
	f();
	return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}
} // namespace

TEST_CASE("XAdES hostile: 100 000 attributes on one element are canonicalised in linear time", "[xades][budget]") {
	std::string attrs;
	for (int i = 0; i < 100000; i++) {
		attrs += "a" + std::to_string(i) + "=\"1\" ";
	}
	auto bytes = Hostile(attrs, "");
	xa::VerifyResult r;
	auto took = Seconds([&] { r = xa::Verify(ByteView(bytes)); });
	CHECK(took < 3.0);
	CHECK(r.reason == xa::Reason::digest_mismatch); // the root's attributes are signed content
}

TEST_CASE("XAdES hostile: 4 000 namespaces over 60 000 elements are canonicalised in linear time", "[xades][budget]") {
	std::string attrs, kids;
	for (int i = 0; i < 4000; i++) {
		attrs += "xmlns:p" + std::to_string(i) + "=\"urn:p" + std::to_string(i) + "\" ";
	}
	for (int i = 0; i < 60000; i++) {
		kids += "<a/>";
	}
	auto bytes = Hostile(attrs, kids);
	xa::VerifyResult r;
	auto took = Seconds([&] { r = xa::Verify(ByteView(bytes)); });
	CHECK(took < 3.0);
	CHECK(r.reason == xa::Reason::digest_mismatch);
	// inclusive C14N of a subtree below: every in-scope namespace on the apex once, nothing on its children
	auto d = C14nDocument::Parse(ByteView(bytes));
	auto challenge = d->root().child("Challenge");
	REQUIRE(challenge);
	auto b = C14nBudget::ForInput(bytes.size(), nullptr);
	std::string inc;
	took = Seconds([&] { inc = CanonicalSubtree(*d, d->root(), C14nMethod::Inclusive, false, b); });
	CHECK(took < 3.0);
	CHECK(inc.find("<a></a><a></a>") != std::string::npos);
}

TEST_CASE("C14N: namespaces declared below are undone on the way up", "[xades][c14n]") {
	// a sibling must not see a namespace its predecessor declared; xmlns="" undeclares only below it
	const std::string in = "<r xmlns=\"urn:d\" xmlns:p=\"urn:p\"><a xmlns:q=\"urn:q\" q:x=\"1\"><b xmlns=\"\"/></a>"
	                       "<c p:y=\"2\"/><d xmlns:p=\"urn:p\"/><e xmlns:p=\"urn:p2\" p:z=\"3\"/></r>";
	auto d = C14nDocument::Parse(ByteView(in));
	auto b = C14nBudget::ForInput(in.size(), nullptr);
	CHECK(CanonicalDocument(*d, C14nMethod::Inclusive, false, pugi::xml_node(), b) ==
	      "<r xmlns=\"urn:d\" xmlns:p=\"urn:p\"><a xmlns:q=\"urn:q\" q:x=\"1\"><b xmlns=\"\"></b></a>"
	      "<c p:y=\"2\"></c><d></d><e xmlns:p=\"urn:p2\" p:z=\"3\"></e></r>");
	auto b2 = C14nBudget::ForInput(in.size(), nullptr);
	CHECK(CanonicalDocument(*d, C14nMethod::Exclusive, false, pugi::xml_node(), b2) ==
	      "<r xmlns=\"urn:d\"><a xmlns:q=\"urn:q\" q:x=\"1\"><b xmlns=\"\"></b></a>"
	      "<c xmlns:p=\"urn:p\" p:y=\"2\"></c><d></d><e xmlns:p=\"urn:p2\" p:z=\"3\"></e></r>");
}

TEST_CASE("fuzz: XAdES verification never crashes on mutated signatures", "[.fuzz][xades]") {
	std::vector<std::string> corpus;
	for (const char *p : {"positive/xmlsec-rsa.xml", "ours/erpl-rsa.xml", "src/auth.xml"}) {
		corpus.push_back(Slurp(X + p));
	}
	// the hostile shapes above, small
	corpus.push_back(Hostile("a1=\"1\" a2=\"2\" xml:lang=\"pl\" ", "<a xmlns:p=\"urn:p\"><b xmlns=\"\" p:c=\"1\"/></a>"));
	const char *seed_env = getenv("EDI_FUZZ_SEED");
	const char *iter_env = getenv("EDI_FUZZ_ITERS");
	std::mt19937_64 rng(seed_env ? strtoull(seed_env, nullptr, 10) : 20261216ull);
	const int iterations = iter_env ? atoi(iter_env) : 5000;
	static const char *tokens[] = {" xmlns=\"\"", " xmlns:p=\"urn:p\"", " xmlns:ds=\"urn:x\"", " xml:lang=\"x\"",
	                               " p:a=\"1\"", "<a>", "</a>", "<!---->", "<?pi x?>", "<![CDATA[]]>", "&#x9;", "\r\n",
	                               "<ds:Reference URI=\"\">", "<ds:Transform Algorithm=\"http://www.w3.org/2001/10/xml-exc-c14n#\"/>",
	                               "<!DOCTYPE r>", "\xC3", "&amp;"};
	int malformed = 0;
	for (int it = 0; it < iterations; it++) {
		std::string data = corpus[rng() % corpus.size()];
		int muts = 1 + rng() % 4;
		for (int m = 0; m < muts && !data.empty(); m++) {
			size_t at = rng() % data.size();
			switch (rng() % 4) {
			case 0:
				data.erase(at, std::min<size_t>(1 + rng() % 100, data.size() - at));
				break;
			case 1: {
				size_t len = std::min<size_t>(1 + rng() % 100, data.size() - at);
				data.insert(rng() % data.size(), data.substr(at, len));
				break;
			}
			case 2:
				data[at] = static_cast<char>(rng());
				break;
			default:
				data.insert(at, tokens[rng() % (sizeof(tokens) / sizeof(tokens[0]))]);
			}
		}
		auto r = xa::Verify(ByteView(data)); // throws only for a bad option; never for the document
		malformed += r.reason == xa::Reason::malformed;
	}
	CHECK(malformed > 0);
}

// ---------------------------------------------------------------------------------------------------------------
// Signing (decision 13 splice, decision 14 "our signer")
// ---------------------------------------------------------------------------------------------------------------

TEST_CASE("XAdES sign: splices before the root end tag, verifies as shape erpl", "[xades][sign]") {
	auto in = Slurp(X + "src/auth.xml");
	auto key = Key("rsa");
	auto out = xa::Sign(ByteView(in), key, Opts());
	auto end = in.rfind("</AuthTokenRequest>");
	REQUIRE(out.size() > in.size());
	CHECK(out.compare(0, end, in, 0, end) == 0);                          // every byte before is unchanged
	CHECK(out.compare(out.size() - (in.size() - end), std::string::npos, in, end, std::string::npos) == 0);
	CHECK(out.compare(end, 14, "<ds:Signature ") == 0);
	auto r = xa::Verify(ByteView(out));
	REQUIRE(r.intact);
	CHECK(*r.shape == "erpl");
	CHECK(*r.algorithm == "RSA-SHA256");
	CHECK(*r.signing_time == "2026-12-16T09:00:00Z");
	CHECK(r.signer->subject == "C=PL,serialNumber=TINPL-1111111111,CN=Test RSA");
	// the SQL story: replace() in the signed text breaks it
	auto tampered = out;
	tampered.replace(tampered.find("1111111111"), 10, "2222222222");
	CHECK(xa::Verify(ByteView(tampered)).reason == xa::Reason::digest_mismatch);
}

TEST_CASE("XAdES sign: ECDSA is deterministic (RFC 6979), per curve its hash", "[xades][sign]") {
	auto in = Slurp(X + "src/auth.xml");
	struct C {
		const char *key, *alg, *digest;
	} cases[] = {{"ec", "ECDSA-SHA256", "SHA-256"}, {"p384", "ECDSA-SHA384", "SHA-384"}, {"p521", "ECDSA-SHA512", "SHA-512"}};
	for (auto &c : cases) {
		INFO(c.key);
		auto key = Key(c.key);
		auto a = xa::Sign(ByteView(in), key, Opts());
		auto b = xa::Sign(ByteView(in), key, Opts());
		CHECK(a == b);
		auto r = xa::Verify(ByteView(a));
		REQUIRE(r.intact);
		CHECK(*r.algorithm == c.alg);
		CHECK(*r.digest == c.digest);
	}
}

TEST_CASE("XAdES sign: RSA-PSS on request", "[xades][sign]") {
	auto o = Opts();
	o.rsa_pss = true;
	auto out = xa::Sign(ByteView(Slurp(X + "src/auth.xml")), Key("rsa"), o);
	auto r = xa::Verify(ByteView(out));
	REQUIRE(r.intact);
	CHECK(*r.algorithm == "RSA-PSS-SHA256");
	o.rsa_pss = true;
	CHECK_THROWS_AS(xa::Sign(ByteView(Slurp(X + "src/auth.xml")), Key("ec"), o), xa::XadesError);
}

TEST_CASE("XAdES sign: an empty-element root becomes start and end tag", "[xades][sign]") {
	std::string in = "<?xml version=\"1.0\"?>\n<AuthTokenRequest xmlns=\"http://ksef.mf.gov.pl/auth/token/2.0\"/>\n";
	auto out = xa::Sign(ByteView(in), Key("rsa"), Opts());
	CHECK(out.rfind("<?xml version=\"1.0\"?>\n<AuthTokenRequest xmlns=\"http://ksef.mf.gov.pl/auth/token/2.0\">"
	                "<ds:Signature ", 0) == 0);
	CHECK(out.size() > 20);
	CHECK(out.substr(out.size() - 20) == "</AuthTokenRequest>\n");
	CHECK(xa::Verify(ByteView(out)).intact);
}

TEST_CASE("XAdES sign: comments, PIs, CDATA and CRLF in the input stay as they are", "[xades][sign]") {
	for (auto f : {"src/auth-rich.xml", "src/auth-rich-crlf.xml", "src/auth21.xml"}) {
		INFO(f);
		auto in = Slurp(X + f);
		auto out = xa::Sign(ByteView(in), Key("ec"), Opts());
		auto r = xa::Verify(ByteView(out));
		REQUIRE(r.intact);
		CHECK((r.signed_xml->find("<Nip>1111111111</Nip>") != std::string::npos || std::string(f) == "src/auth21.xml"));
	}
}

TEST_CASE("XAdES sign: refusals", "[xades][sign]") {
	auto key = Key("rsa");
	auto expect = [&](const std::string &xml, const char *code, xa::SignOptions o) {
		INFO(xml.substr(0, 80));
		try {
			xa::Sign(ByteView(xml), key, o);
			FAIL("signed");
		} catch (xa::XadesError &e) {
			CHECK(e.code == code);
		}
	};
	expect("<Other xmlns=\"urn:x\"/>", "root_not_allowed", Opts());
	expect("<AuthTokenRequest xmlns=\"http://ksef.mf.gov.pl/auth/token/2.0\"><a Id=\"Signature\"/></AuthTokenRequest>",
	       "duplicate_id", Opts());
	expect("<AuthTokenRequest xmlns=\"http://ksef.mf.gov.pl/auth/token/2.0\"><a xml:id=\"SignedProperties\"/>"
	       "</AuthTokenRequest>",
	       "duplicate_id", Opts());
	expect(Slurp(X + "positive/xmlsec-rsa.xml"), "multiple_signatures", Opts());
	expect(Slurp(X + "positive/dss-rsa.xml"), "multiple_signatures", Opts());
	expect("<AuthTokenRequest xmlns=\"http://ksef.mf.gov.pl/auth/token/2.0\">", "malformed", Opts());
	auto o = Opts();
	o.signing_time = "yesterday";
	expect("<AuthTokenRequest xmlns=\"http://ksef.mf.gov.pl/auth/token/2.0\"/>", "bad_option", o);
	// a widened sign_roots allows another root
	o = Opts();
	o.sign_roots = {"{urn:x}Other"};
	CHECK(xa::Verify(ByteView(xa::Sign(ByteView(std::string("<Other xmlns=\"urn:x\"/>")), key, o))).intact);
}

TEST_CASE("XAdES keys: PEM and PKCS#12, sizes, curves and matching", "[xades][sign]") {
	CHECK_NOTHROW(xa::SigningKey::FromPkcs12(ByteView(Slurp(X + "keys/rsa.p12")), "test"));
	CHECK_NOTHROW(xa::SigningKey::FromPkcs12(ByteView(Slurp(X + "keys/ec.p12")), "test"));
	auto code = [](std::function<void()> f) -> std::string {
		try {
			f();
		} catch (xa::XadesError &e) {
			std::string m = e.what();
			CHECK(m.find("PRIVATE KEY") == std::string::npos);
			return e.code;
		}
		return "none";
	};
	CHECK(code([] { xa::SigningKey::FromPkcs12(ByteView(Slurp(X + "keys/rsa.p12")), "wrong"); }) == "key_invalid");
	// RC2-40 (openssl pkcs12 -legacy) needs OpenSSL's legacy provider, which is not loaded
	CHECK(code([] { xa::SigningKey::FromPkcs12(ByteView(Slurp(X + "keys/rsa-legacy-rc2.p12")), "test"); }) ==
	      "key_invalid");
	CHECK(code([] { Key("rsa1024"); }) == "key_too_small");
	CHECK(code([] { Key("p192"); }) == "algorithm_not_allowed");
	CHECK(code([] {
		      xa::SigningKey::FromPem(Slurp(X + "keys/rsa.key"), Slurp(X + "keys/rsa-b.crt"));
	      }) == "key_mismatch");
	CHECK(code([] { xa::SigningKey::FromPem("-----BEGIN PRIVATE KEY-----\nAAAA\n-----END PRIVATE KEY-----\n",
	                                        Slurp(X + "keys/rsa.crt")); }) == "key_invalid");
	auto k = xa::SigningKey::FromPkcs12(ByteView(Slurp(X + "keys/ec.p12")), "test");
	CHECK(k.subject() == "C=PL,O=Test,organizationIdentifier=VATPL-1111111111,CN=Test EC");
	CHECK(k.not_after() == "2027-12-16T14:56:18Z");
}

// The committed ours/*.xml were verified by EU DSS and xmlsec1 (oracle/*-RESULTS.tsv); signing is deterministic
// (fixed SigningTime, PKCS#1 v1.5, RFC 6979), so the signer must reproduce them byte for byte.
TEST_CASE("XAdES sign: reproduces the oracle-checked signatures", "[xades][sign]") {
	auto auth = Slurp(X + "src/auth.xml");
	for (auto k : {"rsa", "ec", "p384", "p521"}) {
		INFO(k);
		CHECK(xa::Sign(ByteView(auth), Key(k), Opts()) == Slurp(X + "ours/erpl-" + k + ".xml"));
	}
	CHECK(xa::Sign(ByteView(Slurp(X + "src/auth-rich.xml")), Key("ec"), Opts()) == Slurp(X + "ours/erpl-ec-rich.xml"));
	CHECK(xa::Sign(ByteView(Slurp(X + "src/auth-rich-crlf.xml")), Key("rsa"), Opts()) ==
	      Slurp(X + "ours/erpl-rsa-rich-crlf.xml"));
}

// Writes our own signatures for scripts/oracle_xades.sh (EU DSS and xmlsec1 check them). Hidden: run explicitly.
TEST_CASE("XAdES emit our signatures for the oracles", "[.xades_emit]") {
	const char *dir = std::getenv("ERPL_XADES_EMIT_DIR");
	REQUIRE(dir != nullptr);
	auto write = [&](const std::string &name, const std::string &bytes) {
		std::ofstream f(std::string(dir) + "/" + name, std::ios::binary);
		f << bytes;
		REQUIRE(f.good());
	};
	auto auth = Slurp(X + "src/auth.xml");
	for (auto k : {"rsa", "ec", "p384", "p521"}) {
		write(std::string("erpl-") + k + ".xml", xa::Sign(ByteView(auth), Key(k), Opts()));
	}
	auto pss = Opts();
	pss.rsa_pss = true;
	write("erpl-rsa-pss.xml", xa::Sign(ByteView(auth), Key("rsa"), pss));
	write("erpl-rsa-auth21.xml", xa::Sign(ByteView(Slurp(X + "src/auth21.xml")), Key("rsa"), Opts()));
	write("erpl-ec-rich.xml", xa::Sign(ByteView(Slurp(X + "src/auth-rich.xml")), Key("ec"), Opts()));
	write("erpl-rsa-rich-crlf.xml", xa::Sign(ByteView(Slurp(X + "src/auth-rich-crlf.xml")), Key("rsa"), Opts()));
	write("erpl-rsa-empty-root.xml",
	      xa::Sign(ByteView(std::string("<AuthTokenRequest xmlns=\"http://ksef.mf.gov.pl/auth/token/2.0\"/>")),
	               Key("rsa"), Opts()));
}
