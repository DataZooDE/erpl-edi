#include "catch.hpp"
#include "edi_detect.hpp"
#include "edi_raw.hpp"
#include "edi_xml.hpp"

#include <fstream>
#include <sstream>

using namespace edi;

static Detection DetectFile(const std::string &path) {
	std::ifstream f(path, std::ios::binary);
	REQUIRE(f.good());
	std::stringstream ss;
	ss << f.rdbuf();
	auto bytes = ss.str();
	ParseContext ctx;
	return DetectXml(ParseXml(ByteView(bytes), ctx));
}

TEST_CASE("CII guideline ids map to format and profile", "[detect]") {
	// Guideline ids as published by FeRD / KoSIT / Peppol (BT-24).
	struct Case {
		const char *id, *format, *profile, *version;
	} cases[] = {
	    {"urn:factur-x.eu:1p0:minimum", "zugferd", "MINIMUM", "1.0"},
	    {"urn:factur-x.eu:1p0:basicwl", "zugferd", "BASIC WL", "1.0"},
	    {"urn:cen.eu:en16931:2017#compliant#urn:factur-x.eu:1p0:basic", "zugferd", "BASIC", "1.0"},
	    {"urn:cen.eu:en16931:2017", "zugferd", "EN16931", ""},
	    {"urn:cen.eu:en16931:2017#conformant#urn:factur-x.eu:1p0:extended", "zugferd", "EXTENDED", "1.0"},
	    {"urn:cen.eu:en16931:2017#compliant#urn:xeinkauf.de:kosit:xrechnung_3.0", "xrechnung", "XRECHNUNG", "3.0"},
	    {"urn:cen.eu:en16931:2017#compliant#urn:xoev-de:kosit:standard:xrechnung_2.3", "xrechnung", "XRECHNUNG", "2.3"},
	    {"urn:zugferd.de:2p0:basicwl", "zugferd", "BASIC WL", "2.0"},
	    {"urn:example:something-else", "cii", "", ""},
	};
	for (auto &c : cases) {
		Detection d;
		ClassifyCiiGuideline(c.id, d);
		INFO(c.id);
		CHECK(d.format == c.format);
		CHECK(d.profile == c.profile);
		CHECK(d.version == c.version);
	}
}

TEST_CASE("Detection of real fixtures from content", "[detect]") {
	auto d = DetectFile("test/data/committed/kosit/standard/01.01a-INVOICE_ubl.xml");
	CHECK(d.format == "xrechnung");
	CHECK(d.syntax == "ubl");
	CHECK(d.document_class == "invoice");
	CHECK(d.version == "3.0");

	d = DetectFile("test/data/committed/akretion/xml/order-x-basic.xml");
	CHECK(d.format == "order-x");
	CHECK(d.document_class == "order");
	CHECK(d.profile == "BASIC");

	d = DetectFile("test/data/committed/akretion/xml/zugferd-comfort.xml");
	CHECK(d.format == "zugferd");
	CHECK(d.version == "1.0");
	CHECK(d.profile == "COMFORT");
}

TEST_CASE("raw view groups repeated elements and keeps attributes", "[raw]") {
	std::string xml = R"(<rsm:CrossIndustryInvoice xmlns:rsm="urn:un:unece:uncefact:data:standard:CrossIndustryInvoice:100" xmlns:ram="urn:un:unece:uncefact:data:standard:ReusableAggregateBusinessInformationEntity:100"><ram:Note>a</ram:Note><ram:Amount currencyID="EUR">1.50</ram:Amount><ram:Note>b "q"</ram:Note><x:Ext xmlns:x="urn:other">e</x:Ext></rsm:CrossIndustryInvoice>)";
	ParseContext ctx;
	auto json = RawJson(ParseXml(ByteView(xml), ctx));
	CHECK(json == R"({"rsm:CrossIndustryInvoice":{"ram:Note":["a","b \"q\""],"ram:Amount":{"@currencyID":"EUR","#text":"1.50"},"Ext":"e"}})");
}
