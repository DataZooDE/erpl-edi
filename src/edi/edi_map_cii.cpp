// STUB (red phase): the CII mapping is implemented in the next commit.
#include "edi_map.hpp"

#include <stdexcept>

namespace edi {
Invoice MapCiiInvoice(const XmlDocument &, std::vector<Diagnostic> &) {
	throw std::logic_error("MapCiiInvoice: not implemented");
}
} // namespace edi
