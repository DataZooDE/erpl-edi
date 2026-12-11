#pragma once

// Ordered, namespace-aware XML tree (CONTRACTS.md §3): the authoritative form of an
// XML document. Element order, attributes and text are kept (the XML infoset);
// the grouped `raw` VARIANT is a view built from it (edi_raw.hpp).
//
// Parsing: pugixml with DOCTYPE rejected outright (no DTD, no entities beyond the
// five predefined ones, no external fetches), charged against the ParseContext.

#include "edi_core.hpp"

#include <string>
#include <vector>

namespace edi {

// Namespace URIs used across the mappings.
namespace ns {
extern const char *const CII_RSM;  // urn:un:unece:uncefact:data:standard:CrossIndustryInvoice:100
extern const char *const CII_RAM;  // ...:ReusableAggregateBusinessInformationEntity:100
extern const char *const CII_UDT;  // ...:UnqualifiedDataType:100
extern const char *const CII_QDT;  // ...:QualifiedDataType:100
extern const char *const UBL_INVOICE;
extern const char *const UBL_CREDITNOTE;
extern const char *const UBL_CAC;
extern const char *const UBL_CBC;
extern const char *const UBL_EXT;
} // namespace ns

struct XmlAttr {
	std::string ns;    // resolved URI ("" for unprefixed attributes)
	std::string name;  // local name
	std::string value;
};

struct XmlNode {
	std::string ns;    // resolved namespace URI
	std::string name;  // local name
	std::vector<XmlAttr> attrs;
	std::string text;  // concatenated character data directly under this element (trimmed of
	                   // whitespace-only runs between child elements)
	std::vector<XmlNode> children;

	//! First child element with this namespace URI and local name, or nullptr.
	const XmlNode *child(const char *ns_uri, const char *local) const;
	//! All child elements with this namespace URI and local name, in document order.
	std::vector<const XmlNode *> children_named(const char *ns_uri, const char *local) const;
	//! Attribute value by local name (unprefixed or any namespace), or nullptr.
	const std::string *attr(const char *local) const;
	//! Follow a path of (ns, local) steps; nullptr if any step is missing.
	const XmlNode *path(std::initializer_list<std::pair<const char *, const char *>> steps) const;
};

struct XmlDocument {
	XmlNode root;
};

//! Parse an XML document. Throws EdiError (Parse for malformed XML or a DOCTYPE,
//! Limit for size/depth/node limits).
XmlDocument ParseXml(ByteView bytes, ParseContext &ctx);

//! Fixed canonical prefix for a namespace URI ("rsm", "ram", "udt", "qdt", "cac",
//! "cbc", "ext", "ubl", ...); "" if the URI is not one we know.
const char *CanonicalPrefix(const std::string &ns_uri);

} // namespace edi
