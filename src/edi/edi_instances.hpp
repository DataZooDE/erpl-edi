// The instances (lot, serial, dates) of a despatched line: the one rule for DESADV and 856 (ADR 0012). No lot and no
// serial is ever dropped, and a pair is made only where the message makes it clear.
#pragma once

#include "edi_model_classes.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace edi {

//! One lot, serial or date as the message has it.
struct InstanceToken {
	enum Kind { LOT, SERIAL, EXPIRY, BEST_BEFORE };
	Kind kind;
	std::string value;
	size_t segment;
};

//! What one place says, in file order. A place is the line (or 856 item) itself or one of its labels (PCI, CLD).
using InstancePlace = std::vector<InstanceToken>;

//! The instances of a line, from what the line itself and its labels say. `used` gets the segments with a value in them,
//! `undated` those of the serials without a date because they stand next to several lots and those do not all have the same one.
std::vector<ItemInstance> LineInstances(const InstancePlace &line, const std::vector<InstancePlace> &labels,
                                        std::vector<size_t> &used, std::vector<size_t> &undated);

} // namespace edi
