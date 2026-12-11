#include "catch.hpp"
#include "edi_core.hpp"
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

//! Returns "kind/rule" of the EdiError a read throws, or "" when it succeeds.
static std::string ErrorOf(const std::string &bytes, Limits limits = Limits()) {
	ParseContext ctx(limits);
	try {
		ReadPdf(ByteView(bytes), ctx);
	} catch (const EdiError &e) {
		return std::string(ToString(e.diag.kind)) + "/" + e.diag.rule;
	}
	return "";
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
	CHECK(ms < 15000);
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
// Fuzzing (hidden: run with `make sanitize CORE_TEST_ARGS='[.fuzz]'`) and replay of its findings
// ---------------------------------------------------------------------------------------------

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
	for (const char *f : {"xrefstream.pdf", "incremental.pdf", "af_only.pdf", "strings.pdf", "xmp_attr.pdf",
	                      "bad_xref.pdf", "plain.pdf", "encrypted.pdf"}) {
		seeds.push_back(std::string(HOSTILE) + f);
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
	fs::create_directories("test/fuzz/crashes/pdf");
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
				                               "/Prev 0 ", "/Kids [1 0 R]", "endstream", " 0 obj "};
				data.insert(rng() % data.size(), tokens[rng() % 10]);
			}
			}
		}
		try {
			survived += MustOnlyThrowEdiError(data, "iteration " + std::to_string(it)) ? 1 : 0;
		} catch (...) {
			char name[128];
			snprintf(name, sizeof(name), "test/fuzz/crashes/pdf/fuzz-%05d.pdf", it);
			std::ofstream(name, std::ios::binary) << data;
			throw;
		}
	}
	printf("  fuzz: %d mutated inputs, %d still parsed, %d refused with EdiError\n", iterations, survived,
	       iterations - survived);
	SUCCEED("mutated inputs done");
}

TEST_CASE("regression: inputs that crashed the fuzzer stay fixed", "[pdf][fuzz_regression]") {
	const char *dir = "test/fuzz/crashes/pdf";
	if (!fs::exists(dir)) {
		SUCCEED("no crash inputs recorded");
		return;
	}
	int n = 0;
	for (auto &e : fs::directory_iterator(dir)) {
		if (!e.is_regular_file()) {
			continue;
		}
		INFO(e.path().string());
		MustOnlyThrowEdiError(Slurp(e.path().string()), e.path().string());
		n++;
	}
	printf("  replayed %d recorded fuzz inputs\n", n);
}
