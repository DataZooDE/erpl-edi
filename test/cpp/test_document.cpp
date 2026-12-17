#include "catch.hpp"
#include "edi_document.hpp"
#include "edi_pdf.hpp"

#include <fstream>
#include <map>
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

TEST_CASE("Factur-X 1.0 guideline IDs and ZUGFeRD 1.0 are mapped", "[document]") {
	// Factur-X 1.0 (urn:factur-x.eu:1p0:basic) is CII D16B: it must map.
	auto docs = ParseFile("test/data/committed/akretion/xml/factur-x-basic.xml");
	REQUIRE(docs.size() == 1);
	CHECK(docs[0].detection.version == "1.0");
	CHECK(docs[0].document_json.find("\"number\":\"F20260023\"") != std::string::npos);
	CHECK(docs[0].warnings.empty());

	// ZUGFeRD 1.0 (root CrossIndustryDocument) is mapped through the CII dialect switch (ADR 0009, decision 11).
	docs = ParseFile("test/data/committed/akretion/xml/zugferd-comfort.xml");
	REQUIRE(docs.size() == 1);
	REQUIRE(docs[0].invoice);
	CHECK(docs[0].document_json.find("\"number\":\"471102\"") != std::string::npos);
	CHECK(docs[0].warnings.empty());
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

TEST_CASE("a flate bomb with its tail cut off is still limit.decoded_bytes, not pdf.damaged", "[document][hostile][damaged]") {
	auto bytes = SlurpFile("test/data/hostile/pdf/flate_bomb.pdf");
	REQUIRE(bytes.size() > 25);
	bytes.resize(bytes.size() - 25); // no startxref: the file is "damaged"
	ParseContext ctx;
	try {
		ParseDocuments(ByteView(bytes), ctx, ParseOptions());
		FAIL("expected EdiError");
	} catch (EdiError &e) {
		CHECK(e.diag.rule == "limit.decoded_bytes");
		CHECK(e.diag.kind == DiagKind::Limit);
		CHECK(e.diag.message.find("(the PDF is also damaged: ") != std::string::npos);
	}
}

// ---- damaged / truncated PDFs (pdf.damaged) -----------------------------------------------------------------

static const char *const ZF_PDF = "test/data/committed/akretion/pdf/invoice_EN16931.pdf";

static std::vector<Diagnostic> WarningsNamed(const ParsedDocument &d, const std::string &rule) {
	std::vector<Diagnostic> out;
	for (auto &w : d.warnings) {
		if (w.rule == rule) {
			out.push_back(w);
		}
	}
	return out;
}

TEST_CASE("a ZUGFeRD PDF truncated early is an error pdf.damaged, not format none", "[document][pdf][damaged]") {
	auto full = SlurpFile(ZF_PDF);
	// the catalogue (and so the file specs) sits at byte 36354 of this file; the two embedded streams are earlier
	for (size_t keep : {size_t(2000), size_t(5000), size_t(30000)}) {
		INFO("kept bytes: " << keep);
		auto cut = full.substr(0, keep);
		ParseContext ctx;
		try {
			ParseDocuments(ByteView(cut), ctx, ParseOptions());
			FAIL("expected pdf.damaged");
		} catch (const EdiError &e) {
			CHECK(e.diag.rule == "pdf.damaged");
			CHECK(e.diag.severity == Severity::Error);
			CHECK(e.diag.message.find("the PDF is damaged: ") == 0);
			CHECK(e.diag.message.find("no embedded e-invoice could be found in what is left") != std::string::npos);
			CHECK(e.diag.message.find("[") == std::string::npos); // the rule is appended by the DuckDB layer
		}
	}
}

TEST_CASE("a PDF that lost only its trailer still gives the invoice, with a pdf.damaged warning", "[document][pdf][damaged]") {
	auto full = SlurpFile(ZF_PDF);
	auto cut = full.substr(0, full.size() - 25); // "startxref\n301383\n%%EOF\n" gone
	ParseContext ctx;
	auto docs = ParseDocuments(ByteView(cut), ctx, ParseOptions());
	REQUIRE(docs.size() == 1);
	CHECK(docs[0].detection.format == "zugferd");
	CHECK(docs[0].document_json.find("\"payable\":\"104.90\"") != std::string::npos);
	auto w = WarningsNamed(docs[0], "pdf.damaged");
	REQUIRE(w.size() == 1);
	CHECK(w[0].severity == Severity::Warning);
	CHECK(w[0].message.find("the PDF is damaged: ") == 0);
	CHECK(w[0].message.find("the embedded invoice was recovered") != std::string::npos);
}

TEST_CASE("an intact PDF has no pdf.damaged", "[document][pdf][damaged]") {
	auto docs = ParseFile(ZF_PDF);
	REQUIRE(docs.size() == 1);
	CHECK(docs[0].detection.format == "zugferd");
	CHECK(WarningsNamed(docs[0], "pdf.damaged").empty());
}

TEST_CASE("a complete PDF without an invoice is format none, no error, no warning", "[document][pdf][damaged]") {
	std::string pdf = "%PDF-1.7\n";
	size_t o1 = pdf.size();
	pdf += "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n";
	size_t o2 = pdf.size();
	pdf += "2 0 obj\n<< /Type /Pages /Kids [] /Count 0 >>\nendobj\n";
	size_t xpos = pdf.size();
	char line[64];
	pdf += "xref\n0 3\n0000000000 65535 f \n";
	snprintf(line, sizeof(line), "%010zu 00000 n \n", o1);
	pdf += line;
	snprintf(line, sizeof(line), "%010zu 00000 n \n", o2);
	pdf += line;
	pdf += "trailer\n<< /Size 3 /Root 1 0 R >>\nstartxref\n" + std::to_string(xpos) + "\n%%EOF\n";
	ParseContext ctx;
	auto docs = ParseDocuments(ByteView(pdf), ctx, ParseOptions());
	REQUIRE(docs.size() == 1);
	CHECK(docs[0].detection.format == "none");
	CHECK(docs[0].warnings.empty());
}

// ---- encoding: invalid UTF-8 is repaired, but never silently (xml.encoding) ----------------------------------

static const char *const FX_MIN = "test/data/committed/akretion/xml/factur-x-minimum.xml";

// The Factur-X MINIMUM fixture with the seller name "LE FOURNISSEUR" followed by `tail` (raw bytes).
static std::string MinimumWithSellerTail(const std::string &tail) {
	auto xml = SlurpFile(FX_MIN);
	auto at = xml.find("LE FOURNISSEUR</ram:Name>");
	REQUIRE(at != std::string::npos);
	xml.insert(at + std::string("LE FOURNISSEUR").size(), tail);
	return xml;
}

TEST_CASE("invalid UTF-8 in a file that declares UTF-8 gives an xml.encoding warning", "[document][xml][encoding]") {
	auto xml = MinimumWithSellerTail("\xFC");
	size_t at = xml.find('\xFC');
	REQUIRE(at != std::string::npos);
	ParseContext ctx;
	auto docs = ParseDocuments(ByteView(xml), ctx, ParseOptions());
	REQUIRE(docs.size() == 1);
	REQUIRE(docs[0].invoice);
	CHECK(docs[0].invoice->seller.name == "LE FOURNISSEUR\xEF\xBF\xBD");
	auto w = WarningsNamed(docs[0], "xml.encoding");
	REQUIRE(w.size() == 1);
	CHECK(w[0].severity == Severity::Warning);
	CHECK(w[0].message == "1 invalid UTF-8 byte sequence(s) replaced by U+FFFD; the file declares UTF-8 but is "
	                      "probably Latin-1 or Windows-1252 (first at byte " + std::to_string(at) + ")");
}

TEST_CASE("xml.encoding counts every replaced sequence and reports the first", "[document][xml][encoding]") {
	auto xml = MinimumWithSellerTail("\xFC\xE4 \xF6");
	size_t at = xml.find('\xFC');
	ParseContext ctx;
	auto docs = ParseDocuments(ByteView(xml), ctx, ParseOptions());
	auto w = WarningsNamed(docs.at(0), "xml.encoding");
	REQUIRE(w.size() == 1);
	CHECK(w[0].message.find("3 invalid UTF-8 byte sequence(s) replaced by U+FFFD") == 0);
	CHECK(w[0].message.find("(first at byte " + std::to_string(at) + ")") != std::string::npos);
}

TEST_CASE("a Latin-1 file that declares ISO-8859-1 decodes correctly and gives no warning", "[document][xml][encoding]") {
	auto xml = MinimumWithSellerTail("\xFC");
	// no BOM, declared Latin-1
	REQUIRE(xml.compare(0, 3, "\xEF\xBB\xBF") == 0);
	xml.erase(0, 3);
	auto d = xml.find("encoding='UTF-8'");
	REQUIRE(d != std::string::npos);
	xml.replace(d, std::string("encoding='UTF-8'").size(), "encoding=\"ISO-8859-1\"");
	ParseContext ctx;
	auto docs = ParseDocuments(ByteView(xml), ctx, ParseOptions());
	REQUIRE(docs.size() == 1);
	REQUIRE(docs[0].invoice);
	CHECK(docs[0].invoice->seller.name == "LE FOURNISSEUR\xC3\xBC"); // u-umlaut
	CHECK(WarningsNamed(docs[0], "xml.encoding").empty());
}

TEST_CASE("every Latin-1 alias decodes the same way, without a warning", "[document][xml][encoding]") {
	for (const char *alias : {"latin-1", "LATIN1", "l1", "iso_8859-1", "ISO8859-1", "IBM819"}) {
		auto xml = MinimumWithSellerTail("\xFC");
		xml.erase(0, 3);
		auto d = xml.find("encoding='UTF-8'");
		REQUIRE(d != std::string::npos);
		xml.replace(d, std::string("encoding='UTF-8'").size(), std::string("encoding=\"") + alias + "\"");
		ParseContext ctx;
		auto docs = ParseDocuments(ByteView(xml), ctx, ParseOptions());
		INFO(alias);
		REQUIRE(docs.size() == 1);
		REQUIRE(docs[0].invoice);
		CHECK(docs[0].invoice->seller.name == "LE FOURNISSEUR\xC3\xBC");
		CHECK(WarningsNamed(docs[0], "xml.encoding").empty());
	}
}

TEST_CASE("an unsupported declared encoding is always an xml.encoding warning", "[document][xml][encoding]") {
	// windows-1251: 0xD0 0xB0 happens to be valid UTF-8 (Cyrillic small a), so no byte is invalid
	auto xml = MinimumWithSellerTail("\xD0\xB0");
	xml.erase(0, 3);
	auto d = xml.find("encoding='UTF-8'");
	REQUIRE(d != std::string::npos);
	xml.replace(d, std::string("encoding='UTF-8'").size(), "encoding=\"windows-1251\"");
	ParseContext ctx;
	auto docs = ParseDocuments(ByteView(xml), ctx, ParseOptions());
	REQUIRE(docs.size() == 1);
	auto w = WarningsNamed(docs[0], "xml.encoding");
	REQUIRE(w.size() == 1);
	CHECK(w[0].message == "the file declares the encoding 'windows-1251', which is not supported; it was read as "
	                      "UTF-8, so non-ASCII characters may be wrong");
}

TEST_CASE("a Windows-1252 file is charged to the decoded budget, not the input size", "[document][xml][encoding]") {
	// 3 bytes of UTF-8 per euro sign: the converted text is ~3x the file
	auto xml = MinimumWithSellerTail(std::string(20000, '\x80'));
	xml.erase(0, 3);
	auto d = xml.find("encoding='UTF-8'");
	REQUIRE(d != std::string::npos);
	xml.replace(d, std::string("encoding='UTF-8'").size(), "encoding=\"windows-1252\"");
	Limits limits;
	limits.max_input_bytes = xml.size() + 10; // the file fits; its UTF-8 form would not
	ParseContext ctx(limits);
	auto docs = ParseDocuments(ByteView(xml), ctx, ParseOptions());
	REQUIRE(docs.size() == 1);
	CHECK(WarningsNamed(docs[0], "xml.encoding").empty());
}

TEST_CASE("windows-1252 maps its 0x80-0x9F range", "[document][xml][encoding]") {
	auto xml = MinimumWithSellerTail("\x80");
	xml.erase(0, 3);
	auto d = xml.find("encoding='UTF-8'");
	REQUIRE(d != std::string::npos);
	xml.replace(d, std::string("encoding='UTF-8'").size(), "encoding=\"windows-1252\"");
	ParseContext ctx;
	auto docs = ParseDocuments(ByteView(xml), ctx, ParseOptions());
	REQUIRE(docs.size() == 1);
	REQUIRE(docs[0].invoice);
	CHECK(docs[0].invoice->seller.name == "LE FOURNISSEUR\xE2\x82\xAC"); // euro sign
	CHECK(WarningsNamed(docs[0], "xml.encoding").empty());
}

TEST_CASE("a file with valid UTF-8 (umlauts) has no xml.encoding warning", "[document][xml][encoding]") {
	auto xml = MinimumWithSellerTail("\xC3\xBC");
	ParseContext ctx;
	auto docs = ParseDocuments(ByteView(xml), ctx, ParseOptions());
	REQUIRE(docs.at(0).invoice);
	CHECK(docs[0].invoice->seller.name == "LE FOURNISSEUR\xC3\xBC");
	CHECK(WarningsNamed(docs[0], "xml.encoding").empty());
}

TEST_CASE("xml.encoding is reported with map and raw switched off too", "[document][xml][encoding]") {
	auto xml = MinimumWithSellerTail("\xFC");
	ParseOptions opts;
	opts.map = false;
	opts.include_raw = false;
	ParseContext ctx;
	auto docs = ParseDocuments(ByteView(xml), ctx, opts);
	CHECK(WarningsNamed(docs.at(0), "xml.encoding").size() == 1);
}

// ---- clearer errors for inbox debris ---------------------------------------------------------------------------

static EdiError CatchUnknown(const std::string &bytes) {
	ParseContext ctx;
	try {
		ParseDocuments(ByteView(bytes), ctx, ParseOptions());
	} catch (const EdiError &e) {
		return e;
	}
	FAIL("expected an EdiError");
	return EdiError(Diagnostic());
}

static const std::string TAIL = "; expected an e-invoice PDF or XML";

TEST_CASE("an empty file is read.empty", "[document][unknown]") {
	auto e = CatchUnknown("");
	CHECK(e.diag.rule == "read.empty");
	CHECK(e.diag.severity == Severity::Error);
	CHECK(e.diag.message == "the file is empty (0 bytes)");
}

TEST_CASE("HTML pages are named as such", "[document][unknown]") {
	auto e = CatchUnknown("<!DOCTYPE html>\n<html><head><title>Login</title></head><body>Please sign in</body></html>");
	CHECK(e.diag.rule == "detect.unknown");
	CHECK(e.diag.message == "not a supported business document: an HTML page (starts with <!DOCTYPE html)" + TAIL);
	e = CatchUnknown("  \r\n<HTML><body>x</body></HTML>");
	CHECK(e.diag.rule == "detect.unknown");
	CHECK(e.diag.message == "not a supported business document: an HTML page (starts with <html)" + TAIL);
}

TEST_CASE("images, archives and plain text are named", "[document][unknown]") {
	auto msg = [](const std::string &b) {
		auto e = CatchUnknown(b);
		CHECK(e.diag.rule == "detect.unknown");
		return e.diag.message;
	};
	CHECK(msg(std::string("\xFF\xD8\xFF\xE0\x00\x10JFIF\x00", 11)) == "not a supported business document: a JPEG image" + TAIL);
	CHECK(msg(std::string("\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR", 16)) == "not a supported business document: a PNG image" + TAIL);
	CHECK(msg("GIF89a\x01\x00\x01\x00") == "not a supported business document: a GIF image" + TAIL);
	CHECK(msg(std::string("PK\x03\x04\x14\x00\x06\x00", 8)) ==
	      "not a supported business document: a ZIP archive or Office document (starts with PK)" + TAIL);
	CHECK(msg("Apache License\nVersion 2.0") ==
	      "not a supported business document: looks like plain text (starts with 'Apache License?V...')" + TAIL);
}

TEST_CASE("plain text and binary echo at most 16 characters", "[document][unknown]") {
	std::string text(5000, 'a');
	auto m = CatchUnknown(text).diag.message;
	CHECK(m.find(std::string(17, 'a')) == std::string::npos);
	CHECK(m.size() < 160);
	std::string bin("\x1F\x8B\x08\x00\x00\x00\x00\x00\x02\xFF\x03\x04\x05", 13);
	m = CatchUnknown(bin).diag.message;
	CHECK(m == "not a supported business document: unrecognised binary data (first bytes 1F 8B 08 00 00 00 00 00 ...)" + TAIL);
	m = CatchUnknown(std::string("\x00\x01", 2)).diag.message;
	CHECK(m == "not a supported business document: unrecognised binary data (first bytes 00 01)" + TAIL);
	std::string big(100000, '\x01');
	m = CatchUnknown(big).diag.message;
	CHECK(m.size() < 160);
}

TEST_CASE("well-formed XML that is not a business document names its root element", "[document][unknown]") {
	std::string xml = "<?xml version=\"1.0\"?><catalog xmlns=\"urn:example:books\"><book/></catalog>";
	ParseContext ctx;
	auto docs = ParseDocuments(ByteView(xml), ctx, ParseOptions());
	REQUIRE(docs.size() == 1);
	CHECK(docs[0].detection.format == "unknown");
	CHECK(docs[0].detection.root == "{urn:example:books}catalog");
	CHECK(DescribeUnknownXml(docs[0].detection) ==
	      "well-formed XML, but not a supported business document (root element <catalog> in namespace 'urn:example:books')");
	xml = "<plain/>";
	docs = ParseDocuments(ByteView(xml), ctx, ParseOptions());
	CHECK(docs[0].detection.root == "plain");
	CHECK(DescribeUnknownXml(docs[0].detection) ==
	      "well-formed XML, but not a supported business document (root element <plain>)");
}

TEST_CASE("a recognised document also carries its root element", "[document][unknown]") {
	auto docs = ParseFile("test/data/committed/akretion/xml/factur-x-minimum.xml");
	CHECK(docs.at(0).detection.root ==
	      "{urn:un:unece:uncefact:data:standard:CrossIndustryInvoice:100}CrossIndustryInvoice");
}

// ---- truncated XML ----------------------------------------------------------------------------------------------

static EdiError CatchXml(const std::string &bytes) {
	ParseContext ctx;
	try {
		ParseXml(ByteView(bytes), ctx);
	} catch (const EdiError &e) {
		return e;
	}
	FAIL("expected an EdiError");
	return EdiError(Diagnostic());
}

// "the XML ends unexpectedly at byte N (truncated file?)" with N within a few bytes of the end.
static void CheckTruncatedMessage(const EdiError &e, size_t size) {
	CHECK(e.diag.rule == "xml.malformed");
	const std::string pre = "the XML ends unexpectedly at byte ";
	const std::string post = " (truncated file?)";
	REQUIRE(e.diag.message.compare(0, pre.size(), pre) == 0);
	REQUIRE(e.diag.message.size() > pre.size() + post.size());
	CHECK(e.diag.message.compare(e.diag.message.size() - post.size(), post.size(), post) == 0);
	size_t n = std::stoull(e.diag.message.substr(pre.size(), e.diag.message.size() - pre.size() - post.size()));
	CHECK(n <= size);
	CHECK(n + 8 >= size);
}

TEST_CASE("a real invoice cut off in the middle of an element says the XML ends unexpectedly", "[xml][truncated]") {
	auto xml = SlurpFile("test/data/committed/akretion/xml/factur-x-minimum.xml");
	auto at = xml.find("LE FOURNISSEUR");
	REQUIRE(at != std::string::npos);
	for (size_t keep : {at + 5, at + 14}) { // inside the text, right before "</ram:Name>"
		INFO("kept " << keep);
		auto cut = xml.substr(0, keep);
		CheckTruncatedMessage(CatchXml(cut), cut.size());
	}
	auto tag = xml.find("<ram:Name>");
	auto cut = xml.substr(0, tag + 4); // inside a start tag
	CheckTruncatedMessage(CatchXml(cut), cut.size());
	cut = xml.substr(0, xml.size() - 20); // inside the last end tag(s)
	CheckTruncatedMessage(CatchXml(cut), cut.size());
}

TEST_CASE("a real invoice cut off in the middle of a comment says the XML ends unexpectedly", "[xml][truncated]") {
	auto xml = SlurpFile("test/data/committed/akretion/xml/factur-x-en16931.xml");
	auto c = xml.find("<!--");
	REQUIRE(c != std::string::npos);
	auto cut = xml.substr(0, c + 12);
	CheckTruncatedMessage(CatchXml(cut), cut.size());
}

TEST_CASE("an error in the middle of the file keeps the byte-offset message", "[xml][truncated]") {
	auto xml = SlurpFile("test/data/committed/akretion/xml/factur-x-minimum.xml");
	auto at = xml.find("</ram:Name>");
	REQUIRE(at != std::string::npos);
	xml.replace(at, 11, "</ram:Nam>");
	auto e = CatchXml(xml);
	CHECK(e.diag.rule == "xml.malformed");
	CHECK(e.diag.message.find("malformed XML: ") == 0);
	CHECK(e.diag.message.find("truncated") == std::string::npos);
}

// ---- several invoice candidates in one PDF (pdf.multiple_candidates) ------------------------------------------

namespace {

struct EmbeddedXml {
	std::string name;
	std::string xml;
	std::string relationship; // "" = none
};

// A classic-xref PDF whose /AF array lists one filespec per embedded XML (uncompressed streams).
std::string PdfWithAttachments(const std::vector<EmbeddedXml> &files) {
	std::map<int, std::string> objs;
	std::string af;
	for (size_t i = 0; i < files.size(); i++) {
		int spec = 10 + 2 * static_cast<int>(i), stream = spec + 1;
		af += std::to_string(spec) + " 0 R ";
		objs[spec] = "<< /Type /Filespec /UF (" + files[i].name + ") " +
		             (files[i].relationship.empty() ? "" : "/AFRelationship /" + files[i].relationship + " ") +
		             "/EF << /F " + std::to_string(stream) + " 0 R >> >>";
		objs[stream] = "<< /Type /EmbeddedFile /Subtype /text#2Fxml /Length " + std::to_string(files[i].xml.size()) +
		               " >>\nstream\n" + files[i].xml + "\nendstream";
	}
	objs[1] = "<< /Type /Catalog /Pages 2 0 R /AF [" + af + "] >>";
	objs[2] = "<< /Type /Pages /Kids [] /Count 0 >>";
	std::string out = "%PDF-1.7\n";
	std::map<int, size_t> off;
	for (auto &kv : objs) {
		off[kv.first] = out.size();
		out += std::to_string(kv.first) + " 0 obj\n" + kv.second + "\nendobj\n";
	}
	size_t xpos = out.size();
	int size = objs.rbegin()->first + 1;
	out += "xref\n0 " + std::to_string(size) + "\n";
	for (int i = 0; i < size; i++) {
		char line[40];
		if (off.count(i)) {
			snprintf(line, sizeof(line), "%010zu 00000 n \n", off[i]);
		} else {
			snprintf(line, sizeof(line), "0000000000 65535 f \n");
		}
		out += line;
	}
	out += "trailer\n<< /Size " + std::to_string(size) + " /Root 1 0 R >>\nstartxref\n" + std::to_string(xpos) + "\n%%EOF\n";
	return out;
}

} // namespace

TEST_CASE("two invoice attachments: the best-ranked is read, the other is named in a warning", "[document][pdf][multiple]") {
	auto minimum = SlurpFile("test/data/committed/akretion/xml/factur-x-minimum.xml");
	auto basic = SlurpFile("test/data/committed/akretion/xml/factur-x-basic.xml");
	// xrechnung.xml is listed first in the file, factur-x.xml ranks higher
	auto pdf = PdfWithAttachments({{"xrechnung.xml", basic, "Alternative"}, {"factur-x.xml", minimum, "Alternative"}});
	ParseContext ctx;
	auto docs = ParseDocuments(ByteView(pdf), ctx, ParseOptions());
	REQUIRE(docs.size() == 1);
	CHECK(docs[0].detection.profile == "MINIMUM");
	auto w = WarningsNamed(docs[0], "pdf.multiple_candidates");
	REQUIRE(w.size() == 1);
	CHECK(w[0].severity == Severity::Warning);
	CHECK(w[0].message == "the PDF carries 2 e-invoice attachments; read 'factur-x.xml', ignored 'xrechnung.xml' "
	                      "(see pdf_attachments() for all)");
}

TEST_CASE("one invoice attachment next to unrelated files gives no pdf.multiple_candidates", "[document][pdf][multiple]") {
	auto minimum = SlurpFile("test/data/committed/akretion/xml/factur-x-minimum.xml");
	auto pdf = PdfWithAttachments({{"factur-x.xml", minimum, "Alternative"}, {"notes.xml", "<n/>", "Supplement"}});
	ParseContext ctx;
	auto docs = ParseDocuments(ByteView(pdf), ctx, ParseOptions());
	REQUIRE(docs.size() == 1);
	CHECK(WarningsNamed(docs[0], "pdf.multiple_candidates").empty());
}

TEST_CASE("pdf.multiple_candidates lists at most five ignored names", "[document][pdf][multiple]") {
	auto minimum = SlurpFile("test/data/committed/akretion/xml/factur-x-minimum.xml");
	std::vector<EmbeddedXml> files {{"factur-x.xml", minimum, "Alternative"}};
	for (int i = 1; i <= 7; i++) {
		files.push_back({"extra" + std::to_string(i) + ".xml", minimum, "Data"});
	}
	auto pdf = PdfWithAttachments(files);
	ParseContext ctx;
	auto docs = ParseDocuments(ByteView(pdf), ctx, ParseOptions());
	auto w = WarningsNamed(docs.at(0), "pdf.multiple_candidates");
	REQUIRE(w.size() == 1);
	CHECK(w[0].message == "the PDF carries 8 e-invoice attachments; read 'factur-x.xml', ignored 'extra1.xml', "
	                      "'extra2.xml', 'extra3.xml', 'extra4.xml', 'extra5.xml' and 2 more "
	                      "(see pdf_attachments() for all)");
}
