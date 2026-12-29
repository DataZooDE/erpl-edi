#pragma once

// Where a segment stands in its message (ADR 0012): the section, the line and the groups around it. The placing rule is
// the one the mappers use (BuildGroups, edi_groups.hpp). The group tables are complete (edi_scope_tables.cpp); the mappers of
// INVOIC, ORDERS, DESADV, 810, 850, 855, 856 and 830 read the same ones; no mapper keeps its own table.

#include "edi_groups.hpp"
#include "edi_segments.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace edi {

//! None: the message type has no group table.
enum class SegmentSection : uint8_t { None, Header, Detail, Summary };
//! "header", "detail", "summary"; "" for None.
const char *SegmentSectionName(SegmentSection section);

constexpr uint32_t kNoWithin = UINT32_MAX;

struct SegmentScope {
	SegmentSection section = SegmentSection::None;
	uint32_t line = 0;           // 1-based number of the LIN / IT1 / PO1 group of the message; 0: in none
	uint32_t within = kNoWithin; // index into EdiScope::within
};

struct EdiScope {
	bool grouped = false;               // the message type has a group table
	std::vector<SegmentScope> segments; // one per segment of the message, in file order
	//! "NAD+SU/CTA+IC", or "?" for a segment the table does not place. One text per group, shared by its segments: a
	//! repeated copy per segment would let one long qualifier multiply by the number of segments below it.
	std::vector<std::string> within;

	//! The within text of segment `i`; "" if it is in no group.
	std::string_view Within(size_t i) const {
		auto at = segments[i].within;
		return at == kNoWithin ? std::string_view() : std::string_view(within[at]);
	}
};

//! The complete group table for a message type and syntax; nullptr if there is none.
const EdiGroupSpec *SegmentGroups(const std::string &type, EdiSyntax syntax);

//! Linear in the segments of the message.
EdiScope BuildScope(const EdiMessage &message, EdiSyntax syntax);

//! What ParseOptions::include_segments keeps of one message.
struct EdiSegments {
	EdiMessage message;
	EdiScope scope;
};

} // namespace edi
