// Segment group tree (ADR 0006, decision 7) on hand-built messages: the tree must not depend on a tokeniser.
#include "catch.hpp"
#include "edi_groups.hpp"
#include "edi_scope.hpp"
#include "test_timing.hpp"

#include <chrono>

using namespace edi;

namespace {
//! A message of tags only, one value each: enough for the tree, which looks at tags.
EdiMessage Tags(std::vector<std::string> tags) {
	EdiMessage m;
	for (auto &t : tags) {
		EdiMessage::Segment s;
		s.tag_start = m.text.size();
		s.tag_length = t.size();
		s.first_value = m.values.size();
		s.value_count = 0;
		m.text += t;
		m.segments.push_back(s);
	}
	return m;
}

//! The group a segment stands in as the chain of triggers, "LIN/SCC/QTY"; "" for the root.
std::string GroupOf(const EdiGroup &group, size_t segment, const std::string &path = "") {
	for (auto i : group.segments) {
		if (i == segment) {
			return path;
		}
	}
	for (auto &c : group.children) {
		auto found = GroupOf(c, segment, path.empty() ? c.spec->trigger : path + "/" + c.spec->trigger);
		if (found != "-") {
			return found;
		}
	}
	return "-";
}
} // namespace

TEST_CASE("The group trees of the seven message types: a loop's segments stay in the loop", "[edi_groups]") {
	struct Case {
		const char *name;
		const EdiGroupSpec &spec;
		std::vector<std::string> tags;
		std::vector<std::string> groups; // of every segment after UNH / ST, without UNT / SE
	};
	auto table = [](const char *type, EdiSyntax syntax) -> const EdiGroupSpec & { return *SegmentGroups(type, syntax); };
	const Case cases[] = {
	    {"ORDERS", OrdersGroups(),
	     {"UNH", "BGM", "DTM", "EQD", "FTX", "SCC", "QTY", "DTM", "LIN", "QTY",  "MOA", "DTM",
	      "SCC", "QTY", "DTM", "PAC", "PCI", "RFF", "DTM", "UNS", "MOA", "ALC", "MOA", "UNT"},
	     {"", "", "EQD", "EQD", "SCC", "SCC/QTY", "SCC/QTY", "LIN", "LIN", "LIN", "LIN", "LIN/SCC", "LIN/SCC/QTY",
	      "LIN/SCC/QTY", "LIN/PAC", "LIN/PAC/PCI", "LIN/PAC/PCI", "LIN/PAC/PCI", "UNS", "UNS", "UNS/ALC", "UNS/ALC"}},
	    {"850", X12PurchaseOrderGroups(),
	     {"ST", "BEG", "AMT", "DTM", "N9", "DTM", "PO1", "CUR", "PID", "AMT", "REF", "DTM", "SLN", "PID", "DTM", "CTT",
	      "AMT", "SE"},
	     {"", "AMT", "AMT", "N9", "N9", "PO1", "PO1", "PO1/PID", "PO1/AMT", "PO1/AMT", "PO1", "PO1/SLN", "PO1/SLN",
	      "PO1/SLN", "", "AMT"}},
	    {"855", X12OrderAckGroups(),
	     {"ST", "BAK", "N9", "DTM", "PO1", "PER", "PID", "ACK", "DTM", "SLN", "PID", "ACK", "PO1", "N1", "SCH", "CTT",
	      "SE"},
	     {"", "N9", "N9", "PO1", "PO1", "PO1/PID", "PO1/ACK", "PO1/ACK", "PO1/SLN", "PO1/SLN", "PO1/SLN", "PO1",
	      "PO1/N1", "PO1/N1", ""}},
	    {"DESADV", table("DESADV", EdiSyntax::Edifact),
	     {"UNH", "BGM", "DTM", "EQD", "MEA", "CPS", "PAC", "PCI", "GIN", "LIN", "QTY", "DGS", "QTY", "SGP", "QTY", "PCI",
	      "GIN", "UNT"},
	     {"", "", "EQD", "EQD", "CPS", "CPS/PAC", "CPS/PAC/PCI", "CPS/PAC/PCI/GIN", "CPS/LIN", "CPS/LIN", "CPS/LIN/DGS",
	      "CPS/LIN/DGS", "CPS/LIN/SGP", "CPS/LIN/SGP", "CPS/LIN/PCI", "CPS/LIN/PCI/GIN"}},
	    {"810", table("810", EdiSyntax::X12),
	     {"ST", "BIG", "DTM", "IT1", "PID", "V1", "DTM", "SAC", "TXI", "TDS", "SAC", "TXI", "CTT", "SE"},
	     {"", "", "IT1", "IT1/PID", "IT1/V1", "IT1/V1", "IT1/SAC", "IT1/SAC", "", "SAC", "SAC", ""}},
	    {"856", table("856", EdiSyntax::X12),
	     {"ST", "BSN", "DTM", "HL", "V1", "DTM", "HL", "CLD", "REF", "CLD", "REF", "CTT", "SE"},
	     {"", "", "HL", "HL/V1", "HL/V1", "HL", "HL/CLD", "HL/CLD", "HL/CLD", "HL/CLD", ""}},
	    {"830", table("830", EdiSyntax::X12),
	     {"ST", "BFR", "LIN", "SLN", "PID", "FST", "SDQ", "CTT", "SE"},
	     {"", "LIN", "LIN/SLN", "LIN/SLN", "LIN/FST", "LIN/FST", ""}},
	};
	for (auto &c : cases) {
		INFO(c.name);
		auto m = Tags(c.tags);
		std::vector<size_t> unplaced;
		auto tree = BuildGroups(m, c.spec, &unplaced);
		CHECK(unplaced.empty());
		std::vector<std::string> groups;
		for (size_t i = 1; i + 1 < c.tags.size(); i++) {
			groups.push_back(GroupOf(tree, i));
		}
		CHECK(groups == c.groups);
	}
}

TEST_CASE("DESADV: equipment out of place does not end a line or its CPS", "[edi_groups]") {
	for (bool packed : {true, false}) {
		INFO(packed);
		auto m = Tags(packed ? std::vector<std::string> {"UNH", "BGM", "CPS", "LIN", "EQD", "QTY", "CPS", "UNT"}
		                     : std::vector<std::string> {"UNH", "BGM", "LIN", "LIN", "EQD", "QTY", "LIN", "UNT"});
		std::vector<size_t> unplaced;
		auto tree = BuildGroups(m, DesadvGroups(), &unplaced);
		CHECK(unplaced == std::vector<size_t> {4});
		CHECK(tree.Children("EQD").empty());
		CHECK(GroupOf(tree, 5) == (packed ? "CPS/LIN" : "LIN"));
	}
}

TEST_CASE("DESADV: an amount inside a CPS does not end it", "[edi_groups]") {
	auto m = Tags({"UNH", "BGM", "CPS", "PAC", "MOA", "PCI", "LIN", "MOA", "UNT"});
	std::vector<size_t> unplaced;
	auto tree = BuildGroups(m, DesadvGroups(), &unplaced);
	CHECK(unplaced == std::vector<size_t> {4});
	CHECK(GroupOf(tree, 5) == "CPS/PAC/PCI");
	CHECK(GroupOf(tree, 7) == "CPS/LIN"); // the line has a MOA of its own
}

TEST_CASE("The mappers of ORDERS, DESADV, 850, 855 and 856 read the table of the segments column", "[edi_groups]") {
	CHECK(&DesadvGroups() == SegmentGroups("DESADV", EdiSyntax::Edifact));
	CHECK(&X12ShipNoticeGroups() == SegmentGroups("856", EdiSyntax::X12));
	CHECK(&OrdersGroups() == SegmentGroups("ORDERS", EdiSyntax::Edifact));
	CHECK(&X12PurchaseOrderGroups() == SegmentGroups("850", EdiSyntax::X12));
	CHECK(&X12OrderAckGroups() == SegmentGroups("855", EdiSyntax::X12));
}

TEST_CASE("ORDERS: a header segment out of place in a line or the summary does not end it", "[edi_groups]") {
	auto m = Tags({"UNH", "BGM", "LIN", "QTY", "CUX", "DTM", "PRI", "UNS", "MOA", "CUX", "DTM", "RFF", "MOA", "UNT"});
	std::vector<size_t> unplaced;
	auto tree = BuildGroups(m, OrdersGroups(), &unplaced);
	CHECK(unplaced == std::vector<size_t> {4, 11}); // CUX on the line, RFF in the summary
	CHECK(tree.Segments(m, "DTM").empty());
	REQUIRE(tree.Children("LIN").size() == 1);
	CHECK(tree.Children("LIN")[0]->Segments(m, "DTM").size() == 1);
	CHECK(tree.Children("LIN")[0]->Children("PRI").size() == 1);
	REQUIRE(tree.Children("UNS").size() == 1);
	CHECK(tree.Children("UNS")[0]->Segments(m, "MOA").size() == 2);
	CHECK(tree.Children("UNS")[0]->Segments(m, "DTM").size() == 1);
}

TEST_CASE("A tag that stands before the lines does not end a PO1 or an IT1", "[edi_groups]") {
	for (std::string line : {"PO1", "IT1"}) {
		INFO(line);
		EdiGroupSpec pid {"PID", "PID", {}, {}};
		EdiGroupSpec loop {line, line, {"DTM"}, {pid}};
		EdiGroupSpec root {"test", "", {"FOB", "CTT"}, {loop}, {"FOB"}};
		auto m = Tags({"ST", "FOB", line, "FOB", "PID", "DTM", "CTT", "SE"});
		std::vector<size_t> unplaced;
		auto tree = BuildGroups(m, root, &unplaced);
		CHECK(unplaced == std::vector<size_t> {3});
		CHECK(tree.Segments(m, "FOB").size() == 1);
		REQUIRE(tree.Children(line).size() == 1);
		CHECK(tree.Children(line)[0]->Segments(m, "DTM").size() == 1);
		CHECK(tree.Children(line)[0]->Children("PID").size() == 1);
		CHECK(tree.Segments(m, "CTT").size() == 1); // the summary still closes the line
	}
}

TEST_CASE("RFF after NAD belongs to the party, RFF after the line groups to the line", "[edi_groups]") {
	auto m = Tags({"UNH", "BGM", "DTM", "RFF", "DTM", "NAD", "RFF", "CTA", "COM", "NAD", "CUX", "LIN", "QTY", "MOA",
	               "PRI", "RFF", "TAX", "UNS", "MOA", "TAX", "MOA", "UNT"});
	std::vector<size_t> unplaced;
	auto tree = BuildGroups(m, InvoicGroups(), &unplaced);
	CHECK(unplaced.empty());
	CHECK(tree.Segments(m, "BGM").size() == 1);
	CHECK(tree.Segments(m, "DTM").size() == 1);           // the RFF's DTM went into the RFF group
	REQUIRE(tree.Children("RFF").size() == 1);
	CHECK(tree.Children("RFF")[0]->segments.size() == 2); // RFF, DTM
	auto nads = tree.Children("NAD");
	REQUIRE(nads.size() == 2);
	CHECK(nads[0]->Children("RFF").size() == 1);
	REQUIRE(nads[0]->Children("CTA").size() == 1);
	CHECK(nads[0]->Children("CTA")[0]->segments.size() == 2); // CTA, COM
	REQUIRE(tree.Children("LIN").size() == 1);
	auto *lin = tree.Children("LIN")[0];
	CHECK(lin->Segments(m, "QTY").size() == 1);
	CHECK(lin->Children("MOA").size() == 1);
	CHECK(lin->Children("PRI").size() == 1);
	CHECK(lin->Children("RFF").size() == 1);
	CHECK(lin->Children("TAX").size() == 1);
	REQUIRE(tree.Children("UNS").size() == 1); // the summary's TAX and MOA are not the line's
	auto *uns = tree.Children("UNS")[0];
	CHECK(uns->Children("MOA").size() == 1);
	REQUIRE(uns->Children("TAX").size() == 1);
	CHECK(uns->Children("TAX")[0]->segments.size() == 2); // TAX, MOA
}

TEST_CASE("INVOIC: what stands under a package, a transport or a line stays there", "[edi_groups]") {
	auto m = Tags({"UNH", "BGM", "TDT", "LOC", "DTM", "RFF", "PAC", "PCI", "RFF", "DTM", "LIN", "DGS", "MOA", "RFF",
	               "PAC", "PCI", "RFF", "TAX", "NAD", "ALC", "MOA", "GIS", "MOA", "UNS", "UNT"});
	std::vector<size_t> unplaced;
	auto tree = BuildGroups(m, InvoicGroups(), &unplaced);
	CHECK(unplaced.empty());
	for (auto tag : {"RFF", "NAD", "TAX", "ALC", "MOA"}) {
		INFO(tag);
		CHECK(tree.Children(tag).empty()); // none is the header's
	}
	CHECK(tree.Segments(m, "DTM").empty());
	REQUIRE(tree.Children("PAC").size() == 1);
	REQUIRE(tree.Children("PAC")[0]->Children("PCI").size() == 1);
	CHECK(tree.Children("PAC")[0]->Children("PCI")[0]->segments == std::vector<size_t> {7, 8, 9});
	REQUIRE(tree.Children("LIN").size() == 1);
	auto *lin = tree.Children("LIN")[0];
	CHECK(lin->segments == std::vector<size_t> {10, 11}); // LIN, DGS
	REQUIRE(lin->Children("RFF").size() == 1);
	CHECK(lin->Children("RFF")[0]->trigger() == 13); // the one after MOA, not the one of the package
	CHECK(lin->Children("MOA").size() == 1);
	CHECK(lin->Children("TAX").size() == 1);
	CHECK(lin->Children("NAD").size() == 1);
	CHECK(lin->Children("ALC").size() == 1);
	CHECK(lin->Children("GIS").size() == 1);
}

TEST_CASE("INVOIC: segments out of the published order do not end an allowance, a line or the summary", "[edi_groups]") {
	auto m = Tags({"UNH", "BGM", "LIN", "AJT", "QTY", "ALC", "RFF", "DTM", "PCD", "MOA", "TAX", "UNS", "MOA", "EQD", "MOA", "DTM",
	               "MOA", "CUX", "MOA", "TAX", "MOA", "LOC", "MOA", "UNT"});
	std::vector<size_t> unplaced;
	auto tree = BuildGroups(m, InvoicGroups(), &unplaced);
	CHECK(unplaced == std::vector<size_t> {3, 13}); // AJT on the line, EQD in the summary
	CHECK(tree.Children("CUX").empty());
	REQUIRE(tree.Children("LIN").size() == 1);
	auto *lin = tree.Children("LIN")[0];
	CHECK(lin->Segments(m, "QTY").size() == 1);
	CHECK(lin->Children("TAX").empty());
	REQUIRE(lin->Children("ALC").size() == 1);
	for (auto tag : {"RFF", "PCD", "MOA", "TAX"}) {
		INFO(tag);
		CHECK(lin->Children("ALC")[0]->Children(tag).size() == 1);
	}
	REQUIRE(tree.Children("UNS").size() == 1);
	auto *uns = tree.Children("UNS")[0];
	CHECK(uns->Children("MOA").size() == 4);
	REQUIRE(uns->Children("TAX").size() == 1);
	CHECK(uns->Children("TAX")[0]->Segments(m, "MOA").size() == 2);
}

TEST_CASE("A member of the line after a child group returns to the line", "[edi_groups]") {
	auto m = Tags({"UNH", "BGM", "LIN", "PRI", "QTY", "LIN", "UNS", "UNT"});
	auto tree = BuildGroups(m, InvoicGroups());
	auto lines = tree.Children("LIN");
	REQUIRE(lines.size() == 2);
	CHECK(lines[0]->Segments(m, "QTY").size() == 1);
}

TEST_CASE("Segments that fit nowhere are kept and reported", "[edi_groups]") {
	auto m = Tags({"UNH", "BGM", "XYZ", "LIN", "ZZZ", "UNT"});
	std::vector<size_t> unplaced;
	auto tree = BuildGroups(m, InvoicGroups(), &unplaced);
	CHECK(unplaced == std::vector<size_t> {2, 4});
	CHECK(tree.Segments(m, "XYZ").size() == 1);
	CHECK(tree.Children("LIN")[0]->Segments(m, "ZZZ").size() == 1);
}

TEST_CASE("X12 810: TDS closes the IT1 loop, SAC after TDS is the summary's", "[edi_groups]") {
	auto m = Tags({"ST", "BIG", "N1", "N3", "N4", "N1", "IT1", "PID", "SAC", "IT1", "TDS", "SAC", "CTT", "SE"});
	auto tree = BuildGroups(m, X12InvoiceGroups());
	CHECK(tree.Children("N1").size() == 2);
	CHECK(tree.Children("N1")[0]->segments.size() == 3);
	auto lines = tree.Children("IT1");
	REQUIRE(lines.size() == 2);
	CHECK(lines[0]->Children("PID").size() == 1);
	CHECK(lines[0]->Children("SAC").size() == 1);
	CHECK(tree.Children("SAC").size() == 1);
	CHECK(tree.Segments(m, "TDS").size() == 1);
}

TEST_CASE("X12 810: a segment of the header inside a line does not end it", "[edi_groups]") {
	auto m = Tags({"ST", "BIG", "IT1", "FOB", "NTE", "INC", "N9", "PID", "TDS", "SE"});
	auto tree = BuildGroups(m, X12InvoiceGroups());
	auto lines = tree.Children("IT1");
	REQUIRE(lines.size() == 1);
	CHECK(lines[0]->Children("PID").size() == 1);
	CHECK(lines[0]->Segments(m, "NTE").size() == 1);
	CHECK(tree.Children("N9").empty());
	CHECK(tree.Segments(m, "TDS").size() == 1);
}

TEST_CASE("X12 830: an FST after an SDP is in its loop, and NTE does not end the item", "[edi_groups]") {
	auto m = Tags({"ST", "BFR", "LIN", "SDP", "FST", "SDQ", "LIN", "NTE", "FST", "CTT", "SE"});
	auto tree = BuildGroups(m, X12ScheduleGroups());
	auto lines = tree.Children("LIN");
	REQUIRE(lines.size() == 2);
	REQUIRE(lines[0]->Children("SDP").size() == 1);
	CHECK(lines[0]->Children("SDP")[0]->Segments(m, "FST").size() == 1);
	CHECK(lines[1]->Children("FST").size() == 1);
	CHECK(tree.Segments(m, "CTT").size() == 1);
}

TEST_CASE("Elements: nesting with gaps, and linear time on a maximal segment", "[edi_groups]") {
	ParseContext ctx;
	std::string seg = "FTX+AAI+3++a:b::d*e+5";
	auto ics = ParseEdifact(ByteView(std::string("UNA:+.?*'UNB+UNOC:4+S+R+260110:0900+1'UNH+1+INVOIC:D:96A:UN'") + seg +
	                                 "'UNT+3+1'UNZ+1+1'"),
	                        ctx);
	auto el = Elements(ics.at(0).messages.at(0).Seg(1));
	REQUIRE(el.size() == 5);
	CHECK(el[0] == EdiElements::value_type {{"AAI"}});
	CHECK(el[2] == EdiElements::value_type {{""}});
	CHECK(el[3] == EdiElements::value_type {{"a", "b", "", "d"}, {"e"}});
	CHECK(el[4] == EdiElements::value_type {{"5"}});

	// 99 elements of 999 repetitions each (the crew's 7.97 s case), within every limit
	std::string big = "FTX";
	for (int e = 0; e < 99; e++) {
		big += "+";
		for (int r = 0; r < 999; r++) {
			big += r ? "*x" : "x";
		}
	}
	ParseContext ctx2;
	auto start = std::chrono::steady_clock::now();
	auto ics2 = ParseEdifact(ByteView(std::string("UNA:+.?*'UNB+UNOC:4+S+R+260110:0900+1'UNH+1+INVOIC:D:96A:UN'") + big +
	                                  "'UNT+3+1'UNZ+1+1'"),
	                         ctx2);
	auto el2 = Elements(ics2.at(0).messages.at(0).Seg(1));
	auto took = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	CHECK(el2.size() == 99);
	CHECK(el2[98].size() == 999);
	CHECK(took < edi_test::Budget(1.0));
}
