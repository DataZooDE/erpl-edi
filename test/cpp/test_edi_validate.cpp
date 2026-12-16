// SchemaFor: every schema id the profile mapping can choose has generated tables.
#include "catch.hpp"
#include "edi_core.hpp"
#include "edi_detect.hpp"
#include "edi_validate.hpp"
#include "edi_xml.hpp"
#include "edi_xsd.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>

using namespace edi;

TEST_CASE("validate: every schema the profile mapping chooses exists", "[validate][xsd]") {
	ParseContext ctx;
	auto cii = ParseXml(ByteView(std::string("<rsm:CrossIndustryInvoice xmlns:rsm=\"urn:x\"/>")), ctx);
	auto inv = ParseXml(ByteView(std::string("<Invoice xmlns=\"urn:x\"/>")), ctx);
	auto cn = ParseXml(ByteView(std::string("<CreditNote xmlns=\"urn:x\"/>")), ctx);
	std::vector<std::string> chosen;
	for (const char *profile : {"MINIMUM", "BASIC WL", "BASIC", "EN16931", "EXTENDED", "EXTENDED-CTC-FR", "XRECHNUNG", ""}) {
		for (const char *spec : {"urn:cen.eu:en16931:2017", "urn:cen.eu:en16931:2017#conformant#urn:xeinkauf.de:kosit:extension:xrechnung_3.0"}) {
			Detection d;
			d.syntax = "cii";
			d.profile = profile;
			d.specification_id = spec;
			chosen.push_back(SchemaFor(d, cii));
		}
	}
	Detection u;
	u.syntax = "ubl";
	chosen.push_back(SchemaFor(u, inv));
	chosen.push_back(SchemaFor(u, cn));
	// KSeF FA(3) by its root element and namespace, whatever the detection says (ADR 0009 decision 10)
	auto fa3 = ParseXml(ByteView(std::string("<Faktura xmlns=\"http://crd.gov.pl/wzor/2025/06/25/13775/\"/>")), ctx);
	auto fa2 = ParseXml(ByteView(std::string("<Faktura xmlns=\"http://crd.gov.pl/wzor/2023/06/29/12648/\"/>")), ctx);
	CHECK(SchemaFor(Detection(), fa3) == "ksef-fa3");
	CHECK(SchemaFor(Detection(), fa2) == ""); // FA(2) is not covered
	chosen.push_back(SchemaFor(Detection(), fa3));
	for (auto &id : chosen) {
		INFO(id);
		CHECK(xsd::FindSchema(id) != nullptr);
	}
	// and every generated schema is reachable from some detection
	for (auto *s : xsd::AllSchemas()) {
		INFO(s->id);
		CHECK(std::find(chosen.begin(), chosen.end(), std::string(s->id)) != chosen.end());
	}
}

// ---- invalid UTF-8 makes the document invalid (libxml2 / xmllint reject it) ---------------------------------

static std::string SlurpV(const std::string &path) {
	std::ifstream f(path, std::ios::binary);
	REQUIRE(f.good());
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

static std::string MinimumWithSellerTailV(const std::string &tail) {
	auto xml = SlurpV("test/data/committed/akretion/xml/factur-x-minimum.xml");
	auto at = xml.find("LE FOURNISSEUR</ram:Name>");
	REQUIRE(at != std::string::npos);
	xml.insert(at + std::string("LE FOURNISSEUR").size(), tail);
	return xml;
}

TEST_CASE("validate: invalid UTF-8 is an xml.encoding error row", "[validate][xml][encoding]") {
	auto xml = MinimumWithSellerTailV("\xFC");
	ParseContext ctx;
	auto res = ValidateDocuments(ByteView(xml), ctx);
	REQUIRE(res.size() == 1);
	size_t n = 0;
	for (auto &r : res[0].rows) {
		if (r.rule == "xml.encoding") {
			n++;
			CHECK(r.severity == "error");
			CHECK(r.kind == "syntax");
			CHECK(r.message.find("1 invalid UTF-8 byte sequence(s) replaced by U+FFFD") == 0);
		}
	}
	CHECK(n == 1);
	CHECK(res[0].schema == "cii-minimum"); // the XSD still ran
}

TEST_CASE("validate: a valid UTF-8 file has no xml.encoding row", "[validate][xml][encoding]") {
	auto xml = MinimumWithSellerTailV("\xC3\xBC");
	ParseContext ctx;
	auto res = ValidateDocuments(ByteView(xml), ctx);
	REQUIRE(res.size() == 1);
	for (auto &r : res[0].rows) {
		CHECK(r.rule != "xml.encoding");
	}
}

TEST_CASE("validate: a correctly declared Latin-1 file has no xml.encoding row", "[validate][xml][encoding]") {
	auto xml = MinimumWithSellerTailV("\xFC");
	xml.erase(0, 3);
	auto d = xml.find("encoding='UTF-8'");
	REQUIRE(d != std::string::npos);
	xml.replace(d, std::string("encoding='UTF-8'").size(), "encoding=\"ISO-8859-1\"");
	ParseContext ctx;
	auto res = ValidateDocuments(ByteView(xml), ctx);
	REQUIRE(res.size() == 1);
	for (auto &r : res[0].rows) {
		CHECK(r.rule != "xml.encoding");
	}
}
