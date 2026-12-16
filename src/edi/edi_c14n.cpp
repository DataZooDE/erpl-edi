#include "edi_c14n.hpp"

namespace edi {

std::unique_ptr<C14nDocument> C14nDocument::Parse(ByteView, const C14nLimits &, const ParseContext *) {
	throw C14nError(C14nError::Kind::Malformed, "not implemented");
}
const std::string &C14nDocument::NsOf(pugi::xml_node) const {
	static const std::string e;
	return e;
}
std::string C14nDocument::AttrNs(pugi::xml_node, pugi::xml_attribute) const { return std::string(); }
const char *C14nDocument::Local(const char *q) { return q; }
std::string C14nDocument::Prefix(const char *) { return std::string(); }
std::string C14nDocument::LookupNs(pugi::xml_node, const std::string &) const { return std::string(); }
std::string CanonicalDocument(const C14nDocument &, C14nMethod, bool, pugi::xml_node, C14nBudget &) { return std::string(); }
std::string CanonicalSubtree(const C14nDocument &, pugi::xml_node, C14nMethod, bool, C14nBudget &) { return std::string(); }

} // namespace edi
