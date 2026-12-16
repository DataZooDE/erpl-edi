#pragma once

// X12 830 planning schedule / forecast onto DeliverySchedule (ADR 0008, decisions 13 to 15). Schedules are kept as
// written: periods, commitment, basis and cumulative quantities are never differenced or spread over weeks.

#include "edi_core.hpp"
#include "edi_model_classes.hpp"
#include "edi_segments.hpp"

#include <vector>

namespace edi {

DeliverySchedule MapX12Schedule830(const EdiInterchange &interchange, const EdiMessage &message,
                                   std::vector<Diagnostic> &warnings);

} // namespace edi
