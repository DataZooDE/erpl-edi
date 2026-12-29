// Where a segment stands (ADR 0012): section, line and within. Every expected value is read by hand from the committed
// file or the message written here; the segment it comes from is quoted next to it.
#include "catch.hpp"
#include "edi_document.hpp"
#include "edi_map_common.hpp"
#include "edi_scope.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <set>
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

std::vector<ParsedDocument> Parse(const std::string &bytes, bool include_segments = true,
                                  const std::string &wanted_class = "") {
	ParseContext ctx;
	ParseOptions options;
	options.include_segments = include_segments;
	options.wanted_class = wanted_class;
	return ParseDocuments(ByteView(bytes), ctx, options);
}

std::vector<ParsedDocument> Read(const std::string &path) {
	return Parse(Slurp("test/data/committed/" + path));
}

//! "TAG first-component|section|line|within", "-" where there is nothing.
std::string Row(const EdiSegments &s, size_t i) {
	REQUIRE(i < s.message.SegmentCount());
	REQUIRE(i < s.scope.segments.size());
	auto seg = s.message.Seg(i);
	auto &at = s.scope.segments[i];
	std::string out(seg.tag());
	out += " " + std::string(seg.Get(0));
	out += "|" + std::string(SegmentSectionName(at.section));
	out += "|" + (at.line ? std::to_string(at.line) : std::string("-"));
	auto within = s.scope.Within(i);
	out += "|" + (within.empty() ? std::string("-") : std::string(within));
	return out;
}

std::vector<std::string> Rows(const ParsedDocument &doc) {
	REQUIRE(doc.segments);
	std::vector<std::string> out;
	for (size_t i = 0; i < doc.segments->message.SegmentCount(); i++) {
		out.push_back(Row(*doc.segments, i));
	}
	return out;
}

size_t TextBytes(const EdiScope &scope) {
	size_t n = 0;
	for (auto &t : scope.within) {
		n += t.size();
	}
	return n;
}

std::string Edifact(const std::string &type, const std::string &body) {
	return "UNB+UNOY:4+A+B+260101:1200+1'UNH+1+" + type + ":D:96A:UN'" + body + "UNT+1+1'UNZ+1+1'";
}

std::string Repeat(const std::string &unit, size_t n) {
	std::string out;
	out.reserve(unit.size() * n);
	for (size_t i = 0; i < n; i++) {
		out += unit;
	}
	return out;
}

//! One X12 transaction set; `body` is everything between ST and SE, each segment ended by ~.
std::string X12(const std::string &type, const std::string &group, const std::string &body) {
	return "ISA*00*          *00*          *ZZ*SENDER         *ZZ*RECEIVER       *260101*1200*U*00401*000000001*0*T*>~"
	       "GS*" +
	       group + "*S*R*20260101*1200*1*X*004010~ST*" + type + "*1~" + body + "SE*1*1~GE*1*1~IEA*1*000000001~";
}

//! LIN / IT1 / PO1 groups of a tree, at any depth.
size_t LineGroups(const EdiGroup &group) {
	size_t n = 0;
	for (auto &child : group.children) {
		auto &tag = child.spec->trigger;
		n += (tag == "LIN" || tag == "IT1" || tag == "PO1") + LineGroups(child);
	}
	return n;
}

//! A loop's trigger is a loop there, never also a member or a second loop; depth is what bounds the recursion.
size_t CheckTable(const EdiGroupSpec &spec) {
	size_t depth = 0;
	std::set<std::string> triggers;
	for (auto &child : spec.children) {
		INFO(spec.name << " > " << child.trigger);
		CHECK(triggers.insert(child.trigger).second);
		CHECK(std::find(spec.members.begin(), spec.members.end(), child.trigger) == spec.members.end());
		depth = std::max(depth, 1 + CheckTable(child));
	}
	return depth;
}

} // namespace

TEST_CASE("INVOIC: the buyer's and the seller's RFF+VA are told apart", "[edi_scope]") {
	auto docs = Read("smooks/invoic.txt");
	REQUIRE(docs.size() == 1);
	CHECK(docs[0].segments->scope.grouped);
	CHECK(Rows(docs[0]) ==
	      std::vector<std::string> {
	          "UNH 30|header|-|-",       "BGM 380|header|-|-",
	          "DTM 137|header|-|-",      "RFF CO|header|-|-",        // RFF+CO:01671727
	          "NAD BY|header|-|-",       "RFF VA|header|-|NAD+BY",   // RFF+VA:UK37499919, the buyer's
	          "NAD SU|header|-|-",       "RFF VA|header|-|NAD+SU",   // RFF+VA:UK19430839, the seller's
	          "RFF ADE|header|-|NAD+SU", "NAD DP|header|-|-",
	          "CUX 3|header|-|-",        "LIN 1|detail|1|-",
	          "IMD F|detail|1|-",        "QTY 47|detail|1|-",
	          "MOA 66|detail|1|-",       "PRI AAA|detail|1|-",
	          "RFF CO|detail|1|-",       "ALC C|detail|1|-",
	          "MOA 23|detail|1|ALC+C",                               // MOA+23:13.6 of ALC+C
	          "LIN 2|detail|2|-",        "IMD F|detail|2|-",
	          "QTY 47|detail|2|-",       "MOA 106|detail|2|-",
	          "PRI AAA|detail|2|-",      "PAC |detail|2|-",
	          "UNS S|summary|-|-",       "MOA 64|summary|-|-",
	          "MOA 67|summary|-|-",      "MOA 86|summary|-|-",
	          "MOA 136|summary|-|-",     "MOA 286|summary|-|-",
	          "TAX 7|summary|-|-",       "MOA 124|summary|-|TAX+7", // MOA+124:72.36
	          "TAX 7|summary|-|-",       "MOA 124|summary|-|TAX+7", // MOA+124:539.82
	          "UNT 36|summary|-|-"});
}

TEST_CASE("INVOIC D01B: MOA+124 of the message and of its TAX groups", "[edi_scope]") {
	auto docs = Read("edinet/edifact.Issue288.D01B.INVOIC.edi");
	REQUIRE(docs.size() == 1);
	auto &s = *docs[0].segments;
	REQUIRE(s.message.SegmentCount() == 22);
	CHECK(Row(s, 4) == "TAX 7|header|-|-");           // TAX+7+VAT+++:::7+S before UNS
	CHECK(Row(s, 6) == "UNS S|summary|-|-");          // UNS+S
	CHECK(Row(s, 9) == "MOA 124|summary|-|-");        // MOA+124:999.990000, at message level
	CHECK(Row(s, 11) == "TAX 7|summary|-|-");
	CHECK(Row(s, 12) == "MOA 86|summary|-|TAX+7");    // MOA+86:1111.110000
	CHECK(Row(s, 14) == "MOA 124|summary|-|TAX+7");   // MOA+124:222.220000
	CHECK(Row(s, 15) == "MOA 125|summary|-|TAX+7");   // MOA+125:3333.330000
	CHECK(Row(s, 19) == "MOA 124|summary|-|TAX+7");   // MOA+124:555.550000
	CHECK(Row(s, 21) == "UNT 22|summary|-|-");
}

TEST_CASE("INVOIC D93A: DTM+4 is the date of RFF+ON", "[edi_scope]") {
	auto docs = Read("staedi/invoic_d93a_una.edi");
	auto &s = *docs.at(0).segments;
	REQUIRE(s.message.SegmentCount() == 28);
	CHECK(Row(s, 2) == "DTM 3|header|-|-");         // DTM+3:19990802:102
	CHECK(Row(s, 3) == "RFF ON|header|-|-");        // RFF+ON:O0010001
	CHECK(Row(s, 4) == "DTM 4|header|-|RFF+ON");    // DTM+4:19999715:102
	CHECK(Row(s, 17) == "LIN 3|detail|3|-");        // LIN+3++4711.003
	CHECK(Row(s, 22) == "UNS S|summary|-|-");
	CHECK(Row(s, 26) == "TAX 7|summary|-|-");       // TAX+7+VAT+++:::16+S
}

TEST_CASE("X12 810: the parties of the header and of a line", "[edi_scope]") {
	auto docs = Read("edinet/x12.810a.edi");
	auto &s = *docs.at(0).segments;
	REQUIRE(s.message.SegmentCount() == 64);
	CHECK(Row(s, 0) == "ST 810|header|-|-");
	CHECK(Row(s, 3) == "REF VN|header|-|-");           // REF*VN*DO091003
	CHECK(Row(s, 4) == "N1 SO|header|-|-");            // N1*SO*Aaron Copeland
	CHECK(Row(s, 8) == "PER CN|header|-|N1+SO");
	CHECK(Row(s, 14) == "REF AP|header|-|N1+RI");      // REF*AP*00000-11111 under N1*RI
	CHECK(Row(s, 23) == "DTM 003|header|-|-");         // DTM*003*20030910
	CHECK(Row(s, 24) == "IT1 1|detail|1|-");
	CHECK(Row(s, 26) == "REF FJ|detail|1|-");          // REF*FJ*1
	CHECK(Row(s, 29) == "N1 SF|detail|1|-");
	CHECK(Row(s, 30) == "N3 555 W. Any Street|detail|1|N1+SF");
	CHECK(Row(s, 36) == "N3 123 Symphony Street|detail|1|N1+ST");
	CHECK(Row(s, 40) == "IT1 2|detail|2|-");
	CHECK(Row(s, 46) == "N3 555 W. Any Street|detail|2|N1+SF");
	CHECK(Row(s, 56) == "TDS 36596|summary|-|-");
	CHECK(Row(s, 60) == "SAC C|summary|-|-");          // SAC*C*G830***600 after TDS
	CHECK(Row(s, 62) == "CTT 2|summary|-|-");
	CHECK(Row(s, 63) == "SE 64|summary|-|-");
}

TEST_CASE("X12 810: two messages, each counts its own lines", "[edi_scope]") {
	auto docs = Read("staedi/simple810.edi");
	REQUIRE(docs.size() == 2);
	auto &first = *docs[0].segments;
	auto &second = *docs[1].segments;
	REQUIRE(first.message.SegmentCount() == 32);
	REQUIRE(second.message.SegmentCount() == 22);
	CHECK(Row(first, 25) == "IT1 |detail|7|-");            // the seventh IT1
	CHECK(Row(first, 28) == "CAD |summary|-|-");           // CAD*****FREEFORM
	CHECK(Row(second, 2) == "N1 ST|header|-|-");           // N1*ST*BUYER CHIPS
	CHECK(Row(second, 13) == "IT1 |detail|1|-");
	CHECK(Row(second, 15) == "IT1 |detail|2|-");
	CHECK(Row(second, 17) == "TDS 255438|summary|-|-");
}

TEST_CASE("X12 856: no lines, the HL loops are groups", "[edi_scope]") {
	auto docs = Read("lailarallc/856_clean.edi");
	auto &s = *docs.at(0).segments;
	REQUIRE(s.message.SegmentCount() == 35);
	CHECK(Row(s, 1) == "BSN 00|header|-|-");
	CHECK(Row(s, 2) == "HL 1|detail|-|-");             // HL*1**S
	CHECK(Row(s, 3) == "TD1 CTN|detail|-|HL+1");
	CHECK(Row(s, 9) == "N1 SF|detail|-|HL+1");
	CHECK(Row(s, 10) == "N3 123 ARTISAN WAY|detail|-|HL+1/N1+SF");
	CHECK(Row(s, 15) == "HL 2|detail|-|-");            // HL*2*1*O
	CHECK(Row(s, 16) == "PRF 4500012345|detail|-|HL+2");
	CHECK(Row(s, 21) == "LIN |detail|-|HL+4");         // LIN**IN*... is a member of its HL, not a line
	CHECK(Row(s, 33) == "CTT 7|summary|-|-");
	CHECK(Row(s, 34) == "SE 35|summary|-|-");
}

TEST_CASE("DESADV: CPS groups and lines counted over the whole message", "[edi_scope]") {
	auto docs = Read("apiome/desadv_pallet_carton.edi");
	auto &s = *docs.at(0).segments;
	REQUIRE(s.message.SegmentCount() == 28);
	CHECK(Row(s, 6) == "NAD ST|header|-|-");
	CHECK(Row(s, 8) == "CPS 1|detail|-|-");                // CPS+1
	CHECK(Row(s, 9) == "PAC 1|detail|-|CPS+1");            // PAC+1++201
	CHECK(Row(s, 10) == "MEA PD|detail|-|CPS+1/PAC+1");
	CHECK(Row(s, 14) == "PAC |detail|-|CPS+2");            // PAC+++CT
	CHECK(Row(s, 15) == "LIN 1|detail|1|CPS+2");
	CHECK(Row(s, 16) == "QTY 12|detail|1|CPS+2");          // QTY+12:60
	CHECK(Row(s, 20) == "LIN 1|detail|2|CPS+3");           // the second LIN group of the message
	CHECK(Row(s, 23) == "LIN 2|detail|3|CPS+3");
	CHECK(Row(s, 26) == "CNT 2|summary|-|-");              // CNT+2:3
}

TEST_CASE("ORDERS read by an invoice reader has segments", "[edi_scope]") {
	auto docs = Parse(Slurp("test/data/committed/staedi/orders-with-group.edi"), true, "invoice");
	REQUIRE(docs.size() == 1);
	CHECK_FALSE(docs[0].invoice);
	auto &s = *docs[0].segments;
	REQUIRE(s.message.SegmentCount() == 18);
	CHECK(Row(s, 4) == "NAD BY|header|-|-");
	CHECK(Row(s, 6) == "LIN 1|detail|1|-");
	CHECK(Row(s, 14) == "PRI AAA|detail|1|-");
	CHECK(Row(s, 15) == "SCC 7|detail|1|-"); // SCC+7 opens a group of the line, beside PRI+AAA
	CHECK(Row(s, 16) == "UNS S|summary|-|-");
}

TEST_CASE("X12 850: header parties and PO1 lines", "[edi_scope]") {
	auto docs = Read("stupidedi/004010__X357__basic-po.edi");
	CHECK(Rows(docs.at(0)) == std::vector<std::string> {"ST 850|header|-|-", "BEG 00|header|-|-", "N1 BY|header|-|-",
	                                                    "N3 1000 BOARDWALK DRIVE|header|-|N1+BY",
	                                                    "N4 SOMEWHERE|header|-|N1+BY", "PO1 1|detail|1|-",
	                                                    "IT8 |detail|1|-", "CTT 1|summary|-|-", "AMT TT|summary|-|-",
	                                                    "SE 10|summary|-|-"});
}

TEST_CASE("a message type without a group table has no positions", "[edi_scope]") {
	auto docs = Read("edinet/edifact.ORDRSP.edi");
	auto &s = *docs.at(0).segments;
	CHECK_FALSE(s.scope.grouped);
	REQUIRE(s.message.SegmentCount() == 31);
	REQUIRE(s.scope.segments.size() == 31);
	CHECK(s.scope.within.empty());
	for (size_t i = 0; i < 31; i++) {
		CHECK(s.scope.segments[i].section == SegmentSection::None);
		CHECK(s.scope.segments[i].line == 0);
		CHECK(s.scope.segments[i].within == kNoWithin);
	}
}

TEST_CASE("no lines, no UNS, unplaced segments", "[edi_scope]") {
	// no line at all and no UNS: everything is the header
	auto none = Parse(Edifact("INVOIC", "BGM+380+1'NAD+SU'RFF+VA:1'"));
	CHECK(Rows(none.at(0)) == std::vector<std::string> {"UNH 1|header|-|-", "BGM 380|header|-|-", "NAD SU|header|-|-",
	                                                    "RFF VA|header|-|NAD+SU", "UNT 1|summary|-|-"});
	// UNS is missing: what follows the last line group is the summary (PAI is no segment of a line). GIS is one: it
	// opens a group of line 1
	auto uns = Parse(Edifact("INVOIC", "BGM+380+1'LIN+1'QTY+47:1'GIS+1'PAI+::42'"));
	CHECK(Rows(uns.at(0)) == std::vector<std::string> {"UNH 1|header|-|-", "BGM 380|header|-|-", "LIN 1|detail|1|-",
	                                                   "QTY 47|detail|1|-", "GIS 1|detail|1|-", "PAI |summary|-|-",
	                                                   "UNT 1|summary|-|-"});
}

TEST_CASE("a segment the table does not place has the within '?'", "[edi_scope]") {
	// XYZ fits nowhere: it stays in the line it stands in, and the groups stay open, so RFF+VA is still NAD+SU's
	auto docs = Parse(Edifact("INVOIC", "BGM+380+1'XYZ+1'NAD+SU'XYZ+2'RFF+VA:1'LIN+1'XYZ+3'"));
	CHECK(Rows(docs.at(0)) ==
	      std::vector<std::string> {"UNH 1|header|-|-", "BGM 380|header|-|-", "XYZ 1|header|-|?", "NAD SU|header|-|-",
	                                "XYZ 2|header|-|?", "RFF VA|header|-|NAD+SU", "LIN 1|detail|1|-",
	                                "XYZ 3|detail|1|?", "UNT 1|summary|-|-"});
}

TEST_CASE("INVOIC: DTM+35 belongs to TDT and its LOC, in the header and on a line", "[edi_scope]") {
	auto docs = Parse(Edifact("INVOIC", "TDT+20+V1+30'LOC+7+DEHAM'DTM+35:20260115:102'"
	                                    "LIN+1'TDT+20'LOC+7+DEBRE'DTM+35:20260116:102'UNS+S'"));
	CHECK(Rows(docs.at(0)) ==
	      std::vector<std::string> {"UNH 1|header|-|-", "TDT 20|header|-|-", "LOC 7|header|-|TDT+20",
	                                "DTM 35|header|-|TDT+20/LOC+7", "LIN 1|detail|1|-", "TDT 20|detail|1|-",
	                                "LOC 7|detail|1|TDT+20", "DTM 35|detail|1|TDT+20/LOC+7", "UNS S|summary|-|-",
	                                "UNT 1|summary|-|-"});
}

TEST_CASE("INVOIC: the RFF of a package is inside PAC and PCI", "[edi_scope]") {
	auto docs = Parse(Edifact("INVOIC", "PAC+1++CT'MEA+PD'PCI+33E'RFF+ON:PKG'DTM+171:20260104:102'GIN+BJ+1'UNS+S'"));
	CHECK(Rows(docs.at(0)) == std::vector<std::string> {
	                              "UNH 1|header|-|-", "PAC 1|header|-|-", "MEA PD|header|-|PAC+1",
	                              "PCI 33E|header|-|PAC+1", "RFF ON|header|-|PAC+1/PCI+33E",
	                              "DTM 171|header|-|PAC+1/PCI+33E", "GIN BJ|header|-|PAC+1/PCI+33E",
	                              "UNS S|summary|-|-", "UNT 1|summary|-|-"});
}

TEST_CASE("INVOIC: a line's MOA does not take the RFF after it", "[edi_scope]") {
	// no PRI between MOA+203 and RFF+ON; the MOA of a line has only CUX, so DTM+2 after it is the line's too
	auto docs = Parse(Edifact("INVOIC", "LIN+1'MOA+203:100'CUX+2:EUR'RFF+ON:L1'DTM+171:20260106:102'MOA+66:1'"
	                                    "DTM+2:20260107:102'"));
	CHECK(Rows(docs.at(0)) == std::vector<std::string> {"UNH 1|header|-|-", "LIN 1|detail|1|-", "MOA 203|detail|1|-",
	                                                    "CUX 2|detail|1|MOA+203", "RFF ON|detail|1|-",
	                                                    "DTM 171|detail|1|RFF+ON", "MOA 66|detail|1|-",
	                                                    "DTM 2|detail|1|-", "UNT 1|summary|-|-"});
}

TEST_CASE("INVOIC: the TAX of the summary has its MOA and its LOC", "[edi_scope]") {
	// as the header's TAX (D.96A SG6: TAX MOA LOC); the MOA after the LOC is still the tax's
	auto docs = Parse(Edifact("INVOIC", "UNS+S'TAX+7+VAT'MOA+125:100'LOC+17+DE'MOA+124:19'"));
	CHECK(Rows(docs.at(0)) == std::vector<std::string> {"UNH 1|header|-|-", "UNS S|summary|-|-", "TAX 7|summary|-|-",
	                                                    "MOA 125|summary|-|TAX+7", "LOC 17|summary|-|TAX+7",
	                                                    "MOA 124|summary|-|TAX+7", "UNT 1|summary|-|-"});
}

TEST_CASE("INVOIC: a segment of the header in a line or in the summary is out of place and ends nothing", "[edi_scope]") {
	auto docs = Parse(Edifact("INVOIC", "AJT+1'FTX+AAI+++a'EQD+CN+C1'LIN+1'AJT+2'MOA+203:100'EQD+CN+C2'INP+1'MOA+66:1'"
	                                    "UNS+S'GIR+1+S:BN'EQD+CN+C3'MOA+77:119'"));
	CHECK(Rows(docs.at(0)) == std::vector<std::string> {
	                              "UNH 1|header|-|-", "AJT 1|header|-|-", "FTX AAI|header|-|AJT+1", "EQD CN|header|-|-",
	                              "LIN 1|detail|1|-", "AJT 2|detail|1|?", "MOA 203|detail|1|-", "EQD CN|detail|1|-",
	                              "INP 1|detail|1|?", "MOA 66|detail|1|-", "UNS S|summary|-|-", "GIR 1|summary|-|?",
	                              "EQD CN|summary|-|?", "MOA 77|summary|-|-", "UNT 1|summary|-|-"});
}

TEST_CASE("ORDERS: the header's TAX has its MOA, a SCC its QTY and DTM", "[edi_scope]") {
	auto docs = Parse(Edifact("ORDERS", "NAD+BY'RFF+VA:1'TAX+7+VAT'MOA+124:19'SCC+1'QTY+113:100'DTM+2:20260510:102'"
	                                    "LIN+1'QTY+21:1'SCC+1'QTY+1:1'DTM+2:20260511:102'UNS+S'"));
	CHECK(Rows(docs.at(0)) ==
	      std::vector<std::string> {
	          "UNH 1|header|-|-",           "NAD BY|header|-|-",        "RFF VA|header|-|NAD+BY",
	          "TAX 7|header|-|-",           "MOA 124|header|-|TAX+7",   "SCC 1|header|-|-",
	          "QTY 113|header|-|SCC+1",     "DTM 2|header|-|SCC+1/QTY+113",
	          "LIN 1|detail|1|-",           "QTY 21|detail|1|-",        "SCC 1|detail|1|-",
	          "QTY 1|detail|1|SCC+1",       "DTM 2|detail|1|SCC+1/QTY+1",
	          "UNS S|summary|-|-",          "UNT 1|summary|-|-"});
}

TEST_CASE("X12 850: N9 has its MSG, a party of a subline its REF", "[edi_scope]") {
	auto docs = Parse(X12("850", "PO", "BEG*00*NE*1~N9*L1*NOTES~MSG*header note~PO1*1*2~N9*L1*LINE~MSG*line note~"
	                                   "SLN*1**I~N1*ST*Sub~REF*DP*9~CTT*1~"));
	CHECK(Rows(docs.at(0)) ==
	      std::vector<std::string> {"ST 850|header|-|-", "BEG 00|header|-|-", "N9 L1|header|-|-",
	                                "MSG header note|header|-|N9+L1", "PO1 1|detail|1|-", "N9 L1|detail|1|-",
	                                "MSG line note|detail|1|N9+L1", "SLN 1|detail|1|-", "N1 ST|detail|1|SLN+1",
	                                "REF DP|detail|1|SLN+1/N1+ST", "CTT 1|summary|-|-", "SE 1|summary|-|-"});
}

TEST_CASE("X12 810: the REF of a subline is inside SLN", "[edi_scope]") {
	auto docs = Parse(X12("810", "IN", "BIG*20260101*1~IT1*1~SLN*1**I~REF*LI*SUB~TDS*100~"));
	CHECK(Rows(docs.at(0)) == std::vector<std::string> {"ST 810|header|-|-", "BIG 20260101|header|-|-",
	                                                    "IT1 1|detail|1|-", "SLN 1|detail|1|-",
	                                                    "REF LI|detail|1|SLN+1", "TDS 100|summary|-|-",
	                                                    "SE 1|summary|-|-"});
}

TEST_CASE("a group's trigger without a qualifier gives the tag alone", "[edi_scope]") {
	auto docs = Parse(Edifact("DESADV", "BGM+351'CPS+1'PAC+++CT'MEA+PD'"));
	CHECK(Row(*docs.at(0).segments, 4) == "MEA PD|detail|-|CPS+1/PAC");
}

TEST_CASE("a long qualifier is cut at 35 characters and its text is not repeated", "[edi_scope]") {
	// 100 kB stand where the party qualifier belongs, and 5000 segments are nested below it
	auto docs = Parse(Edifact("INVOIC", "NAD+" + std::string(100000, 'A') + "'CTA+IC'" + Repeat("COM+1:TE'", 5000)));
	auto &s = *docs.at(0).segments;
	REQUIRE(s.message.SegmentCount() == 5004);
	std::string nad = "NAD+" + std::string(35, 'A');
	CHECK(s.scope.Within(2) == nad);
	CHECK(s.scope.Within(3) == nad + "/CTA+IC");
	CHECK(s.scope.Within(5002) == nad + "/CTA+IC");
	CHECK(s.scope.within.size() == 2);
	CHECK(TextBytes(s.scope) == 39 + 46);
}

TEST_CASE("the cut counts characters and never splits one", "[edi_scope]") {
	// é is the 35th character, two bytes long
	auto a = std::string(34, 'a');
	auto docs = Parse(Edifact("INVOIC", "NAD+" + a + "\xC3\xA9"
	                                                "bbb'RFF+VA:1'"));
	CHECK(docs.at(0).segments->scope.Within(2) == "NAD+" + a + "\xC3\xA9");
	// 36 euro signs of three bytes each: 35 of them
	auto euros = Parse(Edifact("INVOIC", "NAD+" + Repeat("\xE2\x82\xAC", 36) + "'RFF+VA:1'"));
	CHECK(euros.at(0).segments->scope.Within(2) == "NAD+" + Repeat("\xE2\x82\xAC", 35));
}

TEST_CASE("every mapped message type has a complete group table for the column", "[edi_scope]") {
	struct Type {
		const char *name;
		EdiSyntax syntax;
		const EdiGroupSpec &(*mapper)();
	};
	const Type types[] = {
	    {"INVOIC", EdiSyntax::Edifact, InvoicGroups}, {"ORDERS", EdiSyntax::Edifact, OrdersGroups},
	    {"DESADV", EdiSyntax::Edifact, DesadvGroups}, {"810", EdiSyntax::X12, X12InvoiceGroups},
	    {"856", EdiSyntax::X12, X12ShipNoticeGroups}, {"850", EdiSyntax::X12, X12PurchaseOrderGroups},
	    {"855", EdiSyntax::X12, X12OrderAckGroups},   {"830", EdiSyntax::X12, X12ScheduleGroups},
	};
	std::set<const EdiGroupSpec *> seen;
	for (auto &t : types) {
		INFO(t.name);
		auto spec = SegmentGroups(t.name, t.syntax);
		REQUIRE(spec);
		// the mappers of INVOIC, ORDERS, DESADV, 850, 855 and 856 read the same table; the others' hold only what they read
		std::string name = t.name;
		CHECK((spec == &t.mapper()) == (name == "INVOIC" || name == "ORDERS" || name == "DESADV" || name == "850" ||
		                                name == "855" || name == "856"));
		CHECK(seen.insert(spec).second);
		CHECK(CheckTable(*spec) <= 4);
	}
	CHECK(SegmentGroups("ORDRSP", EdiSyntax::Edifact) == nullptr);
	CHECK(SegmentGroups("860", EdiSyntax::X12) == nullptr);
	CHECK(SegmentGroups("810", EdiSyntax::Edifact) == nullptr);
	CHECK(SegmentGroups("INVOIC", EdiSyntax::X12) == nullptr);
}

TEST_CASE("every committed message has as many lines as the mapper's tree has", "[edi_scope]") {
	// some mappers have tables of their own; both must count the same LIN / IT1 / PO1 groups
	auto mapper = [](const std::string &type, EdiSyntax syntax) -> const EdiGroupSpec * {
		if (syntax == EdiSyntax::Edifact) {
			return type == "INVOIC" ? &InvoicGroups() : type == "ORDERS" ? &OrdersGroups()
			       : type == "DESADV" ? &DesadvGroups() : nullptr;
		}
		return type == "810" ? &X12InvoiceGroups() : type == "856" ? &X12ShipNoticeGroups()
		       : type == "850" ? &X12PurchaseOrderGroups() : type == "855" ? &X12OrderAckGroups()
		       : type == "830" ? &X12ScheduleGroups() : nullptr;
	};
	size_t checked = 0, with_lines = 0;
	for (auto &entry : std::filesystem::recursive_directory_iterator("test/data/committed")) {
		if (!entry.is_regular_file()) {
			continue;
		}
		auto bytes = Slurp(entry.path().string());
		if (bytes.rfind("UNA", 0) != 0 && bytes.rfind("UNB", 0) != 0 && bytes.rfind("UNH", 0) != 0 &&
		    bytes.rfind("ISA", 0) != 0) {
			continue;
		}
		for (auto &doc : Parse(bytes)) {
			if (!doc.segments || !doc.segments->scope.grouped) {
				continue;
			}
			auto &s = *doc.segments;
			auto syntax = bytes.rfind("ISA", 0) == 0 ? EdiSyntax::X12 : EdiSyntax::Edifact;
			auto spec = mapper(s.message.type, syntax);
			INFO(entry.path().string() << " " << s.message.type);
			REQUIRE(spec);
			uint32_t lines = 0;
			for (auto &at : s.scope.segments) {
				lines = std::max(lines, at.line);
			}
			CHECK(lines == LineGroups(BuildGroups(s.message, *spec)));
			checked++;
			with_lines += lines > 0;
		}
	}
	CHECK(checked >= 30);
	CHECK(with_lines >= 20);
}

TEST_CASE("include_segments changes nothing else; off by default", "[edi_scope]") {
	CHECK_FALSE(ParseOptions().include_segments);
	for (auto path : {"smooks/invoic.txt", "edinet/x12.810a.edi", "staedi/simple810.edi", "staedi/invoic_d97b_bad.edi",
	                  "staedi/invoice810_po850_dual.edi", "edinet/edifact.ORDRSP.edi"}) {
		INFO(path);
		auto bytes = Slurp(std::string("test/data/committed/") + path);
		auto off = Parse(bytes, false);
		auto on = Parse(bytes, true);
		REQUIRE(off.size() == on.size());
		for (size_t i = 0; i < off.size(); i++) {
			CHECK_FALSE(off[i].segments);
			CHECK(on[i].segments);
			CHECK(off[i].raw_json == on[i].raw_json);
			CHECK(off[i].document_json == on[i].document_json);
			CHECK(bool(off[i].invoice) == bool(on[i].invoice));
			REQUIRE(off[i].warnings.size() == on[i].warnings.size());
			for (size_t w = 0; w < off[i].warnings.size(); w++) {
				CHECK(off[i].warnings[w].rule == on[i].warnings[w].rule);
				CHECK(off[i].warnings[w].location == on[i].warnings[w].location);
				CHECK(off[i].warnings[w].message == on[i].warnings[w].message);
			}
		}
	}
}

TEST_CASE("a failed message and XML have no segments", "[edi_scope]") {
	// the first message has no UNT
	auto docs = Parse("UNB+UNOA:3+A+B+260101:1200+1'UNH+1+INVOIC:D:96A:UN'BGM+380+1'"
	                  "UNH+2+INVOIC:D:96A:UN'BGM+380+2'UNT+3+2'UNZ+2+1'");
	REQUIRE(docs.size() == 2);
	CHECK(docs[0].failed);
	CHECK_FALSE(docs[0].segments);
	CHECK(docs[1].segments);
	auto xml = Read("kosit/standard/01.01a-INVOICE_ubl.xml");
	CHECK_FALSE(xml.at(0).segments);
}

TEST_CASE("strict EDI dates", "[edi_scope][date]") {
	// value, format code, composite
	auto date = [](const char *value, const char *format) { return EdiStrictDate(value, format, true); };
	CHECK(date("060515", "101") == "2006-05-15");
	CHECK(date("690101", "101") == "2069-01-01");
	CHECK(date("700101", "101") == "1970-01-01");
	CHECK(date("20060515", "102") == "2006-05-15");
	CHECK(date("202608160700", "203") == "2026-08-16");
	CHECK(date("20260816070059", "204") == "2026-08-16");
	CHECK(date("202608160700+01", "303") == "2026-08-16");
	CHECK(date("202608160700Z", "303") == "2026-08-16");
	CHECK(date("20260816070059CET", "304") == "2026-08-16");
	CHECK(date("20060515", "") == "2006-05-15"); // no code: 8 digits
	CHECK(date("060515", "") == "");
	// leap years
	CHECK(date("20240229", "102") == "2024-02-29");
	CHECK(date("20000229", "102") == "2000-02-29");
	CHECK(date("19000229", "102") == "");
	CHECK(date("20230229", "102") == "");
	CHECK(date("20240230", "102") == "");
	CHECK(date("19999715", "102") == ""); // staedi/invoic_d93a_una.edi, DTM+4
	CHECK(date("20240431", "102") == "");
	CHECK(date("20240001", "102") == "");
	CHECK(date("20240100", "102") == "");
	// ranges and unknown codes (staedi/orders_718_range.edi)
	CHECK(date("2006051520060520", "718") == "");
	CHECK(date("20060515", "718") == "");
	CHECK(date("20060515", "999") == "");
	// wrong lengths
	CHECK(date("2006051", "102") == "");
	CHECK(date("200605150", "102") == "");
	CHECK(date("060515", "102") == "");
	CHECK(date("20060515", "101") == "");
	CHECK(date("20260816070", "203") == "");
	CHECK(date("2026081607000", "203") == "");
	CHECK(date("202608160700", "204") == "");
	CHECK(date("202608160700", "303") == "");     // no zone
	CHECK(date("202608160700+0100", "303") == ""); // a zone of five characters
	CHECK(date("20260816070059", "304") == "");
	CHECK(date("20260816070059+010", "304") == "");
	// letters and empty
	CHECK(date("2006O515", "102") == "");
	CHECK(date("20260816ab00", "203") == "");
	CHECK(date("20260816ab00+01", "303") == "");
	CHECK(date("", "102") == "");
	CHECK(date("", "") == "");
	// there is no year 0, though the calendar arithmetic would give one
	CHECK(date("00000101", "102") == "");
	CHECK(date("00000101", "") == "");
	CHECK(date("000001010700", "203") == "");
	CHECK(EdiStrictDate("00000101", "", false) == "");
	CHECK(EdiStrictDate("000101", "", false) == "2000-01-01"); // six digits: the year is 2000
	// an element that is not composite (X12): 8 or 6 digits, the code is not looked at
	CHECK(EdiStrictDate("20030910", "", false) == "2003-09-10");
	CHECK(EdiStrictDate("030910", "", false) == "2003-09-10");
	CHECK(EdiStrictDate("990802", "", false) == "1999-08-02");
	CHECK(EdiStrictDate("20030230", "", false) == "");
	CHECK(EdiStrictDate("0309101", "", false) == "");
	CHECK(EdiStrictDate("soon", "", false) == "");
}

//! For the mutation runs of the two tokenisers: a scope for any message they can produce, one entry per segment, every
//! text index inside the table. Declared in test_edifact.cpp and test_x12.cpp.
void CheckScopeInvariants(const edi::EdiMessage &message, edi::EdiSyntax syntax) {
	auto scope = edi::BuildScope(message, syntax);
	REQUIRE(scope.segments.size() == message.SegmentCount());
	for (auto &at : scope.segments) {
		REQUIRE((at.within == edi::kNoWithin || at.within < scope.within.size()));
		REQUIRE(at.line <= message.SegmentCount());
		REQUIRE((at.section == edi::SegmentSection::None) != scope.grouped);
	}
}
