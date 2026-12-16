// KSeF FA(3) -> canonical invoice (ADR 0009). Not implemented yet.

#include "edi_map.hpp"

namespace edi {

Invoice MapKsefInvoice(const XmlDocument &doc, std::vector<Diagnostic> &warnings, const ParseContext *cancel) {
	return Invoice();
}

} // namespace edi
