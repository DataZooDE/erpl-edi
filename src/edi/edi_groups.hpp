#pragma once

// Segment groups (ADR 0006, decision 7). An EDI message nests its segments in groups that start with a trigger segment
// (EDIFACT SG2 = NAD with its RFF, CTA, COM; X12 loop N1). The nesting is the same from D93A to D20B for the triggers
// we use, so one declarative table per message type serves every directory. The mapper and the edi-structure rules
// read the same tree, so they cannot disagree about which RFF belongs to which NAD.

#include "edi_segments.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace edi {

struct EdiGroupSpec {
	std::string name;                 // "SG2 NAD", or the message for the root
	std::string trigger;              // the tag that opens the group; "" for the root
	std::vector<std::string> members; // tags that may follow the trigger inside the group
	std::vector<EdiGroupSpec> children;
	//! Root only: tags that stand before the lines. In a line or a summary that does not know them (after LIN, PO1, IT1,
	//! CPS or UNS) they are out of place: unplaced, and what follows is still the line's or the summary's.
	std::vector<std::string> before_lines {};
};

struct EdiGroup {
	const EdiGroupSpec *spec = nullptr;
	std::vector<size_t> segments; // indices into the message, in order; the trigger first (none for the root)
	std::vector<EdiGroup> children;

	//! The trigger segment's index (the first segment); only for groups other than the root.
	size_t trigger() const { return segments.front(); }
	//! Child groups opened by `tag`, in order.
	std::vector<const EdiGroup *> Children(const std::string &tag) const;
	//! Segments of this group (not of its children) with this tag, in order.
	std::vector<size_t> Segments(const EdiMessage &message, const std::string &tag) const;
};

//! Builds the group tree of a message. A segment is placed in the innermost open group that lists it as a member, or
//! opens a child group of the innermost open group (or an ancestor) that it triggers. Segments that fit nowhere are
//! placed in the group open at that point and listed in `unplaced` (the edi-structure rules report them). The service
//! segments UNH/UNT and ST/SE are skipped.
EdiGroup BuildGroups(const EdiMessage &message, const EdiGroupSpec &root, std::vector<size_t> *unplaced = nullptr);

// ---- pointer trees: X12 HL (HL01/HL02) and EDIFACT CPS (7164/7166) (ADR 0008, decision 10) -----------------------------

//! Where a node without a usable parent hangs.
constexpr size_t kPointerRoot = static_cast<size_t>(-1);

struct PointerLimits {
	uint32_t max_depth = 99;            // the outermost node is depth 1; a node at max_depth + 1 is refused
	uint64_t max_nodes = 5'000'000;     // ADR 0006, decision 2 (Limits::max_nodes)
	const char *rule = "edi.structure.hl_parent"; // "edi.structure.cps_parent" for CPS
};

struct PointerNode {
	const EdiGroup *group = nullptr;
	size_t parent = kPointerRoot; // index into PointerTree::nodes
	uint32_t depth = 1;
	std::vector<size_t> children; // indices, in input order
};

struct PointerTree {
	std::vector<PointerNode> nodes; // one per input group, in input order (fewer if `truncated`)
	std::vector<size_t> roots;      // nodes without a parent, in input order
	std::vector<Diagnostic> diagnostics; // capped like every diagnostic list; one per refused link
	bool truncated = false;         // the node budget stopped the tree
};

//! Links the groups that BuildGroups left as siblings (every HL, every CPS) into the tree their ids say. `id_of` and
//! `parent_of` read the node's own id and its parent's id ("" for none). The parent must already have appeared: an
//! unknown or later parent, a duplicate id, a node that is its own ancestor, or a depth over `limits.max_depth` gives
//! a diagnostic (`limits.rule`) and the node hangs from the root. Never throws on bad input; one pass, no recursion.
PointerTree BuildPointerTree(const std::vector<const EdiGroup *> &groups,
                             const std::function<std::string(const EdiGroup &)> &id_of,
                             const std::function<std::string(const EdiGroup &)> &parent_of,
                             const PointerLimits &limits = PointerLimits());

//! The tables. Those of INVOIC, ORDERS, DESADV, 850, 855 and 856 are the complete ones of the `segments` column (edi_scope_tables.cpp).
//! EDIFACT INVOIC (D93A..D20B, EANCOM) and X12 810 (003010..008010).
const EdiGroupSpec &InvoicGroups();
const EdiGroupSpec &X12InvoiceGroups();
//! ADR 0008: EDIFACT DESADV (D.01B..D.20B, EANCOM) with its CPS / PAC / LIN nesting, and X12 856 with its HL loops.
//! BuildGroups leaves every CPS and every HL as a sibling; BuildPointerTree links them by id.
const EdiGroupSpec &DesadvGroups();
const EdiGroupSpec &X12ShipNoticeGroups();
//! ADR 0008: EDIFACT ORDERS, X12 850, 855 (PO1 loop with its ACK segments) and 830 (LIN loop with FST, SDQ, SHP).
const EdiGroupSpec &OrdersGroups();
const EdiGroupSpec &X12PurchaseOrderGroups();
const EdiGroupSpec &X12OrderAckGroups();
const EdiGroupSpec &X12ScheduleGroups();

} // namespace edi
