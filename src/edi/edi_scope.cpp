#include "edi_scope.hpp"

namespace edi {

namespace {

//! The longest EDIFACT qualifier has 3 characters, an X12 HL id 12. A longer value stands in the wrong place.
constexpr size_t kMaxQualifierChars = 35;

//! The first 35 characters. The byte bound holds for text that is not valid UTF-8.
std::string_view CutQualifier(std::string_view q) {
	size_t chars = 0;
	for (size_t i = 0; i < q.size(); i++) {
		bool lead = (static_cast<unsigned char>(q[i]) & 0xC0) != 0x80;
		if (lead && (++chars > kMaxQualifierChars || i + 4 > 4 * kMaxQualifierChars)) {
			return q.substr(0, i);
		}
	}
	return q;
}

//! The within path of one group. Its text is stored in the table only when a segment first refers to it.
struct Path {
	std::string text;
	uint32_t index = kNoWithin;
};

struct Walker {
	const EdiMessage &message;
	EdiScope &scope;
	uint32_t lines = 0;

	void Place(size_t segment, Path &path, uint32_t line, bool detail) {
		auto &at = scope.segments[segment];
		at.line = line;
		at.section = detail ? SegmentSection::Detail : SegmentSection::Header; // summary: set afterwards
		if (!path.text.empty()) {
			if (path.index == kNoWithin) {
				path.index = static_cast<uint32_t>(scope.within.size());
				scope.within.push_back(path.text);
			}
			at.within = path.index;
		}
	}

	//! Recursion follows the group tree, whose depth is bounded by the depth of the group tables (at most 4 levels),
	//! never by the input.
	void Children(const EdiGroup &group, Path &path, uint32_t line, bool detail) {
		for (auto &child : group.children) {
			auto &tag = child.spec->trigger;
			auto child_line = line;
			auto child_detail = detail;
			Path own;
			Path *child_path = &path; // the line group and UNS are not part of the path
			if (tag == "LIN" || tag == "IT1" || tag == "PO1") {
				child_line = ++lines;
				child_detail = true;
			} else if (tag != "UNS") {
				own.text = path.text.empty() ? tag : path.text + "/" + tag;
				auto qualifier = CutQualifier(message.Seg(child.trigger()).Get(0));
				if (!qualifier.empty()) {
					own.text += '+';
					own.text += qualifier;
				}
				child_path = &own;
				child_detail = child_detail || tag == "HL" || tag == "CPS";
			}
			// the segment that opens a group hangs from the group's parent
			Place(child.trigger(), path, child_line, child_detail);
			for (size_t i = 1; i < child.segments.size(); i++) {
				Place(child.segments[i], *child_path, child_line, child_detail);
			}
			Children(child, *child_path, child_line, child_detail);
		}
	}
};

} // namespace

const char *SegmentSectionName(SegmentSection section) {
	switch (section) {
	case SegmentSection::Header:
		return "header";
	case SegmentSection::Detail:
		return "detail";
	case SegmentSection::Summary:
		return "summary";
	case SegmentSection::None:
		break;
	}
	return "";
}

const EdiGroupSpec *SegmentGroups(const std::string &type, EdiSyntax syntax) {
	struct Table {
		EdiSyntax syntax;
		const char *type;
		const EdiGroupSpec &(*spec)();
	};
	static const Table tables[] = {
	    {EdiSyntax::Edifact, "INVOIC", InvoicGroups},  {EdiSyntax::Edifact, "ORDERS", OrdersGroups},
	    {EdiSyntax::Edifact, "DESADV", DesadvGroups},  {EdiSyntax::X12, "810", X12InvoiceGroups},
	    {EdiSyntax::X12, "856", X12ShipNoticeGroups},  {EdiSyntax::X12, "850", X12PurchaseOrderGroups},
	    {EdiSyntax::X12, "855", X12OrderAckGroups},    {EdiSyntax::X12, "830", X12ScheduleGroups},
	};
	for (auto &t : tables) {
		if (t.syntax == syntax && type == t.type) {
			return &t.spec();
		}
	}
	return nullptr;
}

EdiScope BuildScope(const EdiMessage &message, EdiSyntax syntax) {
	EdiScope scope;
	size_t count = message.SegmentCount();
	scope.segments.resize(count);
	auto spec = SegmentGroups(message.type, syntax);
	if (!spec) {
		return scope;
	}
	scope.grouped = true;
	auto tree = BuildGroups(message, *spec);
	Walker walker {message, scope};
	Path root;
	for (auto i : tree.segments) {
		walker.Place(i, root, 0, false);
	}
	walker.Children(tree, root, 0, false);

	// The summary: everything outside the detail groups from the first UNS, TDS, CTT or CNT on, and whatever follows
	// the last detail group. UNH/ST and UNT/SE are not in the tree.
	size_t first_summary = count, after_detail = 0;
	bool has_detail = false;
	for (size_t i = 0; i < count; i++) {
		auto tag = message.Seg(i).tag();
		if (first_summary == count && (tag == "UNS" || tag == "TDS" || tag == "CTT" || tag == "CNT")) {
			first_summary = i;
		}
		if (scope.segments[i].section == SegmentSection::Detail) {
			has_detail = true;
			after_detail = i + 1;
		}
	}
	for (size_t i = 0; i < count; i++) {
		auto &section = scope.segments[i].section;
		auto tag = message.Seg(i).tag();
		if (tag == "UNH" || tag == "ST") {
			section = SegmentSection::Header;
		} else if (tag == "UNT" || tag == "SE") {
			section = SegmentSection::Summary;
		} else if (section != SegmentSection::Detail && (i >= first_summary || (has_detail && i >= after_detail))) {
			section = SegmentSection::Summary;
		}
	}
	return scope;
}

} // namespace edi
