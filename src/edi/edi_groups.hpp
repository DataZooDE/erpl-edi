#pragma once

// Segment groups (ADR 0006, decision 7). An EDI message nests its segments in groups that start with a trigger segment
// (EDIFACT SG2 = NAD with its RFF, CTA, COM; X12 loop N1). The nesting is the same from D93A to D20B for the triggers
// we use, so one declarative table per message type serves every directory. The mapper and the edi-structure rules
// read the same tree, so they cannot disagree about which RFF belongs to which NAD.

#include "edi_segments.hpp"

#include <string>
#include <vector>

namespace edi {

struct EdiGroupSpec {
	std::string name;                 // "SG2 NAD", or the message for the root
	std::string trigger;              // the tag that opens the group; "" for the root
	std::vector<std::string> members; // tags that may follow the trigger inside the group
	std::vector<EdiGroupSpec> children;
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

//! The tables: EDIFACT INVOIC (D93A..D20B, EANCOM) and X12 810 (003010..008010).
const EdiGroupSpec &InvoicGroups();
const EdiGroupSpec &X12InvoiceGroups();

//! Structure checks on a message, independent of mapping (so validate_document sees them too): X12 CTT01 against the
//! number of line segments of the transaction set (810 IT1, 850/855 PO1, 856 HL, 830 LIN), as
//! edi.structure.line_count. The first of the ADR 0006 edi-structure rules; segment order follows in E1b.
void CheckEdiStructure(const EdiMessage &message, std::vector<Diagnostic> &into);

} // namespace edi
