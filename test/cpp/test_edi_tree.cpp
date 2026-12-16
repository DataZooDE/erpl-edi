// The HL / CPS pointer tree (ADR 0008, decision 10) on hand-built messages. The expected parents and depths are
// written out from the ADR's rules (the parent must already have appeared; depth 1 is outermost, capped at 99), not
// taken from the builder's output.
#include "catch.hpp"
#include "edi_groups.hpp"
#include "test_timing.hpp"

#include <chrono>

using namespace edi;

namespace {

struct Node {
	std::string id, parent;
	std::vector<std::string> more; // tags after the trigger: the members of the group
};

//! A message of one trigger per node, with its members; ids and parents beside it, indexed by the trigger's segment.
struct Fixture {
	EdiMessage msg;
	EdiGroupSpec spec;
	EdiGroup tree;
	std::vector<std::string> id_at, parent_at; // by segment index
	std::vector<const EdiGroup *> groups;

	Fixture(const std::string &trigger, const std::vector<Node> &nodes) {
		spec = EdiGroupSpec {"test", "", {}, {{trigger, trigger, {"LIN", "PAC", "MEA", "SN1"}, {}}}};
		auto add = [&](const std::string &tag, const std::string &id, const std::string &parent) {
			EdiMessage::Segment s;
			s.tag_start = msg.text.size();
			s.tag_length = tag.size();
			s.first_value = msg.values.size();
			s.value_count = 0;
			msg.text += tag;
			msg.segments.push_back(s);
			id_at.push_back(id);
			parent_at.push_back(parent);
		};
		for (auto &n : nodes) {
			add(trigger, n.id, n.parent);
			for (auto &t : n.more) {
				add(t, "", "");
			}
		}
		tree = BuildGroups(msg, spec);
		groups = tree.Children(trigger);
	}
	PointerTree Build(const PointerLimits &limits = PointerLimits()) const {
		return BuildPointerTree(
		    groups, [this](const EdiGroup &g) { return id_at[g.trigger()]; },
		    [this](const EdiGroup &g) { return parent_at[g.trigger()]; }, limits);
	}
};

//! The parent of every node as its id ("" for the root), for comparing with the ADR's rules.
std::vector<std::string> ParentIds(const Fixture &f, const PointerTree &t) {
	std::vector<std::string> out;
	for (auto &n : t.nodes) {
		out.push_back(n.parent == kPointerRoot ? "" : f.id_at[t.nodes[n.parent].group->trigger()]);
	}
	return out;
}
std::vector<uint32_t> Depths(const PointerTree &t) {
	std::vector<uint32_t> out;
	for (auto &n : t.nodes) {
		out.push_back(n.depth);
	}
	return out;
}
using Strs = std::vector<std::string>;
using Ints = std::vector<uint32_t>;
using Idx = std::vector<size_t>;

PointerLimits Cps() {
	PointerLimits l;
	l.rule = "edi.structure.cps_parent";
	return l;
}
} // namespace

TEST_CASE("HL S/O/P/I: every level hangs from the one above, packs under the order", "[edi_tree]") {
	Fixture f("HL", {{"1", "", {}}, {"2", "1", {}}, {"3", "2", {}}, {"4", "3", {}}, {"5", "2", {}}, {"6", "5", {}}});
	auto t = f.Build();
	REQUIRE(t.nodes.size() == 6);
	CHECK(t.diagnostics.empty());
	CHECK(ParentIds(f, t) == Strs {"", "1", "2", "3", "2", "5"});
	CHECK(Depths(t) == Ints {1, 2, 3, 4, 3, 4});
	CHECK(t.roots == Idx {0});
	CHECK(t.nodes[1].children == Idx {2, 4}); // the order has both packs
	CHECK(t.nodes[2].children == Idx {3});
	CHECK(t.nodes[3].children.empty());
}

TEST_CASE("HL S/T/I/P: an item above its pack is the same tree", "[edi_tree]") {
	Fixture f("HL", {{"1", "", {}}, {"2", "1", {}}, {"3", "2", {}}, {"4", "3", {}}});
	auto t = f.Build();
	REQUIRE(t.nodes.size() == 4);
	CHECK(t.diagnostics.empty());
	CHECK(ParentIds(f, t) == Strs {"", "1", "2", "3"});
	CHECK(Depths(t) == Ints {1, 2, 3, 4});
}

TEST_CASE("HL S/O/T/P/I and two shipments: more than one root", "[edi_tree]") {
	Fixture f("HL", {{"1", "", {}}, {"2", "1", {}}, {"3", "2", {}}, {"4", "3", {}}, {"5", "4", {}}, {"6", "", {}}});
	auto t = f.Build();
	REQUIRE(t.nodes.size() == 6);
	CHECK(t.diagnostics.empty());
	CHECK(Depths(t) == Ints {1, 2, 3, 4, 5, 1});
	CHECK(t.roots == Idx {0, 5});
}

TEST_CASE("The tree keeps the groups: the segments of a node stay with it", "[edi_tree]") {
	Fixture f("HL", {{"1", "", {"MEA"}}, {"2", "1", {"LIN", "SN1"}}});
	auto t = f.Build();
	REQUIRE(t.nodes.size() == 2);
	CHECK(t.nodes[0].group == f.groups[0]);
	CHECK(t.nodes[1].group == f.groups[1]);
	CHECK(t.nodes[1].group->segments.size() == 3);
}

TEST_CASE("A parent that never appears hangs the node from the root", "[edi_tree]") {
	Fixture f("HL", {{"1", "", {}}, {"2", "9", {}}, {"3", "2", {}}});
	auto t = f.Build();
	REQUIRE(t.nodes.size() == 3);
	CHECK(ParentIds(f, t) == Strs {"", "", "2"}); // 3 still finds 2
	CHECK(Depths(t) == Ints {1, 1, 2});
	CHECK(t.roots == Idx {0, 1});
	REQUIRE(t.diagnostics.size() == 1);
	CHECK(t.diagnostics[0].rule == "edi.structure.hl_parent");
	CHECK(t.diagnostics[0].kind == DiagKind::EdiStructure);
	CHECK(t.diagnostics[0].location.find("segment 1") != std::string::npos);
}

TEST_CASE("A parent that appears later is refused, and said to be later", "[edi_tree]") {
	Fixture f("HL", {{"1", "2", {}}, {"2", "", {}}, {"3", "1", {}}});
	auto t = f.Build();
	REQUIRE(t.nodes.size() == 3);
	CHECK(ParentIds(f, t) == Strs {"", "", "1"});
	CHECK(Depths(t) == Ints {1, 1, 2});
	REQUIRE(t.diagnostics.size() == 1);
	CHECK(t.diagnostics[0].rule == "edi.structure.hl_parent");
	CHECK(t.diagnostics[0].message.find("later") != std::string::npos);
}

TEST_CASE("A duplicate id hangs the second node from the root; the id stays with the first", "[edi_tree]") {
	Fixture f("HL", {{"1", "", {}}, {"2", "1", {}}, {"2", "1", {}}, {"3", "2", {}}});
	auto t = f.Build();
	REQUIRE(t.nodes.size() == 4);
	CHECK(t.nodes[2].parent == kPointerRoot);
	CHECK(t.nodes[2].depth == 1);
	CHECK(t.nodes[3].parent == 1); // the first "2"
	CHECK(t.nodes[3].depth == 3);
	CHECK(t.roots == Idx {0, 2});
	REQUIRE(t.diagnostics.size() == 1);
	CHECK(t.diagnostics[0].rule == "edi.structure.hl_parent");
	CHECK(t.diagnostics[0].location.find("segment 2") != std::string::npos);
}

TEST_CASE("A cycle is cut where the parent has not appeared yet", "[edi_tree]") {
	SECTION("two nodes pointing at each other") {
		Fixture f("HL", {{"1", "2", {}}, {"2", "1", {}}});
		auto t = f.Build();
		REQUIRE(t.nodes.size() == 2);
		CHECK(ParentIds(f, t) == Strs {"", "1"}); // 1 is refused (2 is later); 2 then hangs under 1
		CHECK(t.diagnostics.size() == 1);
	}
	SECTION("a node that is its own parent") {
		Fixture f("HL", {{"1", "1", {}}});
		auto t = f.Build();
		REQUIRE(t.nodes.size() == 1);
		CHECK(t.nodes[0].parent == kPointerRoot);
		REQUIRE(t.diagnostics.size() == 1);
		CHECK(t.diagnostics[0].rule == "edi.structure.hl_parent");
	}
	SECTION("a ring of three") {
		Fixture f("HL", {{"1", "3", {}}, {"2", "1", {}}, {"3", "2", {}}});
		auto t = f.Build();
		REQUIRE(t.nodes.size() == 3);
		CHECK(ParentIds(f, t) == Strs {"", "1", "2"});
		CHECK(Depths(t) == Ints {1, 2, 3});
		CHECK(t.diagnostics.size() == 1);
	}
}

TEST_CASE("Depth 99 is allowed, depth 100 is refused and hangs from the root", "[edi_tree]") {
	auto chain = [](int n) {
		std::vector<Node> nodes;
		for (int i = 1; i <= n; i++) {
			nodes.push_back({std::to_string(i), i == 1 ? "" : std::to_string(i - 1), {}});
		}
		return nodes;
	};
	SECTION("99 deep") {
		Fixture f("HL", chain(99));
		auto t = f.Build();
		REQUIRE(t.nodes.size() == 99);
		CHECK(t.diagnostics.empty());
		CHECK(t.nodes[98].depth == 99);
		CHECK(t.roots == Idx {0});
	}
	SECTION("100 deep, and a child of the refused node") {
		Fixture f("HL", chain(101));
		auto t = f.Build();
		REQUIRE(t.nodes.size() == 101);
		CHECK(t.nodes[98].depth == 99);
		CHECK(t.nodes[99].parent == kPointerRoot); // node 100 would be depth 100
		CHECK(t.nodes[99].depth == 1);
		CHECK(t.nodes[100].parent == 99); // its own child still finds it
		CHECK(t.nodes[100].depth == 2);
		REQUIRE(t.diagnostics.size() == 1);
		CHECK(t.diagnostics[0].rule == "edi.structure.hl_parent");
		CHECK(t.diagnostics[0].location.find("segment 99") != std::string::npos);
	}
	SECTION("a lower cap in the limits") {
		Fixture f("HL", chain(5));
		PointerLimits l;
		l.max_depth = 3;
		auto t = f.Build(l);
		CHECK(Depths(t) == Ints {1, 2, 3, 1, 2});
		CHECK(t.diagnostics.size() == 1);
	}
}

TEST_CASE("CPS: a CPS without PAC, a split CPS with several PACs and a child CPS", "[edi_tree]") {
	// CPS 1 has no PAC (structure only); CPS 2 under it has two PACs (a split CPS); CPS 3 is its child with one PAC; CPS 4
	// is a second child of CPS 1 without PAC.
	Fixture f("CPS", {{"1", "", {}}, {"2", "1", {"PAC", "PAC"}}, {"3", "2", {"PAC", "LIN"}}, {"4", "1", {}}});
	auto t = f.Build(Cps());
	REQUIRE(t.nodes.size() == 4);
	CHECK(t.diagnostics.empty());
	CHECK(ParentIds(f, t) == Strs {"", "1", "2", "1"});
	CHECK(Depths(t) == Ints {1, 2, 3, 2});
	CHECK(t.nodes[0].children == Idx {1, 3});
	CHECK(t.nodes[1].group->Segments(f.msg, "PAC").size() == 2); // the tree leaves the PACs in their CPS
	CHECK(t.nodes[2].group->Segments(f.msg, "PAC").size() == 1);
	CHECK(t.nodes[0].group->Segments(f.msg, "PAC").empty());
}

TEST_CASE("CPS: a bad parent says cps_parent, not hl_parent", "[edi_tree]") {
	Fixture f("CPS", {{"1", "", {}}, {"2", "7", {}}});
	auto t = f.Build(Cps());
	REQUIRE(t.nodes.size() == 2);
	CHECK(t.nodes[1].parent == kPointerRoot);
	REQUIRE(t.diagnostics.size() == 1);
	CHECK(t.diagnostics[0].rule == "edi.structure.cps_parent");
}

TEST_CASE("An empty id cannot be a parent; an empty parent is the root", "[edi_tree]") {
	Fixture f("HL", {{"", "", {}}, {"2", "", {}}});
	auto t = f.Build();
	REQUIRE(t.nodes.size() == 2);
	CHECK(t.roots == Idx {0, 1});
	CHECK(t.diagnostics.empty());
}

TEST_CASE("The node budget stops the tree and says so", "[edi_tree]") {
	std::vector<Node> nodes;
	for (int i = 1; i <= 20; i++) {
		nodes.push_back({std::to_string(i), i == 1 ? "" : "1", {}});
	}
	Fixture f("HL", nodes);
	PointerLimits l;
	l.max_nodes = 10;
	auto t = f.Build(l);
	CHECK(t.truncated);
	CHECK(t.nodes.size() == 10);
	REQUIRE_FALSE(t.diagnostics.empty());
	CHECK(t.diagnostics.back().kind == DiagKind::Limit);
	CHECK(t.diagnostics.back().rule == "limit.nodes");
}

TEST_CASE("Every node bad: the diagnostics stay capped", "[edi_tree]") {
	std::vector<Node> nodes;
	for (int i = 1; i <= 5000; i++) {
		nodes.push_back({std::to_string(i), "x" + std::to_string(i), {}});
	}
	Fixture f("HL", nodes);
	auto t = f.Build();
	CHECK(t.nodes.size() == 5000);
	CHECK(t.roots.size() == 5000);
	CHECK(t.diagnostics.size() <= kMaxEdiDiagnostics);
}

TEST_CASE("A broad shallow tree of 100 000 packs is built in linear time", "[edi_tree][timing]") {
	auto build = [](int packs, double &seconds) {
		std::vector<Node> nodes {{"1", "", {}}, {"2", "1", {}}};
		for (int i = 0; i < packs; i++) {
			nodes.push_back({std::to_string(3 + 2 * i), "2", {}});         // P under the order
			nodes.push_back({std::to_string(4 + 2 * i), std::to_string(3 + 2 * i), {}}); // I under the pack
		}
		Fixture f("HL", nodes);
		auto t0 = std::chrono::steady_clock::now();
		auto t = f.Build();
		seconds = edi_test::Seconds(t0);
		CHECK(t.diagnostics.empty());
		REQUIRE(t.nodes.size() == nodes.size());
		CHECK(t.nodes[1].children.size() == static_cast<size_t>(packs));
		CHECK(t.nodes.back().depth == 4);
		CHECK(t.roots.size() == 1);
	};
	double small = 0, big = 0;
	build(1000, small);
	build(100000, big);
	CHECK(big < edi_test::Budget(2.0));
}
