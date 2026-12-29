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

//! What one place says, in file order. A place is the line itself or one of its packages (PCI); an 856 item is one place.
using InstancePlace = std::vector<InstanceToken>;

//! The instances of a line, from what the line itself and its labels say. `used` gets the segments with a value in them.
std::vector<ItemInstance> LineInstances(const InstancePlace &line, const std::vector<InstancePlace> &labels,
                                        std::vector<size_t> &used);

} // namespace edi
