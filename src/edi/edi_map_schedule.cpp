// X12 830 mapper (ADR 0008). Red stub: the tests come first.
#include "edi_map_schedule.hpp"

namespace edi {

DeliverySchedule MapX12Schedule830(const EdiInterchange &, const EdiMessage &, std::vector<Diagnostic> &) {
	return DeliverySchedule();
}

} // namespace edi
