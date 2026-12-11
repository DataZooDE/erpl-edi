#include "catch.hpp"
#include "edi_document.hpp"
#include "edi_pdf.hpp"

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

// ---- attachment isolation (F4) and the lazy-decode guarantee through the real selector -------------------

static std::string SlurpFile(const std::string &path) {
	std::ifstream f(path, std::ios::binary);
	REQUIRE(f.good());
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

TEST_CASE("ParseDocuments on lazy_big.pdf never decodes the 300 MiB attachment", "[document][hostile][lazy]") {
	auto bytes = SlurpFile("test/data/hostile/pdf/lazy_big.pdf");
	REQUIRE(bytes.size() < 2 * 1024 * 1024);
	ParseContext ctx;
	auto docs = ParseDocuments(ByteView(bytes), ctx, ParseOptions());
	REQUIRE(docs.size() == 1);
	CHECK(docs[0].detection.format == "zugferd");
	CHECK(docs[0].detection.container == "pdf");
	CHECK(ctx.decoded() < 1024 * 1024);
}

TEST_CASE("decode-all ReadPdf on lazy_big.pdf lists both attachments, the huge one undecoded", "[pdf][hostile][lazy]") {
	auto bytes = SlurpFile("test/data/hostile/pdf/lazy_big.pdf");
	ParseContext ctx;
	auto info = ReadPdf(ByteView(bytes), ctx);
	REQUIRE(info.attachments.size() == 2);
	const PdfAttachment *fx = nullptr, *big = nullptr;
	for (auto &a : info.attachments) {
		(a.name == "factur-x.xml" ? fx : big) = &a;
	}
	REQUIRE(fx);
	REQUIRE(big);
	CHECK(fx->decoded);
	CHECK(!fx->content.empty());
	CHECK(fx->decode_error.empty());
	CHECK(big->name == "big.bin");
	CHECK(!big->decoded);
	CHECK(big->content.empty());
	CHECK(big->decode_error.find("[limit.decoded_bytes]") != std::string::npos);
	CHECK(big->decode_error.size() < 300);
	// the failed attachment's partial output is not charged against the budget
	CHECK(ctx.decoded() == fx->content.size());
}

TEST_CASE("corrupt_supplement.pdf: the invoice survives a corrupt candidate, with a warning", "[document][hostile][f4]") {
	auto docs = ParseFile("test/data/hostile/pdf/corrupt_supplement.pdf");
	REQUIRE(docs.size() == 1);
	CHECK(docs[0].detection.format == "zugferd");
	CHECK(docs[0].detection.container == "pdf");
	CHECK(docs[0].document_json.find("\"number\":\"INV-ISO-1\"") != std::string::npos);
	CHECK(docs[0].document_json.find("\"payable\":\"119.00\"") != std::string::npos);
	int skipped = 0;
	for (auto &w : docs[0].warnings) {
		if (w.rule == "pdf.attachment_skipped") {
			skipped++;
			CHECK(w.severity == Severity::Warning);
			CHECK(w.location.find("supplement.xml") != std::string::npos);
			CHECK(w.message.find("pdf.malformed") != std::string::npos);
			CHECK(w.message.size() < 300);
		}
	}
	CHECK(skipped == 1);
}

TEST_CASE("corrupt_invoice_only.pdf: a candidate that fails and nothing else is an error, not 'none'", "[document][hostile][f4]") {
	auto bytes = SlurpFile("test/data/hostile/pdf/corrupt_invoice_only.pdf");
	ParseContext ctx;
	try {
		ParseDocuments(ByteView(bytes), ctx, ParseOptions());
		FAIL("expected EdiError");
	} catch (EdiError &e) {
		CHECK(e.diag.rule == "pdf.malformed");
	}
}

TEST_CASE("flate_bomb.pdf through ParseDocuments is still limit.decoded_bytes", "[document][hostile][f4]") {
	auto bytes = SlurpFile("test/data/hostile/pdf/flate_bomb.pdf");
	ParseContext ctx;
	try {
		ParseDocuments(ByteView(bytes), ctx, ParseOptions());
		FAIL("expected EdiError");
	} catch (EdiError &e) {
		CHECK(e.diag.rule == "limit.decoded_bytes");
		CHECK(e.diag.kind == DiagKind::Limit);
	}
}
