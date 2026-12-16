// Segment group tables and the tree builder (ADR 0006, decision 7).
#include "edi_groups.hpp"

#include <algorithm>
#include <unordered_map>

namespace edi {

std::vector<const EdiGroup *> EdiGroup::Children(const std::string &tag) const {
	std::vector<const EdiGroup *> out;
	for (auto &c : children) {
		if (c.spec->trigger == tag) {
			out.push_back(&c);
		}
	}
	return out;
}

std::vector<size_t> EdiGroup::Segments(const EdiMessage &message, const std::string &tag) const {
	std::vector<size_t> out;
	for (auto i : segments) {
		if (message.Seg(i).tag() == tag) {
			out.push_back(i);
		}
	}
	return out;
}

namespace {
bool Lists(const std::vector<std::string> &tags, std::string_view tag) {
	return std::find(tags.begin(), tags.end(), tag) != tags.end();
}

const EdiGroupSpec *ChildFor(const EdiGroupSpec &spec, std::string_view tag) {
	for (auto &c : spec.children) {
		if (c.trigger == tag) {
			return &c;
		}
	}
	return nullptr;
}
} // namespace

EdiGroup BuildGroups(const EdiMessage &message, const EdiGroupSpec &root, std::vector<size_t> *unplaced) {
	EdiGroup tree;
	tree.spec = &root;
	std::vector<EdiGroup *> open {&tree}; // innermost last
	for (size_t i = 0; i < message.SegmentCount(); i++) {
		auto tag = message.Seg(i).tag();
		if (tag == "UNH" || tag == "UNT" || tag == "ST" || tag == "SE") {
			continue;
		}
		bool placed = false;
		// innermost first: a member of an open group, or the trigger of a child of an open group. Either closes the
		// groups inside it: a QTY after a line's PRI group belongs to the line again.
		for (size_t depth = open.size(); depth-- > 0;) {
			auto *group = open[depth];
			if (Lists(group->spec->members, tag)) {
				open.resize(depth + 1);
				group->segments.push_back(i);
				placed = true;
				break;
			}
			if (auto *child = ChildFor(*group->spec, tag)) {
				open.resize(depth + 1);
				group->children.push_back(EdiGroup {});
				auto &g = group->children.back();
				g.spec = child;
				g.segments.push_back(i);
				open.push_back(&g);
				placed = true;
				break;
			}
		}
		if (!placed) {
			open.back()->segments.push_back(i);
			if (unplaced) {
				unplaced->push_back(i);
			}
		}
	}
	return tree;
}

PointerTree BuildPointerTree(const std::vector<const EdiGroup *> &groups,
                             const std::function<std::string(const EdiGroup &)> &id_of,
                             const std::function<std::string(const EdiGroup &)> &parent_of, const PointerLimits &limits) {
	PointerTree tree;
	size_t count = groups.size();
	if (count > limits.max_nodes) {
		count = static_cast<size_t>(limits.max_nodes);
		tree.truncated = true;
	}
	tree.nodes.resize(count);
	std::vector<std::string> ids(count);
	// the first node of every id: a duplicate does not take the id over, and a parent found here but not yet seen is
	// a later one
	std::unordered_map<std::string, size_t> first;
	first.reserve(count);
	for (size_t i = 0; i < count; i++) {
		ids[i] = id_of(*groups[i]);
		if (!ids[i].empty()) {
			first.emplace(ids[i], i);
		}
	}
	auto refuse = [&](size_t i, const std::string &why) {
		Diagnostic d;
		d.kind = DiagKind::EdiStructure;
		d.severity = Severity::Warning;
		d.rule = limits.rule;
		d.location = "segment " + std::to_string(groups[i]->trigger());
		d.message = why + "; the node hangs from the root";
		AddEdiDiagnostic(tree.diagnostics, std::move(d));
	};
	for (size_t i = 0; i < count; i++) {
		auto &node = tree.nodes[i];
		node.group = groups[i];
		auto parent_id = parent_of(*groups[i]);
		size_t parent = kPointerRoot;
		if (!ids[i].empty() && first[ids[i]] != i) {
			refuse(i, "the id '" + ids[i] + "' was used before");
		} else if (!parent_id.empty()) {
			auto found = first.find(parent_id);
			if (found == first.end()) {
				refuse(i, "its parent '" + parent_id + "' does not exist");
			} else if (found->second == i) {
				refuse(i, "it is its own parent '" + parent_id + "' (a cycle)");
			} else if (found->second > i) {
				refuse(i, "its parent '" + parent_id + "' comes later");
			} else if (tree.nodes[found->second].depth >= limits.max_depth) {
				refuse(i, "it would be deeper than " + std::to_string(limits.max_depth) + " levels");
			} else {
				parent = found->second;
			}
		}
		node.parent = parent;
		if (parent == kPointerRoot) {
			node.depth = 1;
			tree.roots.push_back(i);
		} else {
			node.depth = tree.nodes[parent].depth + 1;
			tree.nodes[parent].children.push_back(i);
		}
	}
	if (tree.truncated) {
		Diagnostic d;
		d.kind = DiagKind::Limit;
		d.severity = Severity::Error;
		d.rule = "limit.nodes";
		d.message = "more than " + std::to_string(limits.max_nodes) + " nodes in the tree; the rest are not read";
		AddEdiDiagnostic(tree.diagnostics, std::move(d));
	}
	return tree;
}

// ---- tables -------------------------------------------------------------------------------------------------------
// INVOIC: the groups the mapper reads, with the members that are stable from D93A to D20B and in EANCOM 2002. The
// summary section starts at UNS; its MOA, TAX and ALC groups are children of UNS so that they are not mistaken for the
// header's TAX or ALC groups.
const EdiGroupSpec &InvoicGroups() {
	static const EdiGroupSpec spec = [] {
		EdiGroupSpec moa {"MOA", "MOA", {"CUX", "DTM", "RFF"}, {}};
		EdiGroupSpec tax {"TAX", "TAX", {"MOA", "LOC"}, {}};
		EdiGroupSpec rff {"RFF", "RFF", {"DTM"}, {}};
		EdiGroupSpec alc {"ALC", "ALC", {"ALI", "DTM", "FTX"},
		                  {{"QTY", "QTY", {"RNG"}, {}},
		                   {"PCD", "PCD", {"RNG"}, {}},
		                   {"MOA", "MOA", {"RNG", "CUX", "DTM"}, {}},
		                   {"RTE", "RTE", {"RNG"}, {}},
		                   {"TAX", "TAX", {"MOA"}, {}},
		                   rff}};
		EdiGroupSpec nad {"NAD", "NAD", {"LOC", "FII"},
		                  {{"RFF", "RFF", {"DTM"}, {}},
		                   {"DOC", "DOC", {"DTM"}, {}},
		                   {"CTA", "CTA", {"COM"}, {}}}};
		EdiGroupSpec lin {"LIN", "LIN",
		                  {"PIA", "IMD", "MEA", "QTY", "PCD", "ALI", "DTM", "GIN", "GIR", "QVR", "EQD", "FTX", "DLM"},
		                  {moa,
		                   {"PAT", "PAT", {"DTM", "PCD", "MOA"}, {}},
		                   {"PRI", "PRI", {"CUX", "APR", "RNG", "DTM"}, {}},
		                   rff,
		                   {"PAC", "PAC", {"MEA", "EQD", "PCI"}, {}},
		                   {"LOC", "LOC", {"QTY", "DTM"}, {}},
		                   tax,
		                   nad,
		                   alc,
		                   {"TDT", "TDT", {"LOC"}, {}},
		                   {"TOD", "TOD", {"LOC"}, {}},
		                   {"RCS", "RCS", {"RFF", "DTM", "FTX"}, {}}}};
		EdiGroupSpec uns {"UNS", "UNS", {"CNT"}, {moa, tax, alc}};
		EdiGroupSpec root {"INVOIC", "",
		                   {"BGM", "DTM", "PAI", "ALI", "IMD", "FTX", "LOC", "GIS", "DGS", "CNT"},
		                   {rff,
		                    nad,
		                    tax,
		                    {"CUX", "CUX", {"DTM"}, {}},
		                    {"PAT", "PAT", {"DTM", "PCD", "MOA", "PAI", "FII"}, {}},
		                    {"TDT", "TDT", {"LOC"}, {}},
		                    {"TOD", "TOD", {"LOC"}, {}},
		                    {"PAC", "PAC", {"MEA", "PCI"}, {}},
		                    alc,
		                    {"RCS", "RCS", {"RFF", "DTM", "FTX"}, {}},
		                    {"MOA", "MOA", {}, {}},
		                    lin,
		                    uns}};
		return root;
	}();
	return spec;
}

// X12 810: the heading (BIG ... ITD, DTM), the detail loop IT1 with its PID and SAC loops, and the summary from TDS.
// SAC and TXI after TDS belong to the summary: TDS closes the IT1 loop because the root lists it.
const EdiGroupSpec &X12InvoiceGroups() {
	static const EdiGroupSpec spec = [] {
		EdiGroupSpec n1 {"N1", "N1", {"N2", "N3", "N4", "REF", "PER", "DMG"}, {}};
		EdiGroupSpec it1 {"IT1", "IT1",
		                  {"CRC", "QTY", "CUR", "IT3", "TXI", "CTP", "PAM", "MEA", "PWK", "PKG", "PO4", "ITD", "REF",
		                   "YNQ", "PER", "IT8", "DTM", "CAD", "L7", "SR"},
		                  {{"PID", "PID", {"MEA"}, {}},
		                   {"SAC", "SAC", {"TXI"}, {}},
		                   {"SLN", "SLN", {"DTM", "REF", "PID", "SAC", "TC2", "TXI"}, {}},
		                   n1}};
		EdiGroupSpec root {"810", "",
		                   {"BIG", "NTE", "CUR", "REF", "YNQ", "PER", "ITD", "DTM", "FOB", "PID", "MEA", "PWK", "PKG",
		                    "L7", "BAL", "INC", "PAM", "TDS", "TXI", "CAD", "AMT", "SAC", "ISS", "CTT"},
		                   {n1, {"LM", "LM", {"LQ"}, {}}, {"N9", "N9", {"MSG"}, {}}, it1}};
		return root;
	}();
	return spec;
}

// DESADV: the header groups (RFF, NAD, TDT), then CPS with its PAC (packaging, marks and weights below it) and LIN
// (the article with its RFF, QVR and GIN) groups. LIN also stands at the root for messages without CPS. PCI and GIN
// are members of PAC and of LIN, whichever comes first owns them.
const EdiGroupSpec &DesadvGroups() {
	static const EdiGroupSpec spec = [] {
		EdiGroupSpec rff {"RFF", "RFF", {"DTM"}, {}};
		EdiGroupSpec nad {"NAD", "NAD", {"LOC", "FII"},
		                  {{"RFF", "RFF", {"DTM"}, {}}, {"DOC", "DOC", {"DTM"}, {}}, {"CTA", "CTA", {"COM"}, {}}}};
		EdiGroupSpec lin {"LIN", "LIN",
		                  {"PIA", "IMD", "MEA", "QTY", "ALI", "GIN", "GIR", "DLM", "DTM", "FTX", "QVR", "PCI", "DGS"},
		                  {rff, {"LOC", "LOC", {"QTY", "DTM"}, {}}, nad}};
		EdiGroupSpec pac {"PAC", "PAC", {"MEA", "QTY", "DTM", "PCI", "RFF", "GIN"}, {}};
		EdiGroupSpec cps {"CPS", "CPS", {"FTX"}, {pac, lin}};
		EdiGroupSpec root {"DESADV", "",
		                   {"BGM", "DTM", "ALI", "MEA", "FTX", "CNT", "UNS", "LOC"},
		                   {rff, nad, {"TDT", "TDT", {"LOC", "DTM", "RFF"}, {}}, {"TOD", "TOD", {"LOC"}, {}}, cps, lin}};
		return root;
	}();
	return spec;
}

// X12 856: BSN and the header DTM at the root; every HL (shipment, order, tare, pack, item) is one group with the
// segments up to the next HL, and its N1 loops. CTT closes the last HL because the root lists it.
const EdiGroupSpec &X12ShipNoticeGroups() {
	static const EdiGroupSpec spec = [] {
		EdiGroupSpec n1 {"N1", "N1", {"N2", "N3", "N4", "REF", "PER", "FOB", "DMG"}, {}};
		EdiGroupSpec hl {"HL", "HL",
		                 {"LIN", "SN1", "SLN", "PRF", "PO4", "PID", "MEA", "PWK", "PKG", "TD1", "TD3", "TD4", "TD5", "REF",
		                  "DTM", "FOB", "CLD", "SDQ", "MAN", "TMD", "ITA", "PAL", "LDT"},
		                 {n1}};
		EdiGroupSpec root {"856", "", {"BSN", "DTM", "CTT"}, {hl}};
		return root;
	}();
	return spec;
}

// ORDERS: the header groups (RFF, NAD, CUX, TOD, ALC), LIN with its PRI, RFF, MOA groups, and UNS with the summary MOAs.
const EdiGroupSpec &OrdersGroups() {
	static const EdiGroupSpec spec = [] {
		EdiGroupSpec rff {"RFF", "RFF", {"DTM"}, {}};
		EdiGroupSpec nad {"NAD", "NAD", {"LOC", "FII"},
		                  {{"RFF", "RFF", {"DTM"}, {}}, {"DOC", "DOC", {"DTM"}, {}}, {"CTA", "CTA", {"COM"}, {}}}};
		EdiGroupSpec moa {"MOA", "MOA", {"CUX", "DTM", "RFF"}, {}};
		EdiGroupSpec alc {"ALC", "ALC", {"ALI", "DTM", "FTX"},
		                  {{"QTY", "QTY", {"RNG"}, {}}, {"PCD", "PCD", {"RNG"}, {}}, {"MOA", "MOA", {"RNG", "CUX", "DTM"}, {}},
		                   {"RTE", "RTE", {"RNG"}, {}}, {"TAX", "TAX", {"MOA"}, {}}}};
		EdiGroupSpec lin {"LIN", "LIN",
		                  {"PIA", "IMD", "MEA", "QTY", "PCD", "ALI", "DTM", "GIN", "GIR", "QVR", "DOC", "FTX", "DGS"},
		                  {moa,
		                   {"PAT", "PAT", {"DTM", "PCD", "MOA"}, {}},
		                   {"PRI", "PRI", {"CUX", "APR", "RNG", "DTM"}, {}},
		                   rff,
		                   {"PAC", "PAC", {"MEA", "QTY", "DTM", "PCI"}, {}},
		                   {"LOC", "LOC", {"QTY", "DTM"}, {}},
		                   {"TAX", "TAX", {"MOA", "LOC"}, {}},
		                   nad,
		                   alc,
		                   {"TDT", "TDT", {"LOC"}, {}},
		                   {"TOD", "TOD", {"LOC"}, {}}}};
		EdiGroupSpec uns {"UNS", "UNS", {"CNT"}, {moa}};
		EdiGroupSpec root {"ORDERS", "",
		                   {"BGM", "DTM", "PAI", "ALI", "IMD", "FTX", "CNT"},
		                   {rff,
		                    nad,
		                    {"CUX", "CUX", {"DTM"}, {}},
		                    {"PAT", "PAT", {"DTM", "PCD", "MOA"}, {}},
		                    {"TOD", "TOD", {"LOC"}, {}},
		                    {"TDT", "TDT", {"LOC"}, {}},
		                    alc,
		                    lin,
		                    uns}};
		return root;
	}();
	return spec;
}

// X12 850: BEG and the header segments at the root, N1 loops, then the PO1 loop with its PID, SCH, PO4 and N1 children.
const EdiGroupSpec &X12PurchaseOrderGroups() {
	static const EdiGroupSpec spec = [] {
		EdiGroupSpec n1 {"N1", "N1", {"N2", "N3", "N4", "REF", "PER", "FOB", "DMG"}, {}};
		EdiGroupSpec po1 {"PO1", "PO1",
		                  {"LIN", "CTP", "PO3", "PO4", "PID", "MEA", "PWK", "PKG", "SCH", "DTM", "REF", "TD1", "TD5", "IT8",
		                   "TAX", "TXI", "SLN", "SAC", "TC2", "NTE"},
		                  {n1}};
		EdiGroupSpec root {"850", "",
		                   {"BEG", "CUR", "REF", "PER", "TAX", "FOB", "CTP", "PAM", "CSH", "SAC", "ITD", "DIS", "INC", "DTM",
		                    "LDT", "SI", "PID", "MEA", "PWK", "PKG", "TD1", "TD5", "TD3", "TD4", "TC2", "AMT", "CTT", "NTE"},
		                   {n1, po1}};
		return root;
	}();
	return spec;
}

// X12 855: BAK at the root, the PO1 loop with its ACK segments (every ACK is a member, in order), N1 loops.
const EdiGroupSpec &X12OrderAckGroups() {
	static const EdiGroupSpec spec = [] {
		EdiGroupSpec n1 {"N1", "N1", {"N2", "N3", "N4", "REF", "PER", "FOB", "DMG"}, {}};
		EdiGroupSpec po1 {"PO1", "PO1",
		                  {"LIN", "CTP", "PO3", "PO4", "PID", "MEA", "PWK", "PKG", "SCH", "DTM", "REF", "TD1", "TD5", "ACK",
		                   "IT8", "TAX", "TXI", "SAC", "TC2", "NTE"},
		                  {n1}};
		EdiGroupSpec root {"855", "",
		                   {"BAK", "CUR", "REF", "PER", "TAX", "FOB", "CTP", "PAM", "CSH", "SAC", "ITD", "DIS", "INC", "DTM",
		                    "LDT", "SI", "PID", "MEA", "PWK", "PKG", "TD1", "TD5", "TD3", "TD4", "TC2", "AMT", "CTT", "NTE"},
		                   {n1, po1}};
		return root;
	}();
	return spec;
}

// X12 830: BFR and the header N1 loops at the root, then one LIN loop per item with its N1, FST (with SDQ) and SHP
// children. UIT, PID, PO4, ATH and SDP belong to the LIN. CTT closes the last loop because the root lists it.
const EdiGroupSpec &X12ScheduleGroups() {
	static const EdiGroupSpec spec = [] {
		EdiGroupSpec n1 {"N1", "N1", {"N2", "N3", "N4", "REF", "PER", "FOB", "DMG"}, {}};
		EdiGroupSpec lin {"LIN", "LIN",
		                  {"UIT", "PID", "PO4", "ATH", "SDP", "TD5", "REF", "PRS", "PER", "MEA", "CUR", "QTY", "DTM", "LDT"},
		                  {n1, {"FST", "FST", {"SDQ", "DTM", "JIT", "QTY"}, {}}, {"SHP", "SHP", {"REF", "DTM"}, {}}}};
		EdiGroupSpec root {"830", "", {"BFR", "DTM", "REF", "NTE", "PER", "CTT"}, {n1, lin}};
		return root;
	}();
	return spec;
}

} // namespace edi
