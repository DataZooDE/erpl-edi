#include "edi_xsd.hpp"

namespace edi {
namespace xsd {

std::vector<Violation> Validate(const XmlDocument &doc, const Schema &schema, ParseContext &ctx,
                                const ValidateOptions &opts) {
	return {};
}

} // namespace xsd
} // namespace edi
