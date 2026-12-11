#include "catch.hpp"
#include "edi_core.hpp"
#include "edi_xml.hpp"

#include <fstream>
#include <sstream>

using namespace edi;

static std::string Slurp(const std::string &path) {
	std::ifstream f(path, std::ios::binary);
	REQUIRE(f.good());
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

TEST_CASE("ParseXml resolves namespaces and keeps element order", "[xml]") {
	std::string xml = R"(<a:root xmlns:a="urn:a" xmlns="urn:d"><x>1</x><a:y k="v">2</a:y><x>3</x></a:root>)";
	ParseContext ctx;
	auto doc = ParseXml(ByteView(xml), ctx);
	REQUIRE(doc.root.ns == "urn:a");
	REQUIRE(doc.root.name == "root");
	REQUIRE(doc.root.children.size() == 3);
	CHECK(doc.root.children[0].ns == "urn:d");
	CHECK(doc.root.children[1].name == "y");
	CHECK(*doc.root.children[1].attr("k") == "v");
	CHECK(doc.root.children[2].text == "3");
	CHECK(doc.root.children_named("urn:d", "x").size() == 2);
}

TEST_CASE("ParseXml parses a real XRechnung CII invoice", "[xml]") {
	auto bytes = Slurp("test/data/committed/kosit/standard/01.01a-INVOICE_uncefact.xml");
	ParseContext ctx;
	auto doc = ParseXml(ByteView(bytes), ctx);
	CHECK(doc.root.ns == ns::CII_RSM);
	CHECK(doc.root.name == "CrossIndustryInvoice");
	auto id = doc.root.path({{ns::CII_RSM, "ExchangedDocument"}, {ns::CII_RAM, "ID"}});
	REQUIRE(id);
	CHECK(id->text == "123456XX");
}

TEST_CASE("ParseXml refuses DOCTYPE (billion laughs, XXE)", "[xml][hostile]") {
	std::string laughs = R"(<?xml version="1.0"?><!DOCTYPE lolz [<!ENTITY lol "lol"><!ENTITY lol1 "&lol;&lol;&lol;&lol;&lol;&lol;&lol;&lol;&lol;&lol;"><!ENTITY lol2 "&lol1;&lol1;&lol1;&lol1;&lol1;&lol1;&lol1;&lol1;&lol1;&lol1;">]><lolz>&lol2;</lolz>)";
	std::string xxe = R"(<?xml version="1.0"?><!DOCTYPE r [<!ENTITY x SYSTEM "file:///etc/passwd">]><r>&x;</r>)";
	for (auto *s : {&laughs, &xxe}) {
		ParseContext ctx;
		try {
			ParseXml(ByteView(*s), ctx);
			FAIL("expected refusal");
		} catch (EdiError &e) {
			CHECK(e.diag.rule == "xml.doctype");
		}
	}
}

TEST_CASE("ParseXml enforces depth, node and input limits", "[xml][hostile]") {
	std::string deep;
	for (int i = 0; i < 100000; i++) {
		deep += "<a>";
	}
	for (int i = 0; i < 100000; i++) {
		deep += "</a>";
	}
	{
		ParseContext ctx;
		try {
			ParseXml(ByteView(deep), ctx);
			FAIL("expected depth limit");
		} catch (EdiError &e) {
			CHECK(e.diag.kind == DiagKind::Limit);
			CHECK(e.diag.rule == "limit.depth");
		}
	}
	{
		std::string wide = "<r>";
		for (int i = 0; i < 2000; i++) {
			wide += "<x a=\"1\"/>";
		}
		wide += "</r>";
		Limits l;
		l.max_nodes = 1000;
		ParseContext ctx(l);
		CHECK_THROWS_AS(ParseXml(ByteView(wide), ctx), EdiError);
	}
	{
		Limits l;
		l.max_input_bytes = 10;
		ParseContext ctx(l);
		std::string s = "<root>0123456789</root>";
		try {
			ParseXml(ByteView(s), ctx);
			FAIL("expected input limit");
		} catch (EdiError &e) {
			CHECK(e.diag.rule == "limit.input_bytes");
		}
	}
}

TEST_CASE("ParseXml reports malformed XML with a byte offset", "[xml]") {
	std::string bad = "<r><x></r>";
	ParseContext ctx;
	try {
		ParseXml(ByteView(bad), ctx);
		FAIL("expected error");
	} catch (EdiError &e) {
		CHECK(e.diag.rule == "xml.malformed");
		CHECK(e.diag.message.find("at byte") != std::string::npos);
	}
}

TEST_CASE("a cancel check stops parsing with limit.cancelled", "[core][cancel]") {
	// 200k elements: the XML converter calls CheckCancel every few thousand nodes.
	std::string xml = "<r>";
	for (int i = 0; i < 200000; i++) {
		xml += "<a/>";
	}
	xml += "</r>";
	int polls = 0;
	edi::ParseContext ctx;
	ctx.SetCancelCheck([&] { return ++polls >= 3; });
	try {
		edi::ParseXml(edi::ByteView(xml), ctx);
		FAIL("expected limit.cancelled");
	} catch (edi::EdiError &e) {
		CHECK(e.diag.rule == "limit.cancelled");
	}
	CHECK(polls == 3);
	// without the check the same input parses
	edi::ParseContext plain;
	CHECK(edi::ParseXml(edi::ByteView(xml), plain).root.children.size() == 200000);
}
