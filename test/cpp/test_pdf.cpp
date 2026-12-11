#include "catch.hpp"
#include "edi_core.hpp"
#include "edi_document.hpp"
#include "edi_pdf.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <sstream>

using namespace edi;
namespace fs = std::filesystem;

// Expected values in this file come from tools independent of the implementation:
//  - `pdfdetach -list`, `qpdf --list-attachments --verbose`, `qpdf --qdf` (raw dictionaries: /AFRelationship,
//    /Desc, /Subtype, the XMP packet) on the real fixtures;
//  - for the generated hostile files, the values written by scripts/gen_hostile_pdfs.py (cross-checked with
//    `qpdf --check` and `qpdf --show-object`).

static std::string Slurp(const std::string &path) {
	std::ifstream f(path, std::ios::binary);
	REQUIRE(f.good());
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

static PdfInfo ReadFile(const std::string &path, Limits limits = Limits()) {
	auto bytes = Slurp(path);
	ParseContext ctx(limits);
	return ReadPdf(ByteView(bytes), ctx);
}

//! The first per-attachment decode failure ("[rule] message") of a decode-all read as a Diagnostic, rule "" if none.
static Diagnostic AttachmentFailure(const PdfInfo &info) {
	Diagnostic d;
	for (auto &a : info.attachments) {
		if (!a.decode_error.empty()) {
			auto close = a.decode_error.find("] ");
			REQUIRE(a.decode_error[0] == '[');
			REQUIRE(close != std::string::npos);
			d.rule = a.decode_error.substr(1, close - 1);
			d.message = a.decode_error.substr(close + 2);
			d.kind = d.rule.compare(0, 6, "limit.") == 0 ? DiagKind::Limit : DiagKind::Pdf;
			return d;
		}
	}
	return d;
}

//! Returns "kind/rule" of the EdiError a read throws, or of the first attachment that failed to decode on
//! its own (those no longer abort the read), or "" when everything works.
static std::string ErrorOf(const std::string &bytes, Limits limits = Limits()) {
	ParseContext ctx(limits);
	try {
		auto d = AttachmentFailure(ReadPdf(ByteView(bytes), ctx));
		return d.rule.empty() ? "" : std::string(ToString(d.kind)) + "/" + d.rule;
	} catch (const EdiError &e) {
		return std::string(ToString(e.diag.kind)) + "/" + e.diag.rule;
	}
}

static std::string ErrorOfFile(const std::string &path, Limits limits = Limits()) {
	return ErrorOf(Slurp(path), limits);
}

static const PdfAttachment *Find(const PdfInfo &info, const std::string &name) {
	for (auto &a : info.attachments) {
		if (a.name == name) {
			return &a;
		}
	}
	return nullptr;
}

static std::vector<std::string> PdfsUnder(const std::string &dir) {
	std::vector<std::string> out;
	if (!fs::exists(dir)) {
		return out;
	}
	for (auto &e : fs::recursive_directory_iterator(dir)) {
		if (!e.is_regular_file()) {
			continue;
		}
		auto ext = e.path().extension().string();
		std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
		if (ext == ".pdf") {
			out.push_back(e.path().string());
		}
	}
	std::sort(out.begin(), out.end());
	return out;
}

static const char *HOSTILE = "test/data/hostile/pdf/";

TEST_CASE("LooksLikePdf accepts the header within the first 1024 bytes", "[pdf]") {
	std::string a = "%PDF-1.7\n";
	CHECK(LooksLikePdf(ByteView(a)));
	std::string junk = std::string(100, 'x') + "%PDF-1.4\n";
	CHECK(LooksLikePdf(ByteView(junk)));
	std::string edge = std::string(1019, ' ') + "%PDF-1.4";
	CHECK(LooksLikePdf(ByteView(edge)));
	std::string late = std::string(1020, ' ') + "%PDF-1.4";
	CHECK_FALSE(LooksLikePdf(ByteView(late)));
	std::string xml = "<?xml version=\"1.0\"?><a/>";
	CHECK_FALSE(LooksLikePdf(ByteView(xml)));
	CHECK_FALSE(LooksLikePdf(ByteView()));
	std::string trunc = "%PDF";
	CHECK_FALSE(LooksLikePdf(ByteView(trunc)));
}

TEST_CASE("akretion invoice_EN16931.pdf: attachments, relationships and XMP", "[pdf]") {
	// pdfdetach -list: 2 embedded files, 1: Bon_de_livraison.pdf 2: factur-x.xml.
	// qpdf --qdf: Bon_de_livraison.pdf /AFRelationship /Unspecified /Desc () /Subtype /application#2fpdf;
	//             factur-x.xml /AFRelationship /Source /Desc (Factur-X XML file) /Subtype /text#2fxml.
	// XMP (qpdf --qdf): INVOICE / factur-x.xml / 1.0 / EN 16931.
	auto info = ReadFile("test/data/committed/akretion/pdf/invoice_EN16931.pdf");
	CHECK(info.is_pdf);
	CHECK(info.version == "1.6");
	REQUIRE(info.attachments.size() == 2);
	auto fx = Find(info, "factur-x.xml");
	REQUIRE(fx);
	CHECK(fx->relationship == "Source");
	CHECK(fx->mime == "text/xml");
	CHECK(fx->description == "Factur-X XML file");
	// pdfdetach -save 2: the file starts with a UTF-8 BOM (ef bb bf) before "<?xml"; content is returned raw.
	CHECK(fx->content.compare(0, 3, "\xEF\xBB\xBF") == 0);
	CHECK(fx->content.compare(3, 5, "<?xml") == 0);
	CHECK(fx->content.find("CrossIndustryInvoice") != std::string::npos);
	auto bon = Find(info, "Bon_de_livraison.pdf");
	REQUIRE(bon);
	CHECK(bon->relationship == "Unspecified");
	CHECK(bon->mime == "application/pdf");
	CHECK(bon->description == "");
	CHECK(bon->content.compare(0, 5, "%PDF-") == 0);
	CHECK(info.fx_document_type == "INVOICE");
	CHECK(info.fx_document_file_name == "factur-x.xml");
	CHECK(info.fx_version == "1.0");
	CHECK(info.fx_conformance_level == "EN 16931");
	CHECK(info.xmp.find("<fx:ConformanceLevel>EN 16931</fx:ConformanceLevel>") != std::string::npos);
}

TEST_CASE("committed FX corpus: every PDF yields its embedded invoice", "[pdf][corpus]") {
	// Attachment names per file: `pdfdetach -list` on each file. All carry exactly one invoice XML
	// (factur-x.xml or xrechnung.xml); the files below additionally embed other files.
	const std::map<std::string, size_t> counts = {
	    {"EN16931_Betriebskostenabrechnung.pdf", 2}, {"EN16931_Elektron.pdf", 3},
	    {"EN16931_Reisekostenabrechnung.pdf", 3},    {"XRECHNUNG_Betriebskostenabrechnung.pdf", 2},
	    {"XRECHNUNG_Elektron.pdf", 3},
	};
	auto files = PdfsUnder("test/data/committed/corpus/FX");
	REQUIRE(files.size() == 26);
	std::map<std::string, int> names_seen;
	for (auto &path : files) {
		INFO(path);
		auto info = ReadFile(path);
		auto base = fs::path(path).filename().string();
		size_t want = counts.count(base) ? counts.at(base) : 1;
		CHECK(info.attachments.size() == want);
		int invoices = 0;
		for (auto &a : info.attachments) {
			names_seen[a.name + " [" + a.relationship + "; " + a.mime + "]"]++;
			if (a.content.find("CrossIndustryInvoice") != std::string::npos) {
				invoices++;
				CHECK((a.name == "factur-x.xml" || a.name == "xrechnung.xml"));
			}
		}
		CHECK(invoices == 1);
		CHECK_FALSE(info.xmp.empty());
		CHECK_FALSE(info.fx_conformance_level.empty());
	}
	for (auto &kv : names_seen) {
		printf("  FX corpus attachment: %-90s x%d\n", kv.first.c_str(), kv.second);
	}
	CHECK(names_seen.count("factur-x.xml [Alternative; text/xml]") == 1);
	CHECK(names_seen.count("xrechnung.xml [Source; text/xml]") == 1);
}

TEST_CASE("xref stream + object stream + predictor: mustang B01_01_Einfach_fx.pdf", "[pdf]") {
	// Producer: WeasyPrint. grep: 1x /Type /XRef, 1x /Type /ObjStm, no classic xref; pdfdetach -list:
	// 1: factur-x.xml; qpdf --json: /AFRelationship /Data, /Desc "" , mime application/xml;
	// XMP has no fx:* properties (qpdf --qdf), so all four stay empty.
	const std::string path = "test/data/external/mustang-zf252/2. BASIC/B01_Einfach/B01_01_Einfach_fx.pdf";
	if (!fs::exists(path)) {
		SUCCEED("external fixture missing");
		return;
	}
	auto info = ReadFile(path);
	CHECK(info.version == "1.7");
	REQUIRE(info.attachments.size() == 1);
	auto &a = info.attachments[0];
	CHECK(a.name == "factur-x.xml");
	CHECK(a.relationship == "Data");
	CHECK(a.mime == "application/xml");
	CHECK(a.description == "");
	CHECK(a.content.compare(0, 5, "<?xml") == 0);
	CHECK(a.content.find("CrossIndustryInvoice") != std::string::npos);
	CHECK(a.content.size() == 11415); // pdfdetach -save 1
	CHECK_FALSE(info.xmp.empty());
	CHECK(info.fx_document_type == "");
	CHECK(info.fx_version == "");
}

TEST_CASE("xref stream + ObjStm built by gen_hostile_pdfs.py (qpdf-verified)", "[pdf]") {
	auto info = ReadFile(std::string(HOSTILE) + "xrefstream.pdf");
	REQUIRE(info.attachments.size() == 1); // name tree and /AF name the same filespec: de-duplicated
	auto &a = info.attachments[0];
	CHECK(a.name == "zugferd-invoice.xml");
	CHECK(a.relationship == "Alternative");
	CHECK(a.description == "Objstm invoice");
	CHECK(a.mime == "text/xml");
	CHECK(a.content.find("CrossIndustryInvoice") != std::string::npos);
}

TEST_CASE("third-party PDFs never crash: mustang-zf252 and corpus-zf2", "[pdf][corpus]") {
	for (const char *dir : {"test/data/external/mustang-zf252", "test/data/external/corpus-zf2"}) {
		auto files = PdfsUnder(dir);
		if (files.empty()) {
			continue;
		}
		int ok = 0, with_xml = 0, refused = 0;
		std::map<std::string, int> refusals;
		for (auto &path : files) {
			INFO(path);
			try {
				auto info = ReadFile(path);
				ok++;
				bool xml = false;
				for (auto &a : info.attachments) {
					if (a.content.find("CrossIndustry") != std::string::npos) {
						xml = true;
					}
				}
				with_xml += xml ? 1 : 0;
				// mustang *_fx.pdf: pdfdetach -list shows exactly one .xml for all of them.
				auto base = fs::path(path).filename().string();
				if (std::string(dir).find("mustang") != std::string::npos && base.size() > 7 &&
				    base.compare(base.size() - 7, 7, "_fx.pdf") == 0) {
					CHECK(xml);
				}
			} catch (const EdiError &e) {
				refused++;
				refusals[std::string(ToString(e.diag.kind)) + "/" + e.diag.rule]++;
			}
		}
		printf("  %s: %zu PDFs, %d parsed (%d with embedded invoice XML), %d refused\n", dir, files.size(), ok,
		       with_xml, refused);
		for (auto &kv : refusals) {
			printf("    refused %-24s x%d\n", kv.first.c_str(), kv.second);
		}
		CHECK(ok + refused == (int)files.size());
	}
}

// ---------------------------------------------------------------------------------------------
// Hostile battery (scripts/gen_hostile_pdfs.py)
// ---------------------------------------------------------------------------------------------

TEST_CASE("hostile: flate bomb stops early with limit.decoded_bytes", "[pdf][hostile]") {
	auto bytes = Slurp(std::string(HOSTILE) + "flate_bomb.pdf");
	REQUIRE(bytes.size() < 2 * 1024 * 1024); // small on disk, > 1 GiB when inflated
	auto t0 = std::chrono::steady_clock::now();
	CHECK(ErrorOf(bytes) == "limit/limit.decoded_bytes");
	auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
	CHECK(ms < 150000);
	// a tighter budget stops it even earlier
	Limits small;
	small.max_decoded_bytes = 1 << 20;
	CHECK(ErrorOf(bytes, small) == "limit/limit.decoded_bytes");
}

TEST_CASE("hostile: reference cycles and malformed structure", "[pdf][hostile]") {
	CHECK(ErrorOfFile(std::string(HOSTILE) + "kids_cycle.pdf") == "pdf/pdf.cycle");
	CHECK(ErrorOfFile(std::string(HOSTILE) + "kids_cycle_root.pdf") == "pdf/pdf.cycle");
	CHECK(ErrorOfFile(std::string(HOSTILE) + "prev_cycle.pdf") == "pdf/pdf.cycle");
	CHECK(ErrorOfFile(std::string(HOSTILE) + "self_length.pdf") == "pdf/pdf.cycle");
	CHECK(ErrorOfFile(std::string(HOSTILE) + "truncated.pdf") == "pdf/pdf.malformed");
	CHECK(ErrorOfFile(std::string(HOSTILE) + "absurd_size.pdf") == "pdf/pdf.absurd_size");
	CHECK(ErrorOfFile(std::string(HOSTILE) + "garbage.pdf") == "pdf/pdf.malformed");
}

TEST_CASE("hostile: absurd /Length falls back to endstream", "[pdf][hostile]") {
	// /Length 4000000000 is wrong; the stream ends at "endstream", so the content is still recovered.
	auto info = ReadFile(std::string(HOSTILE) + "absurd_length.pdf");
	REQUIRE(info.attachments.size() == 1);
	CHECK(info.attachments[0].content.find("CrossIndustryInvoice") != std::string::npos);
}

TEST_CASE("hostile: nesting depth", "[pdf][hostile]") {
	CHECK(ErrorOfFile(std::string(HOSTILE) + "nested_arrays.pdf") == "limit/limit.depth");
	CHECK(ErrorOfFile(std::string(HOSTILE) + "nested_dicts.pdf") == "limit/limit.depth");
}

TEST_CASE("hostile: encrypted PDFs are refused", "[pdf][hostile]") {
	auto bytes = Slurp(std::string(HOSTILE) + "encrypted.pdf");
	ParseContext ctx;
	try {
		ReadPdf(ByteView(bytes), ctx);
		FAIL("expected pdf.encrypted");
	} catch (const EdiError &e) {
		CHECK(e.diag.kind == DiagKind::Pdf);
		CHECK(e.diag.rule == "pdf.encrypted");
		CHECK(std::string(e.what()).find("ncrypted") != std::string::npos);
	}
}

TEST_CASE("hostile: attachment count and node limits", "[pdf][hostile]") {
	CHECK(ErrorOfFile(std::string(HOSTILE) + "many_files.pdf") == "limit/limit.attachments");
	Limits big;
	big.max_attachments = 5000;
	auto info = ReadFile(std::string(HOSTILE) + "many_files.pdf", big);
	CHECK(info.attachments.size() == 1000);
	CHECK(info.attachments[0].name == "f0000.xml");
	CHECK(info.attachments[999].name == "f0999.xml");
	// every parsed object is charged
	Limits nodes;
	nodes.max_nodes = 40;
	CHECK(ErrorOfFile(std::string(HOSTILE) + "many_files.pdf", nodes) == "limit/limit.nodes");
	CHECK(ErrorOfFile("test/data/committed/akretion/pdf/invoice_EN16931.pdf", [] {
		Limits l;
		l.max_nodes = 5;
		return l;
	}()) == "limit/limit.nodes");
}

TEST_CASE("hostile: input size limit and non-PDF input", "[pdf][hostile]") {
	Limits tiny;
	tiny.max_input_bytes = 100;
	CHECK(ErrorOfFile("test/data/committed/akretion/pdf/invoice_EN16931.pdf", tiny) == "limit/limit.input_bytes");
	CHECK(ErrorOf("not a pdf at all") == "pdf/pdf.malformed");
	CHECK(ErrorOf("") == "pdf/pdf.malformed");
	CHECK(ErrorOf("%PDF-1.7\n") == "pdf/pdf.malformed");
}

TEST_CASE("plain PDF without attachments is valid input", "[pdf][hostile]") {
	auto info = ReadFile(std::string(HOSTILE) + "plain.pdf");
	CHECK(info.is_pdf);
	CHECK(info.version == "1.7");
	CHECK(info.attachments.empty());
	CHECK(info.xmp.empty());
}

TEST_CASE("broken xref is recovered by a full scan", "[pdf][hostile]") {
	for (const char *f : {"bad_xref.pdf", "no_xref.pdf"}) {
		INFO(f);
		auto info = ReadFile(std::string(HOSTILE) + f);
		REQUIRE(info.attachments.size() == 1);
		CHECK(info.attachments[0].name == "f0000.xml");
		CHECK(info.attachments[0].mime == "text/xml");
		CHECK(info.attachments[0].relationship == "Data");
	}
}

TEST_CASE("incremental update: later definition wins", "[pdf][hostile]") {
	// qpdf --show-object=10: /UF (new.xml); the base revision says f0000.xml.
	auto info = ReadFile(std::string(HOSTILE) + "incremental.pdf");
	REQUIRE(info.attachments.size() == 1);
	CHECK(info.attachments[0].name == "new.xml");
}

TEST_CASE("text strings: UTF-16BE, hex, octal escapes, #2F in names", "[pdf][hostile]") {
	// qpdf --show-object=10 strings.pdf: /UF <feff00fc0062006500720077002e0078006d006c> = "überw.xml",
	// /F <72656368...> = "rechnung.xml", /Desc (Rechnung \344\366\374 \(Test\) \101) = "Rechnung aou (Test) A" with umlauts.
	auto info = ReadFile(std::string(HOSTILE) + "strings.pdf");
	REQUIRE(info.attachments.size() == 1);
	auto &a = info.attachments[0];
	CHECK(a.name == "\xC3\xBC" "berw.xml"); // /UF wins over /F
	CHECK(a.description == "Rechnung \xC3\xA4\xC3\xB6\xC3\xBC (Test) A");
	CHECK(a.mime == "application/xml");
	CHECK(a.relationship == "Supplement");
}

TEST_CASE("attachments from /AF only, de-duplicated by filespec", "[pdf][hostile]") {
	// /AF [10 0 R 10 0 R 12 0 R]; qpdf --show-object confirms the two distinct filespecs.
	auto info = ReadFile(std::string(HOSTILE) + "af_only.pdf");
	REQUIRE(info.attachments.size() == 2);
	CHECK(info.attachments[0].name == "factur-x.xml");
	CHECK(info.attachments[0].relationship == "Alternative");
	CHECK(info.attachments[1].name == "extra.txt");
	CHECK(info.attachments[1].description == "Extra");
	CHECK(info.attachments[1].mime == "text/plain");
	CHECK(info.attachments[1].content == "hello");
}

TEST_CASE("XMP: other prefix, ZUGFeRD 2p0 namespace, attributes and elements", "[pdf][hostile]") {
	auto info = ReadFile(std::string(HOSTILE) + "xmp_attr.pdf");
	CHECK(info.fx_document_type == "INVOICE");
	CHECK(info.fx_document_file_name == "zugferd-invoice.xml");
	CHECK(info.fx_version == "2p0");
	CHECK(info.fx_conformance_level == "EN & 16931");
	CHECK(info.xmp.compare(0, 8, "<?xpacke") == 0);
}

TEST_CASE("XMP of the XRECHNUNG corpus file", "[pdf]") {
	// qpdf --qdf: INVOICE / xrechnung.xml / 2.1 / XRECHNUNG
	auto info = ReadFile("test/data/committed/corpus/FX/XRECHNUNG_Einfach.pdf");
	CHECK(info.fx_document_type == "INVOICE");
	CHECK(info.fx_document_file_name == "xrechnung.xml");
	CHECK(info.fx_version == "2.1");
	CHECK(info.fx_conformance_level == "XRECHNUNG");
	REQUIRE(info.attachments.size() == 1);
	CHECK(info.attachments[0].relationship == "Source");
	CHECK(info.attachments[0].description == "Factur-X/ZUGFeRD-Rechnung");
}

// ---------------------------------------------------------------------------------------------
// Hardening battery (crew review 2026-12-11: F1 F3 F5 F7 F8 F10 F11 F12 F13 F14)
// ---------------------------------------------------------------------------------------------

static const char *PAGES_EMPTY = "<< /Type /Pages /Kids [] /Count 0 >>";
//! A classic-xref PDF built from raw object bodies (object 1 is the catalogue).
static std::string MiniPdf(const std::map<int, std::string> &objs) {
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

static std::string RawStream(const std::string &data, const std::string &extra = "") {
	return "<< /Length " + std::to_string(data.size()) + " " + extra + ">>\nstream\n" + data + "\nendstream";
}

//! Catalogue with an XMP stream; `xmp` is stored uncompressed.
static std::string PdfWithXmp(const std::string &xmp) {
	return MiniPdf({{1, "<< /Type /Catalog /Pages 2 0 R /Metadata 3 0 R >>"},
	                {2, PAGES_EMPTY},
	                {3, RawStream(xmp, "/Type /Metadata /Subtype /XML ")}});
}

static Diagnostic DiagOf(const std::string &bytes, Limits limits = Limits()) {
	ParseContext ctx(limits);
	try {
		auto d = AttachmentFailure(ReadPdf(ByteView(bytes), ctx));
		if (!d.rule.empty()) {
			return d;
		}
	} catch (const EdiError &e) {
		return e.diag;
	}
	FAIL("expected an EdiError");
	return Diagnostic();
}

static long MsSince(std::chrono::steady_clock::time_point t0) {
	return (long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
}

//! Strict UTF-8 (RFC 3629): no overlongs, no surrogates, nothing above U+10FFFF, no truncated sequences.
static bool ValidUtf8(const std::string &s) {
	size_t i = 0, n = s.size();
	while (i < n) {
		uint8_t c = (uint8_t)s[i];
		size_t len = c < 0x80 ? 1 : (c >= 0xC2 && c <= 0xDF) ? 2 : (c >= 0xE0 && c <= 0xEF) ? 3 : (c >= 0xF0 && c <= 0xF4) ? 4 : 0;
		if (len == 0 || i + len > n) {
			return false;
		}
		for (size_t k = 1; k < len; k++) {
			if (((uint8_t)s[i + k] & 0xC0) != 0x80) {
				return false;
			}
		}
		if (len == 3) {
			uint32_t cp = ((c & 0x0F) << 12) | (((uint8_t)s[i + 1] & 0x3F) << 6) | ((uint8_t)s[i + 2] & 0x3F);
			if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) {
				return false;
			}
		}
		if (len == 4) {
			uint32_t cp = ((c & 0x07) << 18) | (((uint8_t)s[i + 1] & 0x3F) << 12) | (((uint8_t)s[i + 2] & 0x3F) << 6) |
			              ((uint8_t)s[i + 3] & 0x3F);
			if (cp < 0x10000 || cp > 0x10FFFF) {
				return false;
			}
		}
		i += len;
	}
	return true;
}

TEST_CASE("F1: acyclic /Length chains and chained object streams are refused with limit.depth", "[pdf][hostile][f1]") {
	// length_chain.pdf: 22000 streams, each /Length N+1 0 R (qpdf --check: well-formed objects, no cycle).
	// objstm_chain.pdf: 12000 object streams whose /Filter lives in the next object stream.
	for (const char *f : {"length_chain.pdf", "objstm_chain.pdf"}) {
		INFO(f);
		auto bytes = Slurp(std::string(HOSTILE) + f);
		REQUIRE(bytes.size() < 2 * 1024 * 1024);
		auto t0 = std::chrono::steady_clock::now();
		CHECK(ErrorOf(bytes) == "limit/limit.depth");
		CHECK(MsSince(t0) < 20000);
	}
}

TEST_CASE("F1: a reference chain just inside the nesting cap still reads", "[pdf][hostile][f1]") {
	// /Length 11 -> 12 -> 13 -> 14 -> 15: five nested materialisations, an ordinary (if silly) file
	std::map<int, std::string> objs = {{1, "<< /Type /Catalog /Pages 2 0 R /AF [10 0 R] >>"}, {2, PAGES_EMPTY},
	                                   {10, "<< /Type /Filespec /UF (a.xml) /EF << /F 11 0 R >> >>"},
	                                   {11, "<< /Length 12 0 R >>\nstream\n<a/>\nendstream"},
	                                   {12, "<< /Length 13 0 R >>\nstream\n\nendstream"},
	                                   {13, "<< /Length 14 0 R >>\nstream\n\nendstream"},
	                                   {14, "<< /Length 15 0 R >>\nstream\n\nendstream"},
	                                   {15, "4"}};
	ParseContext ctx;
	auto bytes = MiniPdf(objs);
	auto info = ReadPdf(ByteView(bytes), ctx);
	REQUIRE(info.attachments.size() == 1);
	CHECK(info.attachments[0].content == "<a/>");
}

TEST_CASE("F3: XMP scanning is linear: '&' x N, 'xmlns:' x N, unterminated attributes", "[pdf][hostile][f3]") {
	// 16 MiB of '&' / 'xmlns:' inside a flate-compressed XMP (17 KB / 25 KB on disk): the XMP is ignored (over 1 MiB),
	// the attachment survives, nothing throws, and it finishes fast.
	for (const char *f : {"xmp_amp.pdf", "xmp_xmlns.pdf"}) {
		INFO(f);
		auto bytes = Slurp(std::string(HOSTILE) + f);
		REQUIRE(bytes.size() < 64 * 1024);
		auto t0 = std::chrono::steady_clock::now();
		ParseContext ctx;
		auto info = ReadPdf(ByteView(bytes), ctx);
		long ms = MsSince(t0);
		printf("  F3 %s: %ld ms\n", f, ms);
		CHECK(ms < 20000);
		CHECK(info.xmp.empty());
		CHECK(info.fx_document_type.empty());
		REQUIRE(info.attachments.size() == 1);
		CHECK(info.attachments[0].name == "f0000.xml");
	}
	// Just under the 1 MiB cap the scanners really run: every window is bounded, so the cost stays linear.
	struct Case {
		const char *what;
		std::string xmp;
		std::string want_type;
	};
	const std::string ns = " xmlns:fx=\"urn:factur-x:pdfa:CrossIndustryDocument:invoice:1p0#\"";
	std::vector<Case> cases;
	cases.push_back({"&", "<x:xmpmeta" + ns + "><fx:DocumentType>" + std::string(900000, '&') + "</fx:DocumentType></x:xmpmeta>",
	                 std::string(900000, '&')});
	std::string many_xmlns;
	for (int k = 0; k < 150000; k++) {
		many_xmlns += "xmlns:";
	}
	cases.push_back({"xmlns:", "<x:xmpmeta" + ns + ">" + many_xmlns + "</x:xmpmeta>", ""});
	std::string open_attr;
	for (int k = 0; k < 100000; k++) {
		open_attr += "xmlns:a=\"";
	}
	cases.push_back({"xmlns:a=\"", "<x:xmpmeta" + ns + ">" + open_attr, ""});
	std::string open_tag;
	for (int k = 0; k < 60000; k++) {
		open_tag += "<fx:DocumentType ";
	}
	cases.push_back({"<fx:DocumentType ", "<x:xmpmeta" + ns + ">" + open_tag, ""});
	for (auto &c : cases) {
		INFO(c.what);
		REQUIRE(c.xmp.size() < (1u << 20));
		auto bytes = PdfWithXmp(c.xmp);
		auto t0 = std::chrono::steady_clock::now();
		ParseContext ctx;
		auto info = ReadPdf(ByteView(bytes), ctx);
		long ms = MsSince(t0);
		printf("  F3 in-memory '%s' x N (%zu bytes): %ld ms\n", c.what, c.xmp.size(), ms);
		CHECK(ms < 20000);
		CHECK(info.xmp == c.xmp);
		CHECK(info.fx_document_type == c.want_type);
	}
}

TEST_CASE("F3: XMP just over the cap is ignored, a normal one is kept", "[pdf][hostile][f3]") {
	const std::string ns = " xmlns:fx=\"urn:factur-x:pdfa:CrossIndustryDocument:invoice:1p0#\"";
	std::string big = "<x:xmpmeta" + ns + "><fx:DocumentType>INVOICE</fx:DocumentType><!--" + std::string((1u << 20), 'x') + "--></x:xmpmeta>";
	auto bytes = PdfWithXmp(big);
	ParseContext ctx;
	auto info = ReadPdf(ByteView(bytes), ctx);
	CHECK(info.xmp.empty());
	CHECK(info.fx_document_type.empty());
	std::string ok = "<x:xmpmeta" + ns + "><fx:DocumentType>INVOICE</fx:DocumentType></x:xmpmeta>";
	auto bytes2 = PdfWithXmp(ok);
	ParseContext ctx2;
	auto info2 = ReadPdf(ByteView(bytes2), ctx2);
	CHECK(info2.xmp == ok);
	CHECK(info2.fx_document_type == "INVOICE");
}

TEST_CASE("F5: scan fallback does not re-parse an unterminated string once per candidate", "[pdf][hostile][f5]") {
	// 100000 x 'trailer<</a(' + 400 KB tail, no startxref: every candidate's string would run to EOF.
	auto bytes = Slurp(std::string(HOSTILE) + "scan_trailer_string.pdf");
	REQUIRE(bytes.size() < 2 * 1024 * 1024);
	auto t0 = std::chrono::steady_clock::now();
	std::string rule = ErrorOf(bytes);
	long ms = MsSince(t0);
	printf("  F5 trailer candidates: %ld ms -> %s\n", ms, rule.c_str());
	CHECK(ms < 20000);
	CHECK(rule == "pdf/pdf.malformed"); // no objects at all
}

TEST_CASE("F5: parse work is budgeted: overlapping comment runs hit limit.work", "[pdf][hostile][f5]") {
	// 'trailer<</a %' x 100000, then a newline and '1>>': every candidate parses successfully but skips a comment
	// that runs to the final newline (about 1.2 MB each).
	std::string bytes = "%PDF-1.7\n";
	for (int k = 0; k < 100000; k++) {
		bytes += "trailer<</a %";
	}
	bytes += "\n1>>\n";
	auto t0 = std::chrono::steady_clock::now();
	std::string rule = ErrorOf(bytes);
	long ms = MsSince(t0);
	printf("  F5 comment candidates: %ld ms -> %s\n", ms, rule.c_str());
	CHECK(ms < 20000);
	CHECK(rule == "limit/limit.work");
}

TEST_CASE("F5: FindCatalogue candidates ('N 0 obj (' x N) do not re-parse to EOF each", "[pdf][hostile][f5]") {
	std::string bytes = "%PDF-1.7\n";
	for (int k = 1; k <= 20000; k++) {
		bytes += std::to_string(k) + " 0 obj (";
	}
	bytes += std::string(300000, 'x');
	auto t0 = std::chrono::steady_clock::now();
	ParseContext ctx;
	auto info = ReadPdf(ByteView(bytes), ctx); // no catalogue found: a PDF without attachments
	long ms = MsSince(t0);
	printf("  F5 FindCatalogue candidates: %ld ms\n", ms);
	CHECK(ms < 20000);
	CHECK(info.attachments.empty());
}

TEST_CASE("F7: every returned string is valid UTF-8", "[pdf][hostile][f7]") {
	// utf8_names.pdf (qpdf --list-attachments shows the same decoded names: U+FFFD for C3 28 and C0 AF,
	// the lone surrogate is dropped by qpdf, we keep it visible as U+FFFD).
	auto info = ReadFile(std::string(HOSTILE) + "utf8_names.pdf");
	REQUIRE(info.attachments.size() == 2);
	const std::string FFFD = "\xEF\xBF\xBD";
	// /UF <FEFF D800 0041 002E 0078 006D 006C>: a lone high surrogate, then "A.xml"
	CHECK(info.attachments[0].name == FFFD + "A.xml");
	// /UF <EFBBBF C3 28 2E786D6C>: UTF-8 BOM, invalid sequence C3 28
	CHECK(info.attachments[1].name == FFFD + "(.xml");
	// /Desc <EFBBBF 41 C0 AF 42>: C0 and AF are each invalid
	CHECK(info.attachments[1].description == "A" + FFFD + FFFD + "B");
	// /AFRelationship /Data#C3#28 and /Subtype /text#2Fxml#C3#28 (names are raw bytes)
	CHECK(info.attachments[1].relationship == "Data" + FFFD + "(");
	CHECK(info.attachments[1].mime == "text/xml" + FFFD + "(");
	// XMP packet containing C3 28 and FF FE
	CHECK(info.xmp.find("INV" + FFFD + "(OICE") != std::string::npos);
	CHECK(info.xmp.find("<!--" + FFFD + FFFD + "-->") != std::string::npos);
	CHECK(info.fx_document_type == "INV" + FFFD + "(OICE");
	for (auto &a : info.attachments) {
		CHECK(ValidUtf8(a.name));
		CHECK(ValidUtf8(a.description));
		CHECK(ValidUtf8(a.mime));
		CHECK(ValidUtf8(a.relationship));
	}
	CHECK(ValidUtf8(info.xmp));
	CHECK(ValidUtf8(info.version));
	CHECK(ValidUtf8(info.fx_document_type));
	// character references in XMP never produce surrogates
	const std::string ns = " xmlns:fx=\"urn:factur-x:pdfa:CrossIndustryDocument:invoice:1p0#\"";
	auto bytes = PdfWithXmp("<x:xmpmeta" + ns + "><fx:DocumentType>a&#xD800;b&#55296;c&#x1F600;&#x110000;</fx:DocumentType></x:xmpmeta>");
	ParseContext ctx;
	auto xi = ReadPdf(ByteView(bytes), ctx);
	CHECK(xi.fx_document_type == "a" + FFFD + "b" + FFFD + "c\xF0\x9F\x98\x80");
	CHECK(ValidUtf8(xi.fx_document_type));
}

TEST_CASE("F7: all existing fixtures yield valid UTF-8 everywhere", "[pdf][f7]") {
	for (auto &path : PdfsUnder("test/data/hostile/pdf")) {
		INFO(path);
		try {
			Limits l;
			l.max_attachments = 5000;
			auto info = ReadFile(path, l);
			for (auto &a : info.attachments) {
				CHECK(ValidUtf8(a.name));
				CHECK(ValidUtf8(a.mime));
				CHECK(ValidUtf8(a.relationship));
				CHECK(ValidUtf8(a.description));
			}
			CHECK(ValidUtf8(info.xmp));
		} catch (const EdiError &) {
		}
	}
}

TEST_CASE("F8: hybrid xref: /XRefStm entries beat free table entries and fill gaps", "[pdf][hostile][f8]") {
	// Both files: object stream 4 holds objects 3 (name tree) and 10 (filespec); the /XRefStm section says so.
	//  hybrid_gap.pdf : the table has no entries for 3 and 10. `qpdf --show-xref`: "3/0: compressed; stream = 4,
	//                   index = 0", "10/0: compressed; stream = 4, index = 1"; --list-attachments: "hyb.xml -> 11,0".
	//  hybrid_xref.pdf: the table lists 3 and 10 as FREE. qpdf 12.4 keeps them free (null, no attachment); this
	//                   reader deliberately lets the stream entry win, so the invoice is not lost.
	for (const char *f : {"hybrid_gap.pdf", "hybrid_xref.pdf"}) {
		INFO(f);
		auto info = ReadFile(std::string(HOSTILE) + f);
		REQUIRE(info.attachments.size() == 1);
		CHECK(info.attachments[0].name == "hyb.xml");
		CHECK(info.attachments[0].relationship == "Data");
		CHECK(info.attachments[0].mime == "text/xml");
		CHECK(info.attachments[0].content.find("CrossIndustryInvoice") != std::string::npos);
	}
}

TEST_CASE("F10: lazy decode: only selected attachments are inflated", "[pdf][hostile][f10]") {
	// lazy_big.pdf: factur-x.xml (plain) + big.bin (300 MiB of zeros in flate, over the 256 MiB budget).
	auto bytes = Slurp(std::string(HOSTILE) + "lazy_big.pdf");
	REQUIRE(bytes.size() < 2 * 1024 * 1024);
	// everything: the bomb trips the budget, for big.bin alone
	CHECK(ErrorOf(bytes) == "limit/limit.decoded_bytes");
	// only the invoice
	std::vector<std::string> seen;
	ParseContext ctx;
	auto info = ReadPdf(ByteView(bytes), ctx, [&](const PdfAttachment &m) {
		seen.push_back(m.name + "|" + m.mime + "|" + m.relationship + "|" + (m.content.empty() ? "empty" : "FULL"));
		return m.name == "factur-x.xml";
	});
	REQUIRE(seen.size() == 2);
	CHECK(seen[0] == "big.bin|application/octet-stream|Unspecified|empty");
	CHECK(seen[1] == "factur-x.xml|text/xml|Alternative|empty");
	REQUIRE(info.attachments.size() == 2);
	CHECK(info.attachments[0].name == "big.bin");
	CHECK_FALSE(info.attachments[0].decoded);
	CHECK(info.attachments[0].content.empty());
	CHECK(info.attachments[1].name == "factur-x.xml");
	CHECK(info.attachments[1].decoded);
	CHECK(info.attachments[1].content.find("CrossIndustryInvoice") != std::string::npos);
	CHECK(ctx.decoded() < 1024); // nothing else was inflated
	// selecting everything through the new overload: big.bin fails on its own, the invoice is still read
	ParseContext ctx2;
	auto all = ReadPdf(ByteView(bytes), ctx2, [](const PdfAttachment &) { return true; });
	REQUIRE(all.attachments.size() == 2);
	CHECK_FALSE(all.attachments[0].decoded);
	CHECK(all.attachments[0].decode_error.find("[limit.decoded_bytes]") != std::string::npos);
	CHECK(all.attachments[1].decoded);
	// the old entry point marks everything decoded
	auto plain = ReadFile(std::string(HOSTILE) + "af_only.pdf");
	REQUIRE(plain.attachments.size() == 2);
	CHECK(plain.attachments[0].decoded);
	CHECK(plain.attachments[1].decoded);
}

TEST_CASE("F12: only filespecs with /EF count toward limit.attachments", "[pdf][hostile][f12]") {
	// many_nonef.pdf: 100 /AF filespecs without /EF plus 2 real embedded files (one.xml, two.xml)
	auto info = ReadFile(std::string(HOSTILE) + "many_nonef.pdf");
	REQUIRE(info.attachments.size() == 2);
	CHECK(info.attachments[0].name == "one.xml");
	CHECK(info.attachments[1].name == "two.xml");
	Limits two;
	two.max_attachments = 2;
	CHECK(ReadFile(std::string(HOSTILE) + "many_nonef.pdf", two).attachments.size() == 2);
	Limits one;
	one.max_attachments = 1; // the second real one still fails; nothing is truncated
	CHECK(ErrorOfFile(std::string(HOSTILE) + "many_nonef.pdf", one) == "limit/limit.attachments");
}

TEST_CASE("F13: a cyclic object does not abort catalogue recovery", "[pdf][hostile][f13]") {
	// cycle_skip.pdf: no xref, no trailer; object 20 has /Length 20 0 R (qpdf: "loop detected resolving object 20 0",
	// then recovers the file). Objects are written in descending order so FindCatalogue meets 20 first.
	auto info = ReadFile(std::string(HOSTILE) + "cycle_skip.pdf");
	REQUIRE(info.attachments.size() == 1);
	CHECK(info.attachments[0].name == "f0000.xml");
	// the same cycle on a path that is really needed still fails
	CHECK(ErrorOfFile(std::string(HOSTILE) + "self_length.pdf") == "pdf/pdf.cycle");
}

TEST_CASE("F14: an indirect /Filter in an xref stream is malformed, not resolved half-loaded", "[pdf][hostile][f14]") {
	// xref_indirect_filter.pdf: the base xref stream says /Filter 6 0 R; the newest section is a classic table that
	// redefines object 6. Trusting that reference would load the xref (obj 10 = good.xml). The xref is rejected
	// as malformed instead and the file is recovered by scanning, where the last definition of obj 10 wins.
	auto info = ReadFile(std::string(HOSTILE) + "xref_indirect_filter.pdf");
	REQUIRE(info.attachments.size() == 1);
	CHECK(info.attachments[0].name == "stale.xml");
}

TEST_CASE("F11: diagnostics never carry more than ~32 characters of document text", "[pdf][hostile][f11]") {
	auto build = [](const std::string &filter) {
		return MiniPdf({{1, "<< /Type /Catalog /Pages 2 0 R /AF [10 0 R] >>"},
		                {2, PAGES_EMPTY},
		                {10, "<< /Type /Filespec /UF (a.xml) /EF << /F 11 0 R >> >>"},
		                {11, RawStream("abc", "/Filter /" + filter + " ")}});
	};
	// 1 MB filter name
	auto d = DiagOf(build(std::string(1 << 20, 'A')));
	CHECK(d.rule == "pdf.unsupported_filter");
	CHECK(d.message == "unsupported stream filter /" + std::string(32, 'A') + "...");
	CHECK(d.message.size() < 100);
	CHECK(d.location.size() < 100);
	// control and non-ASCII bytes become '?'
	auto d2 = DiagOf(build("caf#C3#A9#01x"));
	CHECK(d2.message == "unsupported stream filter /caf???x");
	// a short plain name is shown as is
	auto d3 = DiagOf(build("LZWDecode"));
	CHECK(d3.message == "unsupported stream filter /LZWDecode");
}

// ---------------------------------------------------------------------------------------------
// Fuzzing (hidden: run with `make sanitize CORE_TEST_ARGS='[.fuzz]'`) and replay of the corpus
// ---------------------------------------------------------------------------------------------

static const char *FUZZ_CORPUS = "test/fuzz/corpus/pdf";
static const char *FUZZ_CRASHES = "test/fuzz/crashes/pdf";
static const char *FUZZ_CURRENT = "build/core/fuzz_current.bin";

static bool MustOnlyThrowEdiError(const std::string &bytes, const std::string &what) {
	Limits l;
	l.max_decoded_bytes = 8ull << 20; // keep each iteration fast
	ParseContext ctx(l);
	try {
		ReadPdf(ByteView(bytes), ctx);
		return true;
	} catch (const EdiError &) {
	} catch (const std::exception &e) {
		FAIL("non-EdiError escaped for " << what << ": " << e.what());
	}
	return false;
}

TEST_CASE("fuzz: mutated PDFs only ever throw EdiError", "[.fuzz]") {
	std::vector<std::string> seeds;
	for (auto &p : PdfsUnder("test/data/committed/corpus/FX")) {
		seeds.push_back(p);
	}
	seeds.push_back("test/data/committed/akretion/pdf/invoice_EN16931.pdf");
	// every hostile file and every recorded corpus file is a seed (the big ones are skipped: too slow to mutate)
	for (const char *dir : {"test/data/hostile/pdf", FUZZ_CORPUS}) {
		for (auto &p : PdfsUnder(dir)) {
			if (fs::file_size(p) <= 300 * 1024) {
				seeds.push_back(p);
			}
		}
	}
	seeds.push_back("test/data/external/mustang-zf252/2. BASIC/B01_Einfach/B01_01_Einfach_fx.pdf");
	std::vector<std::string> corpus;
	for (auto &s : seeds) {
		if (fs::exists(s)) {
			corpus.push_back(Slurp(s));
		}
	}
	REQUIRE_FALSE(corpus.empty());
	const char *seed_env = getenv("EDI_FUZZ_SEED");
	const char *iter_env = getenv("EDI_FUZZ_ITERS");
	std::mt19937_64 rng(seed_env ? strtoull(seed_env, nullptr, 10) : 20261211ull);
	const int iterations = iter_env ? atoi(iter_env) : 20000;
	int survived = 0;
	fs::create_directories(FUZZ_CRASHES);
	fs::create_directories(fs::path(FUZZ_CURRENT).parent_path());
	for (int it = 0; it < iterations; it++) {
		std::string data = corpus[rng() % corpus.size()];
		int muts = 1 + rng() % 8;
		for (int m = 0; m < muts && !data.empty(); m++) {
			switch (rng() % 6) {
			case 0: // byte flip
				data[rng() % data.size()] ^= (char)(1 << (rng() % 8));
				break;
			case 1: // random byte
				data[rng() % data.size()] = (char)rng();
				break;
			case 2: // truncate
				data.resize(rng() % data.size());
				break;
			case 3: { // delete a run
				size_t at = rng() % data.size();
				data.erase(at, std::min<size_t>(1 + rng() % 64, data.size() - at));
				break;
			}
			case 4: { // duplicate a run
				size_t at = rng() % data.size();
				size_t len = std::min<size_t>(1 + rng() % 64, data.size() - at);
				data.insert(rng() % data.size(), data.substr(at, len));
				break;
			}
			default: { // plant a number-ish token
				static const char *tokens[] = {" 99999999 ", " 0 R ", "<<", "[", " -1 ", "/Length 4000000000 ",
				                               "/Prev 0 ", "/Kids [1 0 R]", "endstream", " 0 obj ", "/XRefStm 9 ",
				                               "/Filter 5 0 R ", "(", "<FEFFD800>"};
				data.insert(rng() % data.size(), tokens[rng() % 14]);
			}
			}
		}
		// Persist the input BEFORE running it: a crash (SIGSEGV, ASan abort, hang killed by timeout) leaves the
		// reproducer at build/core/fuzz_current.bin; a caught exception is also copied to the crashes directory.
		{
			std::ofstream cur(FUZZ_CURRENT, std::ios::binary | std::ios::trunc);
			cur << data;
		}
		try {
			survived += MustOnlyThrowEdiError(data, "iteration " + std::to_string(it)) ? 1 : 0;
		} catch (...) {
			char name[128];
			snprintf(name, sizeof(name), "%s/fuzz-%05d.pdf", FUZZ_CRASHES, it);
			std::ofstream(name, std::ios::binary) << data;
			throw;
		}
	}
	printf("  fuzz: %d mutated inputs, %d still parsed, %d refused with EdiError\n", iterations, survived,
	       iterations - survived);
	SUCCEED("mutated inputs done");
}

TEST_CASE("regression: the fuzz corpus and recorded crashes stay fixed", "[pdf][fuzz_regression]") {
	// A missing corpus directory is a failure, not a pass: it means the replay silently checks nothing.
	REQUIRE(fs::exists(FUZZ_CORPUS));
	int n = 0;
	// the corpus (small seeds), recorded crashes, and every hostile file: all must only ever throw EdiError
	for (const char *dir : {FUZZ_CORPUS, FUZZ_CRASHES, "test/data/hostile/pdf"}) {
		if (!fs::exists(dir)) {
			continue;
		}
		for (auto &e : fs::directory_iterator(dir)) {
			if (!e.is_regular_file()) {
				continue;
			}
			INFO(e.path().string());
			MustOnlyThrowEdiError(Slurp(e.path().string()), e.path().string());
			n++;
		}
	}
	printf("  replayed %d corpus/recorded fuzz inputs\n", n);
	CHECK(n >= 10);
}

// ---------------------------------------------------------------------------------------------
// Per-attachment failure isolation and candidate ranking
// ---------------------------------------------------------------------------------------------

struct AttSpec {
	std::string name;
	std::string rel;    // /AFRelationship
	std::string data;   // stream bytes as stored
	std::string filter; // "" or e.g. "/Filter /FlateDecode"
};

//! A PDF whose /AF lists the given attachments in order (objects 10+3i: filespec, 11+3i: stream).
static std::string PdfWithAttachments(const std::vector<AttSpec> &atts) {
	std::map<int, std::string> objs = {{1, ""}, {2, PAGES_EMPTY}};
	std::string af;
	for (size_t i = 0; i < atts.size(); i++) {
		int fs = 10 + 2 * (int)i, st = fs + 1;
		af += std::to_string(fs) + " 0 R ";
		objs[fs] = "<< /Type /Filespec /F (" + atts[i].name + ") /UF (" + atts[i].name + ") /EF << /F " +
		           std::to_string(st) + " 0 R >> /AFRelationship /" + atts[i].rel + " >>";
		objs[st] = RawStream(atts[i].data, "/Type /EmbeddedFile /Subtype /text#2Fxml " + atts[i].filter + " ");
	}
	objs[1] = "<< /Type /Catalog /Pages 2 0 R /AF [" + af + "] >>";
	return MiniPdf(objs);
}

static const std::string BAD_FLATE = std::string("\x78\x9c") + std::string(64, '\xff');

static std::string ReadAll(const std::string &path) {
	return Slurp(path);
}

TEST_CASE("ReadPdf: a corrupt or unsupported attachment fails alone (both overloads)", "[pdf][isolation]") {
	auto good = ReadAll("test/data/committed/akretion/xml/factur-x-basic.xml");
	auto bytes = PdfWithAttachments({{"a.xml", "Data", BAD_FLATE, "/Filter /FlateDecode"},
	                                 {"b.xml", "Data", "<b/>", ""},
	                                 {"c.xml", "Data", "zzz", "/Filter /LZWDecode"},
	                                 {"factur-x.xml", "Alternative", good, ""}});
	for (int variant = 0; variant < 2; variant++) {
		INFO("variant " << variant);
		ParseContext ctx;
		auto info = variant == 0 ? ReadPdf(ByteView(bytes), ctx)
		                         : ReadPdf(ByteView(bytes), ctx, [](const PdfAttachment &) { return true; });
		REQUIRE(info.attachments.size() == 4);
		auto a = Find(info, "a.xml"), b = Find(info, "b.xml"), c = Find(info, "c.xml"), f = Find(info, "factur-x.xml");
		CHECK(!a->decoded);
		CHECK(a->content.empty());
		CHECK(a->decode_error.find("[pdf.malformed]") != std::string::npos);
		CHECK(b->decoded);
		CHECK(b->content == "<b/>");
		CHECK(b->decode_error.empty());
		CHECK(!c->decoded);
		CHECK(c->decode_error.find("[pdf.unsupported_filter]") != std::string::npos);
		CHECK(f->decoded);
		CHECK(f->content == good);
		// only the successful attachments are charged
		CHECK(ctx.decoded() == b->content.size() + f->content.size());
	}
}

TEST_CASE("ReadPdf: whole-document failures still throw (cancellation)", "[pdf][isolation]") {
	auto bytes = PdfWithAttachments({{"a.xml", "Data", BAD_FLATE, "/Filter /FlateDecode"}});
	std::atomic<bool> cancel(true);
	ParseContext ctx(Limits(), &cancel);
	try {
		ReadPdf(ByteView(bytes), ctx);
		FAIL("expected EdiError");
	} catch (EdiError &e) {
		CHECK(e.diag.rule == "limit.cancelled");
	}
}

TEST_CASE("ParseDocuments ranks candidates: factur-x, zugferd-invoice, xrechnung, order-x, then related xml", "[pdf][document][ranking]") {
	auto basic = ReadAll("test/data/committed/akretion/xml/factur-x-basic.xml");      // F20260023
	auto en16931 = ReadAll("test/data/committed/akretion/xml/factur-x-en16931.xml");  // another number
	auto number_of = [](const std::string &pdf) {
		ParseContext ctx;
		auto docs = ParseDocuments(ByteView(pdf), ctx, ParseOptions());
		REQUIRE(docs.size() == 1);
		return docs[0].document_json;
	};
	// listed order is the reverse of the rank: order-x.xml first, xrechnung.xml second
	auto pdf = PdfWithAttachments({{"order-x.xml", "Alternative", en16931, ""}, {"XRechnung.xml", "Alternative", basic, ""}});
	CHECK(number_of(pdf).find("F20260023") != std::string::npos);
	// a related xml ranks below every e-invoice name, even when listed first
	pdf = PdfWithAttachments({{"other.xml", "Data", en16931, ""}, {"zugferd-invoice.xml", "Alternative", basic, ""}});
	CHECK(number_of(pdf).find("F20260023") != std::string::npos);
	// factur-x.xml beats zugferd-invoice.xml
	pdf = PdfWithAttachments({{"zugferd-invoice.xml", "Alternative", en16931, ""}, {"factur-x.xml", "Alternative", basic, ""}});
	CHECK(number_of(pdf).find("F20260023") != std::string::npos);
}

TEST_CASE("ParseDocuments falls through a failed candidate to a lower-ranked one, with a warning", "[pdf][document][ranking]") {
	auto basic = ReadAll("test/data/committed/akretion/xml/factur-x-basic.xml");
	auto pdf = PdfWithAttachments({{"factur-x.xml", "Alternative", BAD_FLATE, "/Filter /FlateDecode"},
	                               {"other.xml", "Data", basic, ""}});
	ParseContext ctx;
	auto docs = ParseDocuments(ByteView(pdf), ctx, ParseOptions());
	REQUIRE(docs.size() == 1);
	CHECK(docs[0].document_json.find("F20260023") != std::string::npos);
	int n = 0;
	for (auto &w : docs[0].warnings) {
		if (w.rule == "pdf.attachment_skipped") {
			n++;
			CHECK(w.location.find("factur-x.xml") != std::string::npos);
		}
	}
	CHECK(n == 1);
}

TEST_CASE("ParseDocuments: all candidates failed throws the best-ranked failure; no candidate is 'none'", "[pdf][document][ranking]") {
	auto pdf = PdfWithAttachments({{"other.xml", "Data", BAD_FLATE, "/Filter /FlateDecode"},
	                               {"factur-x.xml", "Alternative", "x", "/Filter /LZWDecode"}});
	ParseContext ctx;
	try {
		ParseDocuments(ByteView(pdf), ctx, ParseOptions());
		FAIL("expected EdiError");
	} catch (EdiError &e) {
		CHECK(e.diag.rule == "pdf.unsupported_filter");
	}
	auto none = PdfWithAttachments({{"notes.txt", "Data", "hello", ""}});
	ParseContext ctx2;
	auto docs = ParseDocuments(ByteView(none), ctx2, ParseOptions());
	REQUIRE(docs.size() == 1);
	CHECK(docs[0].detection.format == "none");
}

TEST_CASE("ParseDocuments: an oversize candidate does not eat the budget of the real invoice", "[pdf][document][isolation]") {
	auto basic = ReadAll("test/data/committed/akretion/xml/factur-x-basic.xml");
	Limits l;
	l.max_decoded_bytes = basic.size() + 1000;
	// uncompressed 10 KB candidate (over the budget left after the invoice, ranked after it)
	auto pdf = PdfWithAttachments({{"big.xml", "Data", std::string(10000, ' '), ""},
	                               {"factur-x.xml", "Alternative", basic, ""}});
	ParseContext ctx(l);
	auto docs = ParseDocuments(ByteView(pdf), ctx, ParseOptions());
	REQUIRE(docs.size() == 1);
	CHECK(docs[0].document_json.find("F20260023") != std::string::npos);
}

TEST_CASE("ReadPdf: budget rollbacks for failed attachments are capped (shared_bombs.pdf)", "[pdf][isolation]") {
	// 64 attachments share one 300 MiB zero stream. Each failed decode gives its budget back so a
	// supplement cannot starve the invoice, but all rollbacks together give back at most one budget:
	// the decompression work for the document stays within 2x max_decoded_bytes, not 64x.
	Limits limits;
	limits.max_decoded_bytes = 1u << 20;
	auto bytes = Slurp(std::string(HOSTILE) + "shared_bombs.pdf");
	ParseContext ctx(limits);
	PdfInfo info;
	try {
		info = ReadPdf(ByteView(bytes), ctx);
	} catch (const EdiError &e) {
		CHECK(e.diag.rule == "limit.decoded_bytes"); // also fine: the document stops once the cap is reached
	}
	for (auto &a : info.attachments) {
		CHECK_FALSE(a.decoded);
	}
	CHECK(ctx.decoded_work() <= 2 * limits.max_decoded_bytes + (1u << 20));
}

TEST_CASE("R-S15: a hybrid xref override is counted, a filled gap is not", "[pdf][f8]") {
	CHECK(ReadFile(std::string(HOSTILE) + "hybrid_xref.pdf").hybrid_overrides == 2);
	CHECK(ReadFile(std::string(HOSTILE) + "hybrid_gap.pdf").hybrid_overrides == 0);
	CHECK(ReadFile(std::string(HOSTILE) + "xrefstream.pdf").hybrid_overrides == 0);
}
