// Hardening of the XML front end (crew 2026-12-11 F2, F6, F7, F11): namespaces,
// DOM-before-limits, UTF-8 and bounded diagnostics. Expected values come from how
// each input is constructed, not from parser output.
#include "catch.hpp"
#include "edi_core.hpp"
#include "edi_document.hpp"
#include "edi_xml.hpp"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>

using namespace edi;

namespace {

std::string Slurp(const std::string &path) {
	std::ifstream f(path, std::ios::binary);
	REQUIRE(f.good());
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

// Returns the diagnostic of the EdiError ParseXml throws, or fails.
Diagnostic Refusal(const std::string &xml, Limits limits = Limits()) {
	ParseContext ctx(limits);
	try {
		ParseXml(ByteView(xml), ctx);
	} catch (EdiError &e) {
		return e.diag;
	}
	FAIL("expected EdiError");
	return Diagnostic();
}

// <r xmlns:p0=".." ... xmlns:p{n-1}=".."/> : n declarations on the root.
std::string RootWithDecls(int n) {
	std::string s = "<r";
	for (int i = 0; i < n; i++) {
		s += " xmlns:p" + std::to_string(i) + "=\"urn:" + std::to_string(i) + "\"";
	}
	return s + "/>";
}

double Seconds(std::chrono::steady_clock::time_point t0) {
	return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

} // namespace

// ---- F2 namespaces -------------------------------------------------------------

TEST_CASE("namespace URIs are interned per document", "[xml][hostile][ns]") {
	std::string uri = "urn:" + std::string(1 << 20, 'a');
	std::string xml = "<r xmlns=\"" + uri + "\">";
	for (int i = 0; i < 10000; i++) {
		xml += "<x/>";
	}
	xml += "</r>";
	ParseContext ctx;
	auto t0 = std::chrono::steady_clock::now();
	auto doc = ParseXml(ByteView(xml), ctx);
	CHECK(Seconds(t0) < 50.0);
	REQUIRE(doc.root.children.size() == 10000);
	for (size_t i : {size_t(0), size_t(4999), size_t(9999)}) {
		CHECK(doc.root.children[i].ns == uri);
		// one stored copy, not 10000 x 1 MiB
		CHECK(doc.root.children[i].ns.shares_storage(doc.root.ns));
	}
	// the interned string outlives the document
	NsUri kept = doc.root.children[7].ns;
	doc = XmlDocument();
	CHECK(kept == uri);
}

TEST_CASE("xmlns declarations are charged as nodes", "[xml][hostile][ns]") {
	// root + 3 xmlns attributes = 4 nodes: passes at 4, refused at 3.
	std::string xml = "<r xmlns:a=\"urn:a\" xmlns:b=\"urn:b\" xmlns=\"urn:c\"/>";
	{
		Limits l;
		l.max_nodes = 4;
		ParseContext ctx(l);
		CHECK_NOTHROW(ParseXml(ByteView(xml), ctx));
		CHECK(ctx.nodes() == 4);
	}
	{
		Limits l;
		l.max_nodes = 3;
		CHECK(Refusal(xml, l).rule == "limit.nodes");
	}
}

TEST_CASE("in-scope namespace declarations are capped at 256", "[xml][hostile][ns]") {
	{
		ParseContext ctx;
		auto doc = ParseXml(ByteView(RootWithDecls(256)), ctx);
		CHECK(doc.root.name == "r");
	}
	auto d = Refusal(RootWithDecls(257));
	CHECK(d.kind == DiagKind::Limit);
	CHECK(d.rule == "limit.namespaces");
	CHECK(Refusal(RootWithDecls(300)).rule == "limit.namespaces");
}

TEST_CASE("namespace cap counts the whole element chain, not one element", "[xml][hostile][ns]") {
	// 128 on the root + 128 on the child = 256 in scope: fine. One more on the grandchild: 257.
	auto decls = [](int from, int n) {
		std::string s;
		for (int i = from; i < from + n; i++) {
			s += " xmlns:q" + std::to_string(i) + "=\"urn:" + std::to_string(i) + "\"";
		}
		return s;
	};
	ParseContext ctx;
	CHECK_NOTHROW(ParseXml(ByteView("<r" + decls(0, 128) + "><c" + decls(128, 128) + "/></r>"), ctx));
	CHECK(Refusal("<r" + decls(0, 128) + "><c" + decls(128, 128) + "><g" + decls(256, 1) + "/></c></r>").rule ==
	      "limit.namespaces");
	// siblings do not accumulate: scopes are popped
	std::string sib = "<r>";
	for (int i = 0; i < 50; i++) {
		sib += "<c" + decls(0, 256) + "/>";
	}
	ParseContext ctx2;
	CHECK_NOTHROW(ParseXml(ByteView(sib + "</r>"), ctx2));
}

TEST_CASE("redeclared and shadowed prefixes resolve to the innermost URI", "[xml][ns]") {
	std::string xml = "<a:r xmlns:a=\"urn:1\"><a:x xmlns:a=\"urn:2\"><a:y/></a:x><a:z/></a:r>";
	ParseContext ctx;
	auto doc = ParseXml(ByteView(xml), ctx);
	CHECK(doc.root.ns == "urn:1");
	CHECK(doc.root.children[0].ns == "urn:2");
	CHECK(doc.root.children[0].children[0].ns == "urn:2");
	CHECK(doc.root.children[1].ns == "urn:1"); // inner binding popped
}

TEST_CASE("many prefixes: lookup does not scan the chain", "[xml][hostile][ns]") {
	// 256 prefixes in scope, 20000 elements each using the first (oldest) one.
	std::string xml = RootWithDecls(256);
	xml.pop_back(); // "/>" -> ">"
	xml.pop_back();
	xml += ">";
	for (int i = 0; i < 20000; i++) {
		xml += "<p0:e/>";
	}
	xml += "</r>";
	ParseContext ctx;
	auto t0 = std::chrono::steady_clock::now();
	auto doc = ParseXml(ByteView(xml), ctx);
	CHECK(Seconds(t0) < 50.0);
	CHECK(doc.root.children.size() == 20000);
	CHECK(doc.root.children[19999].ns == "urn:0");
}

TEST_CASE("hostile fixtures: ns_flood and long_ns_uri", "[xml][hostile][ns]") {
	CHECK(Refusal(Slurp("test/data/hostile/xml/ns_flood.xml")).rule == "limit.namespaces");
	auto bytes = Slurp("test/data/hostile/xml/long_ns_uri.xml");
	ParseContext ctx;
	auto t0 = std::chrono::steady_clock::now();
	auto docs = ParseDocuments(ByteView(bytes), ctx, ParseOptions());
	CHECK(Seconds(t0) < 50.0);
	CHECK(docs.size() == 1);
	CHECK(docs[0].detection.syntax == "cii");
}

// ---- F6 DOM before limits ----------------------------------------------------------

TEST_CASE("markup is pre-counted: 5M+1 elements refused before the DOM", "[xml][hostile][limits]") {
	std::string xml;
	xml.reserve(4 * (5'000'000 + 1));
	for (uint64_t i = 0; i < 5'000'001; i++) {
		xml += "<a/>";
	}
	auto t0 = std::chrono::steady_clock::now();
	auto d = Refusal(xml);
	CHECK(d.kind == DiagKind::Limit);
	CHECK(d.rule == "limit.nodes");
	CHECK(Seconds(t0) < 10.0); // hang guard only: the guarantee is limit.nodes above (a built DOM of 5M nodes would be ~1 GB)
}

TEST_CASE("pre-count does not refuse a document exactly at the limit", "[xml][limits]") {
	auto bytes = Slurp("test/data/hostile/xml/many_nodes.xml"); // <r> + 1000 x <a/> = 1001 nodes
	{
		Limits l;
		l.max_nodes = 1001;
		ParseContext ctx(l);
		auto doc = ParseXml(ByteView(bytes), ctx);
		CHECK(doc.root.children.size() == 1000);
		CHECK(ctx.nodes() == 1001);
	}
	{
		Limits l;
		l.max_nodes = 1000;
		CHECK(Refusal(bytes, l).rule == "limit.nodes");
	}
	// explicit close tags are not double counted: 1000 x <a></a> + root = 1001
	std::string closed = "<r>";
	for (int i = 0; i < 1000; i++) {
		closed += "<a></a>";
	}
	closed += "</r>";
	Limits l;
	l.max_nodes = 1001;
	ParseContext ctx(l);
	CHECK_NOTHROW(ParseXml(ByteView(closed), ctx));
	// attributes count too: 1 + 500 elements + 500 attributes = 1001
	std::string attrs = "<r>";
	for (int i = 0; i < 500; i++) {
		attrs += "<a k=\"v\"/>";
	}
	attrs += "</r>";
	ParseContext ctx2(l);
	CHECK_NOTHROW(ParseXml(ByteView(attrs), ctx2));
	l.max_nodes = 1000;
	CHECK(Refusal(attrs, l).rule == "limit.nodes");
}

TEST_CASE("UTF-16 input is still parsed and pre-counted", "[xml][limits]") {
	std::string u16 = "\xff\xfe";
	for (char c : std::string("<r><a/><a/></r>")) {
		u16 += c;
		u16 += '\0';
	}
	ParseContext ctx;
	auto doc = ParseXml(ByteView(u16), ctx);
	CHECK(doc.root.children.size() == 2);
}

TEST_CASE("ParseXml never lets a non-EdiError escape", "[xml][hostile][limits]") {
	// Whatever the input, only EdiError may come out (bad_alloc and pugixml OOM are mapped).
	std::vector<std::string> inputs = {"", "<", "<r", "\xff\xfe", "<r>\xff\xfe\xfd</r>", std::string(1000, '\0'),
	                                   "<r a=\"1\" a=\"2\"/>", "<?xml version=\"1.0\" encoding=\"bogus\"?><r/>"};
	for (auto &in : inputs) {
		ParseContext ctx;
		try {
			ParseXml(ByteView(in), ctx);
		} catch (const EdiError &) {
		} catch (...) {
			FAIL("non-EdiError escaped for input of size " << in.size());
		}
	}
}

// ---- F7 UTF-8 ---------------------------------------------------------------------

TEST_CASE("invalid UTF-8 is replaced by U+FFFD", "[xml][utf8]") {
	const std::string fffd = "\xEF\xBF\xBD";
	struct Case {
		std::string in, out;
	};
	std::vector<Case> cases = {
	    {"ok \xC3\xA4\xE2\x82\xAC\xF0\x9F\x98\x80", "ok \xC3\xA4\xE2\x82\xAC\xF0\x9F\x98\x80"}, // valid 2/3/4 byte
	    {"a\xC3(b", "a" + fffd + "(b"},                                                       // truncated 2-byte
	    {"a\x80z", "a" + fffd + "z"},                                                         // stray continuation
	    {"\xC0\xAF", fffd + fffd},                                                            // overlong '/'
	    {"\xE0\x80\x80", fffd + fffd + fffd},                                                 // overlong 3-byte
	    {"\xED\xA0\x80", fffd + fffd + fffd},                                                 // surrogate U+D800
	    {"\xF4\x90\x80\x80", fffd + fffd + fffd + fffd},                                      // > U+10FFFF
	    {"\xFF\xFE", fffd + fffd},
	    // a truncated sequence is one maximal invalid subpart: one U+FFFD (Unicode best practice, the
	    // same rule as the PDF reader; crew R-S12)
	    {"x\xE2\x82", "x" + fffd},
	    {"\xE2\x82z\xF0\x9F\x98y", fffd + "z" + fffd + "y"},
	};
	for (auto &c : cases) {
		CHECK(SanitizeUtf8(c.in.data(), c.in.size()) == c.out);
	}
}

TEST_CASE("every string out of ParseXml is valid UTF-8", "[xml][utf8]") {
	const std::string fffd = "\xEF\xBF\xBD";
	std::string xml = "<r a\xFF=\"v\xC3(\"><n\xFF>t\xC3(</n\xFF><![CDATA[c\xC3(]]></r>";
	ParseContext ctx;
	XmlDocument doc;
	try {
		doc = ParseXml(ByteView(xml), ctx);
	} catch (EdiError &) {
		FAIL("an invalid byte must not refuse the document");
	}
	CHECK(doc.root.attrs.at(0).name == "a" + fffd);
	CHECK(doc.root.attrs.at(0).value == "v" + fffd + "(");
	CHECK(doc.root.text == "c" + fffd + "(");
	REQUIRE(doc.root.children.size() == 1);
	CHECK(doc.root.children[0].name == "n" + fffd);
	CHECK(doc.root.children[0].text == "t" + fffd + "(");
}

TEST_CASE("hostile fixture bad_utf8_note.xml reads, note keeps U+FFFD", "[xml][utf8]") {
	auto bytes = Slurp("test/data/hostile/xml/bad_utf8_note.xml");
	ParseContext ctx;
	auto doc = ParseXml(ByteView(bytes), ctx);
	auto *content = doc.root.path({{ns::CII_RSM, "ExchangedDocument"}, {ns::CII_RAM, "IncludedNote"}, {ns::CII_RAM, "Content"}});
	REQUIRE(content);
	CHECK(content->text == "bad \xEF\xBF\xBD( note");
	ParseContext ctx2;
	auto docs = ParseDocuments(ByteView(bytes), ctx2, ParseOptions());
	REQUIRE(docs.size() == 1);
	CHECK(docs[0].detection.syntax == "cii");
	CHECK(docs[0].document_json.find("\xC3(") == std::string::npos);
	CHECK(docs[0].raw_json.find("\xC3(") == std::string::npos);
}

// ---- F11 bounded messages ----------------------------------------------------------

TEST_CASE("BoundedSnippet: printable ASCII, '?', truncated with ...", "[xml][diag]") {
	CHECK(BoundedSnippet("abc") == "abc");
	CHECK(BoundedSnippet("a\nb\x01\xC3\xA4z") == "a?b???z"); // 1 char per byte
	CHECK(BoundedSnippet(std::string(32, 'x')) == std::string(32, 'x'));
	CHECK(BoundedSnippet(std::string(33, 'x')) == std::string(32, 'x') + "...");
	CHECK(BoundedSnippet(std::string(1 << 20, 'y')) == std::string(32, 'y') + "...");
	CHECK(BoundedSnippet("abcdef", 3) == "abc...");
	CHECK(BoundedSnippet("") == "");
}

TEST_CASE("xml.namespace diagnostic is bounded for a 1 MB prefix or name", "[xml][hostile][diag]") {
	std::string big(1 << 20, 'p');
	for (auto xml : {"<" + big + ":e/>", "<r><" + big + ":" + big + "/></r>"}) {
		auto d = Refusal(xml);
		CHECK(d.rule == "xml.namespace");
		CHECK(d.message.size() < 200);
		CHECK(d.location.size() < 200);
		CHECK(d.message.find(std::string(40, 'p')) == std::string::npos);
		CHECK(d.location.find(std::string(40, 'p')) == std::string::npos);
	}
	// short prefix still named, so the message stays useful
	auto d = Refusal("<zz:Oops/>");
	CHECK(d.message.find("zz") != std::string::npos);
}

// A minimal classic-xref PDF: XMP metadata stream plus one embedded file listed in /AF.
static std::string PdfWithXmpAndAttachment(const std::string &xmp, const std::string &att_name, const std::string &att) {
	std::map<int, std::string> objs = {
	    {1, "<< /Type /Catalog /Pages 2 0 R /Metadata 3 0 R /AF [10 0 R] >>"},
	    {2, "<< /Type /Pages /Kids [] /Count 0 >>"},
	    {3, "<< /Length " + std::to_string(xmp.size()) + " /Type /Metadata /Subtype /XML >>\nstream\n" + xmp + "\nendstream"},
	    {10, "<< /Type /Filespec /F (" + att_name + ") /UF (" + att_name + ") /EF << /F 11 0 R >> /AFRelationship /Alternative >>"},
	    {11, "<< /Length " + std::to_string(att.size()) + " /Type /EmbeddedFile /Subtype /text#2Fxml >>\nstream\n" + att + "\nendstream"}};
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
	return out + "trailer\n<< /Size " + std::to_string(size) + " /Root 1 0 R >>\nstartxref\n" + std::to_string(xpos) + "\n%%EOF\n";
}

TEST_CASE("pdf.xmp_profile warning text is bounded for a 1 MB XMP conformance level", "[document][diag]") {
	// Real path: ParseDocuments builds the warning from the XMP value and the XML profile. The XMP is just
	// under the 1 MiB XMP cap, so the whole 1 MB value reaches the message builder.
	auto cii = Slurp("test/data/committed/akretion/xml/factur-x-en16931.xml");
	std::string level(900000, 'Z');
	std::string xmp = "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\" xmlns:fx=\"urn:factur-x:pdfa:CrossIndustryDocument:invoice:1p0#\">"
	                  "<fx:ConformanceLevel>" + level + "</fx:ConformanceLevel></x:xmpmeta>";
	REQUIRE(xmp.size() < (1u << 20));
	auto bytes = PdfWithXmpAndAttachment(xmp, "factur-x.xml", cii);
	ParseContext ctx;
	auto docs = ParseDocuments(ByteView(bytes), ctx, ParseOptions());
	REQUIRE(docs.size() == 1);
	const Diagnostic *w = nullptr;
	for (auto &x : docs[0].warnings) {
		if (x.rule == "pdf.xmp_profile") {
			w = &x;
		}
	}
	REQUIRE(w);
	CHECK(w->message.size() < 150);
	CHECK(w->location.size() < 150);
	CHECK(w->message.find(std::string(40, 'Z')) == std::string::npos);
	CHECK(w->message.find("ZZZ") != std::string::npos); // still tells the reader what the XMP said
}
