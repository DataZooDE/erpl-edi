// Segment group tables and the tree builder (ADR 0006, decision 7).
#include "edi_groups.hpp"

#include <algorithm>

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

PointerTree BuildPointerTree(const std::vector<const EdiGroup *> &, const std::function<std::string(const EdiGroup &)> &,
                             const std::function<std::string(const EdiGroup &)> &, const PointerLimits &) {
	return PointerTree();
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

} // namespace edi
