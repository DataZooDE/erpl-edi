#include "catch.hpp"
#include "edi_document.hpp"

#include <fstream>
#include <sstream>

using namespace edi;

static std::vector<ParsedDocument> ParseFile(const std::string &path) {
	std::ifstream f(path, std::ios::binary);
	REQUIRE(f.good());
	std::stringstream ss;
	ss << f.rdbuf();
	auto bytes = ss.str();
	ParseContext ctx;
	return ParseDocuments(ByteView(bytes), ctx, ParseOptions());
}

TEST_CASE("Factur-X 1.0 guideline IDs are mapped, ZUGFeRD 1.0 is raw only", "[document]") {
	// Factur-X 1.0 (urn:factur-x.eu:1p0:basic) is CII D16B: it must map.
	auto docs = ParseFile("test/data/committed/akretion/xml/factur-x-basic.xml");
	REQUIRE(docs.size() == 1);
	CHECK(docs[0].detection.version == "1.0");
	CHECK(docs[0].document_json.find("\"number\":\"F20260023\"") != std::string::npos);
	CHECK(docs[0].warnings.empty());

	// ZUGFeRD 1.0 (root CrossIndustryDocument) has no mapping yet: raw plus map.not_yet.
	docs = ParseFile("test/data/committed/akretion/xml/zugferd-comfort.xml");
	REQUIRE(docs.size() == 1);
	CHECK(docs[0].document_json.empty());
	REQUIRE(docs[0].warnings.size() == 1);
	CHECK(docs[0].warnings[0].rule == "map.not_yet");
	CHECK(!docs[0].raw_json.empty());
}

TEST_CASE("ZUGFeRD PDF: the embedded factur-x.xml is detected and mapped", "[document]") {
	auto docs = ParseFile("test/data/committed/akretion/pdf/invoice_EN16931.pdf");
	REQUIRE(docs.size() == 1);
	CHECK(docs[0].detection.container == "pdf");
	CHECK(docs[0].detection.format == "zugferd");
	CHECK(docs[0].detection.profile == "EN16931");
	CHECK(docs[0].document_json.find("\"payable\":\"104.90\"") != std::string::npos);
}

TEST_CASE("Neither PDF nor XML is detect.unknown", "[document]") {
	std::string text = "Apache License\nVersion 2.0";
	ParseContext ctx;
	try {
		ParseDocuments(ByteView(text), ctx, ParseOptions());
		FAIL("expected EdiError");
	} catch (EdiError &e) {
		CHECK(e.diag.rule == "detect.unknown");
	}
}
