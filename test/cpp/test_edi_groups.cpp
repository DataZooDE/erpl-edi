// Segment group tree (ADR 0006, decision 7) on hand-built messages: the tree must not depend on a tokeniser.
#include "catch.hpp"
#include "edi_groups.hpp"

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
} // namespace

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
	CHECK(tree.Segments(m, "SAC").size() == 1);
	CHECK(tree.Segments(m, "TDS").size() == 1);
}
