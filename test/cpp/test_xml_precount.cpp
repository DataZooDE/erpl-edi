// The markup pre-count (crew review R-S4): it runs before pugixml builds a DOM and refuses a
// document with more elements and attributes than max_nodes. It must count markup only: '=' in
// text, comments, CDATA or attribute values is data (base64 payloads, notes), not an attribute.

#include "catch.hpp"
#include "edi_core.hpp"
#include "edi_xml.hpp"

#include <string>

using namespace edi;

namespace {
Limits Nodes(uint64_t max_nodes) {
	Limits l;
	l.max_nodes = max_nodes;
	return l;
}
std::string Rule(const std::string &xml, const Limits &limits) {
	ParseContext ctx(limits);
	try {
		ParseXml(ByteView(xml), ctx);
		return "";
	} catch (const EdiError &e) {
		return e.diag.rule;
	}
}
} // namespace

TEST_CASE("pre-count: '=' in text is data, not attributes", "[xml][precount]") {
	// a Note of 5,000,001 '=' (a base64 tail, a separator line) must read under the default 5M limit
	std::string xml = "<Invoice><Note>" + std::string(5'000'001, '=') + "</Note></Invoice>";
	CHECK(Rule(xml, Limits()) == "");
}

TEST_CASE("pre-count: '=' in comments, CDATA, PIs and attribute values is data", "[xml][precount]") {
	auto eq = std::string(2000, '=');
	CHECK(Rule("<r><!-- " + eq + " --></r>", Nodes(10)) == "");
	CHECK(Rule("<r><![CDATA[" + eq + "<<<" + eq + "]]></r>", Nodes(10)) == "");
	CHECK(Rule("<?pi " + eq + "?><r/>", Nodes(10)) == "");
	CHECK(Rule("<r a=\"" + eq + "\" b='" + eq + "'/>", Nodes(10)) == "");
	CHECK(Rule("<r a=\"x>y\" b=\"1\"/>", Nodes(3)) == ""); // '>' inside a quoted value does not end the tag
}

TEST_CASE("pre-count: an attribute flood is still refused at the exact boundary", "[xml][precount]") {
	auto with_attrs = [](int n) {
		std::string s = "<r";
		for (int i = 0; i < n; i++) {
			s += " a" + std::to_string(i) + "=\"v\"";
		}
		return s + "/>";
	};
	// root + 99 attributes = 100 nodes
	CHECK(Rule(with_attrs(99), Nodes(100)) == "");
	CHECK(Rule(with_attrs(100), Nodes(100)) == "limit.nodes");
}
