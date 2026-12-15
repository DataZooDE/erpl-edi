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

void CheckEdiStructure(const EdiMessage &m, std::vector<Diagnostic> &into) {
	static const std::pair<const char *, const char *> line_tags[] = {
	    {"810", "IT1"}, {"850", "PO1"}, {"855", "PO1"}, {"856", "HL"}, {"830", "LIN"}};
	const char *line_tag = nullptr;
	for (auto &t : line_tags) {
		if (m.type == t.first) {
			line_tag = t.second;
		}
	}
	if (line_tag == nullptr) {
		return;
	}
	size_t lines = 0;
	for (size_t i = 0; i < m.SegmentCount(); i++) {
		lines += m.Seg(i).tag() == line_tag ? 1 : 0;
	}
	for (size_t i = 0; i < m.SegmentCount(); i++) {
		auto s = m.Seg(i);
		if (s.tag() != "CTT") {
			continue;
		}
		auto text = s.Get(0);
		size_t stated = 0;
		bool digits = !text.empty() && text.size() <= 9;
		for (char c : text) {
			digits = digits && c >= '0' && c <= '9';
			stated = digits ? stated * 10 + static_cast<size_t>(c - '0') : stated;
		}
		if (!digits || stated != lines) {
			Diagnostic d;
			d.kind = DiagKind::EdiStructure;
			d.severity = Severity::Warning;
			d.rule = "edi.structure.line_count";
			d.location = "segment " + std::to_string(i) + " CTT";
			d.message = "CTT01 says '" + std::string(text) + "' lines, the transaction set has " + std::to_string(lines) +
			            " " + line_tag + " segments";
			AddEdiDiagnostic(into, std::move(d));
		}
	}
}

} // namespace edi
