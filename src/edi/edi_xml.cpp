#include "edi_xml.hpp"

#include <pugixml.hpp>

#include <cstring>
#include <memory>
#include <map>

namespace edi {

namespace ns {
const char *const CII_RSM = "urn:un:unece:uncefact:data:standard:CrossIndustryInvoice:100";
const char *const CII_RAM = "urn:un:unece:uncefact:data:standard:ReusableAggregateBusinessInformationEntity:100";
const char *const CII_UDT = "urn:un:unece:uncefact:data:standard:UnqualifiedDataType:100";
const char *const CII_QDT = "urn:un:unece:uncefact:data:standard:QualifiedDataType:100";
const char *const UBL_INVOICE = "urn:oasis:names:specification:ubl:schema:xsd:Invoice-2";
const char *const UBL_CREDITNOTE = "urn:oasis:names:specification:ubl:schema:xsd:CreditNote-2";
const char *const UBL_CAC = "urn:oasis:names:specification:ubl:schema:xsd:CommonAggregateComponents-2";
const char *const UBL_CBC = "urn:oasis:names:specification:ubl:schema:xsd:CommonBasicComponents-2";
const char *const UBL_EXT = "urn:oasis:names:specification:ubl:schema:xsd:CommonExtensionComponents-2";
} // namespace ns

const char *CanonicalPrefix(const std::string &uri) {
	static const std::map<std::string, const char *> prefixes = {
	    {ns::CII_RSM, "rsm"},
	    {ns::CII_RAM, "ram"},
	    {ns::CII_UDT, "udt"},
	    {ns::CII_QDT, "qdt"},
	    {ns::UBL_INVOICE, "ubl"},
	    {ns::UBL_CREDITNOTE, "ubl"},
	    {ns::UBL_CAC, "cac"},
	    {ns::UBL_CBC, "cbc"},
	    {ns::UBL_EXT, "ext"},
	    {"urn:oasis:names:specification:ubl:schema:xsd:Order-2", "ubl"},
	    {"urn:oasis:names:specification:ubl:schema:xsd:OrderResponse-2", "ubl"},
	    {"urn:oasis:names:specification:ubl:schema:xsd:OrderChange-2", "ubl"},
	    {"urn:oasis:names:specification:ubl:schema:xsd:OrderCancellation-2", "ubl"},
	    {"urn:oasis:names:specification:ubl:schema:xsd:DespatchAdvice-2", "ubl"},
	    {"urn:oasis:names:specification:ubl:schema:xsd:ReceiptAdvice-2", "ubl"},
	    {"urn:oasis:names:specification:ubl:schema:xsd:ApplicationResponse-2", "ubl"},
	    {"urn:un:unece:uncefact:data:standard:CrossIndustryOrder:100", "rsm"},
	    {"http://crd.gov.pl/wzor/2025/06/25/13775/", "tns"},
	    {"http://crd.gov.pl/wzor/2023/06/29/12648/", "tns"},
	    {"http://crd.gov.pl/xml/schematy/dziedzinowe/mf/2022/01/05/eD/DefinicjeTypy/", "etd"},
	    {"http://www.w3.org/2000/09/xmldsig#", "ds"},
	    {"http://www.w3.org/XML/1998/namespace", "xml"},
	};
	auto it = prefixes.find(uri);
	return it == prefixes.end() ? "" : it->second;
}

const XmlNode *XmlNode::child(const char *ns_uri, const char *local) const {
	for (auto &c : children) {
		if (c.name == local && c.ns == ns_uri) {
			return &c;
		}
	}
	return nullptr;
}

std::vector<const XmlNode *> XmlNode::children_named(const char *ns_uri, const char *local) const {
	std::vector<const XmlNode *> out;
	for (auto &c : children) {
		if (c.name == local && c.ns == ns_uri) {
			out.push_back(&c);
		}
	}
	return out;
}

const std::string *XmlNode::attr(const char *local) const {
	for (auto &a : attrs) {
		if (a.name == local) {
			return &a.value;
		}
	}
	return nullptr;
}

const XmlNode *XmlNode::path(std::initializer_list<std::pair<const char *, const char *>> steps) const {
	const XmlNode *cur = this;
	for (auto &s : steps) {
		cur = cur->child(s.first, s.second);
		if (!cur) {
			return nullptr;
		}
	}
	return cur;
}

namespace {

[[noreturn]] void ThrowParse(const std::string &rule, const std::string &message, const std::string &location = "") {
	Diagnostic d;
	d.kind = DiagKind::Parse;
	d.rule = rule;
	d.message = message;
	d.location = location;
	throw EdiError(std::move(d));
}

// Namespace scope: prefix -> URI, chained to the parent scope.
struct Scope {
	const Scope *parent = nullptr;
	std::vector<std::pair<std::string, std::string>> bindings; // prefix ("" = default) -> uri

	const std::string *lookup(const std::string &prefix) const {
		for (const Scope *s = this; s; s = s->parent) {
			for (auto it = s->bindings.rbegin(); it != s->bindings.rend(); ++it) {
				if (it->first == prefix) {
					return &it->second;
				}
			}
		}
		return nullptr;
	}
};

} // namespace

std::string BoundedSnippet(const std::string &s, size_t) {
	return s; // STUB (red)
}

std::string SanitizeUtf8(const char *s, size_t len) {
	return std::string(s, len); // STUB (red)
}

namespace {

void SplitQName(const char *qname, std::string &prefix, std::string &local) {
	const char *colon = std::strchr(qname, ':');
	if (colon) {
		prefix.assign(qname, colon - qname);
		local.assign(colon + 1);
	} else {
		prefix.clear();
		local.assign(qname);
	}
}

bool IsWhitespace(const char *s) {
	for (; *s; ++s) {
		if (*s != ' ' && *s != '\t' && *s != '\r' && *s != '\n') {
			return false;
		}
	}
	return true;
}

void Convert(const pugi::xml_node &src, const Scope *parent_scope, XmlNode &dst, uint32_t depth, ParseContext &ctx) {
	ctx.CheckDepth(depth);
	ctx.ChargeNodes(1);

	Scope scope;
	scope.parent = parent_scope;
	for (auto a = src.first_attribute(); a; a = a.next_attribute()) {
		const char *n = a.name();
		if (std::strcmp(n, "xmlns") == 0) {
			scope.bindings.emplace_back("", a.value());
		} else if (std::strncmp(n, "xmlns:", 6) == 0) {
			scope.bindings.emplace_back(n + 6, a.value());
		}
	}

	std::string prefix, local;
	SplitQName(src.name(), prefix, local);
	dst.name = local;
	if (auto uri = scope.lookup(prefix)) {
		dst.ns = NsUri(std::make_shared<const std::string>(*uri));
	} else if (!prefix.empty() && prefix != "xml") {
		ThrowParse("xml.namespace", "undeclared namespace prefix '" + prefix + "'", "<" + std::string(src.name()) + ">");
	}

	for (auto a = src.first_attribute(); a; a = a.next_attribute()) {
		const char *n = a.name();
		if (std::strcmp(n, "xmlns") == 0 || std::strncmp(n, "xmlns:", 6) == 0) {
			continue;
		}
		ctx.ChargeNodes(1);
		XmlAttr attr;
		SplitQName(n, prefix, attr.name);
		if (!prefix.empty()) {
			if (prefix == "xml") {
				attr.ns = NsUri(std::make_shared<const std::string>("http://www.w3.org/XML/1998/namespace"));
			} else if (auto uri = scope.lookup(prefix)) {
				attr.ns = NsUri(std::make_shared<const std::string>(*uri));
			}
		}
		attr.value = a.value();
		dst.attrs.push_back(std::move(attr));
	}

	for (auto c = src.first_child(); c; c = c.next_sibling()) {
		switch (c.type()) {
		case pugi::node_element:
			dst.children.emplace_back();
			Convert(c, &scope, dst.children.back(), depth + 1, ctx);
			break;
		case pugi::node_pcdata:
		case pugi::node_cdata:
			if (c.type() == pugi::node_cdata || !IsWhitespace(c.value())) {
				dst.text += c.value();
			}
			break;
		default:
			break; // comments and processing instructions are not part of the model
		}
	}
}

} // namespace

XmlDocument ParseXml(ByteView bytes, ParseContext &ctx) {
	ctx.CheckInput(bytes.size);
	pugi::xml_document doc;
	// parse_doctype keeps the DOCTYPE node so we can reject it: no DTDs, no entity
	// declarations, no external references. pugixml never expands entities beyond the
	// five predefined ones and never fetches anything.
	unsigned options = pugi::parse_default | pugi::parse_doctype;
	auto res = doc.load_buffer(bytes.data, bytes.size, options, pugi::encoding_auto);
	if (!res) {
		ThrowParse("xml.malformed", std::string("malformed XML: ") + res.description() + " at byte " +
		                                std::to_string(res.offset));
	}
	pugi::xml_node root;
	for (auto c = doc.first_child(); c; c = c.next_sibling()) {
		if (c.type() == pugi::node_doctype) {
			ThrowParse("xml.doctype", "XML with a DOCTYPE declaration is refused (DTDs and entity declarations are not "
			                          "allowed in e-invoices)");
		}
		if (c.type() == pugi::node_element) {
			if (root) {
				ThrowParse("xml.malformed", "more than one root element");
			}
			root = c;
		}
	}
	if (!root) {
		ThrowParse("xml.malformed", "no root element");
	}
	XmlDocument out;
	Convert(root, nullptr, out.root, 1, ctx);
	return out;
}

} // namespace edi
