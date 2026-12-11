#include "edi_xml.hpp"

#include <pugixml.hpp>

#include <algorithm>
#include <cstring>
#include <unordered_map>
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

} // namespace

std::string BoundedSnippet(const std::string &s, size_t max_chars) {
	std::string out;
	size_t n = std::min(s.size(), max_chars);
	out.reserve(n + 3);
	for (size_t i = 0; i < n; i++) {
		unsigned char c = static_cast<unsigned char>(s[i]);
		out += (c >= 0x20 && c < 0x7F) ? static_cast<char>(c) : '?';
	}
	if (s.size() > max_chars) {
		out += "...";
	}
	return out;
}

namespace {
// Length of the valid UTF-8 sequence starting at s[i] (1-4), or 0 if invalid.
size_t Utf8SeqLen(const unsigned char *s, size_t i, size_t len) {
	unsigned char c = s[i];
	if (c < 0x80) {
		return 1;
	}
	auto cont = [&](size_t k) { return i + k < len && (s[i + k] & 0xC0) == 0x80; };
	if (c >= 0xC2 && c <= 0xDF) {
		return cont(1) ? 2 : 0;
	}
	if (c >= 0xE0 && c <= 0xEF) {
		if (!cont(1) || !cont(2)) {
			return 0;
		}
		if (c == 0xE0 && s[i + 1] < 0xA0) {
			return 0; // overlong
		}
		if (c == 0xED && s[i + 1] >= 0xA0) {
			return 0; // surrogate
		}
		return 3;
	}
	if (c >= 0xF0 && c <= 0xF4) {
		if (!cont(1) || !cont(2) || !cont(3)) {
			return 0;
		}
		if (c == 0xF0 && s[i + 1] < 0x90) {
			return 0; // overlong
		}
		if (c == 0xF4 && s[i + 1] >= 0x90) {
			return 0; // > U+10FFFF
		}
		return 4;
	}
	return 0;
}
} // namespace

std::string SanitizeUtf8(const char *str, size_t len) {
	auto *s = reinterpret_cast<const unsigned char *>(str);
	size_t i = 0;
	while (i < len) { // fast path: valid input is copied once
		size_t n = Utf8SeqLen(s, i, len);
		if (n == 0) {
			break;
		}
		i += n;
	}
	if (i == len) {
		return std::string(str, len);
	}
	std::string out(str, i);
	while (i < len) {
		size_t n = Utf8SeqLen(s, i, len);
		if (n == 0) {
			out += "\xEF\xBF\xBD";
			i++;
		} else {
			out.append(str + i, n);
			i += n;
		}
	}
	return out;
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

// Per-parse state: namespace URIs interned once per document, and the in-scope bindings as
// prefix -> stack of URIs (push on entering an element, pop on leaving), so a lookup is one
// hash probe however many declarations are in scope.
struct ConvertState {
	explicit ConvertState(ParseContext &c) : ctx(c) {}
	ParseContext &ctx;
	std::unordered_map<std::string, std::shared_ptr<const std::string>> interned;
	std::unordered_map<std::string, std::vector<NsUri>> bindings;
	size_t in_scope = 0;

	NsUri Intern(const char *raw) {
		auto uri = SanitizeUtf8(raw, std::strlen(raw));
		if (uri.empty()) {
			return NsUri();
		}
		auto it = interned.find(uri);
		if (it == interned.end()) {
			it = interned.emplace(uri, std::make_shared<const std::string>(uri)).first;
		}
		return NsUri(it->second);
	}
	const NsUri *Lookup(const std::string &prefix) const {
		auto it = bindings.find(prefix);
		return it == bindings.end() || it->second.empty() ? nullptr : &it->second.back();
	}
};

const char *const XML_NS = "http://www.w3.org/XML/1998/namespace";

void Convert(const pugi::xml_node &src, XmlNode &dst, uint32_t depth, ConvertState &st) {
	ParseContext &ctx = st.ctx;
	ctx.CheckDepth(depth);
	ctx.ChargeNodes(1);

	std::vector<std::string> pushed; // prefixes bound by this element, popped on exit
	for (auto a = src.first_attribute(); a; a = a.next_attribute()) {
		const char *n = a.name();
		bool def = std::strcmp(n, "xmlns") == 0;
		if (!def && std::strncmp(n, "xmlns:", 6) != 0) {
			continue;
		}
		ctx.ChargeNodes(1);
		if (++st.in_scope > kMaxNamespaceDecls) {
			ThrowLimit("limit.namespaces", "more than " + std::to_string(kMaxNamespaceDecls) +
			                                   " namespace declarations in scope");
		}
		std::string prefix = def ? std::string() : std::string(n + 6);
		st.bindings[prefix].push_back(st.Intern(a.value()));
		pushed.push_back(std::move(prefix));
	}

	std::string prefix, local;
	SplitQName(src.name(), prefix, local);
	dst.name = SanitizeUtf8(local.data(), local.size());
	if (auto uri = st.Lookup(prefix)) {
		dst.ns = *uri;
	} else if (!prefix.empty() && prefix != "xml") {
		ThrowParse("xml.namespace", "undeclared namespace prefix '" + BoundedSnippet(prefix) + "'",
		           "<" + BoundedSnippet(src.name()) + ">");
	}

	for (auto a = src.first_attribute(); a; a = a.next_attribute()) {
		const char *n = a.name();
		if (std::strcmp(n, "xmlns") == 0 || std::strncmp(n, "xmlns:", 6) == 0) {
			continue;
		}
		ctx.ChargeNodes(1);
		XmlAttr attr;
		std::string aname;
		SplitQName(n, prefix, aname);
		attr.name = SanitizeUtf8(aname.data(), aname.size());
		if (!prefix.empty()) {
			if (prefix == "xml") {
				attr.ns = st.Intern(XML_NS);
			} else if (auto uri = st.Lookup(prefix)) {
				attr.ns = *uri;
			}
		}
		attr.value = SanitizeUtf8(a.value(), std::strlen(a.value()));
		dst.attrs.push_back(std::move(attr));
	}

	for (auto c = src.first_child(); c; c = c.next_sibling()) {
		switch (c.type()) {
		case pugi::node_element:
			dst.children.emplace_back();
			Convert(c, dst.children.back(), depth + 1, st);
			break;
		case pugi::node_pcdata:
		case pugi::node_cdata:
			if (c.type() == pugi::node_cdata || !IsWhitespace(c.value())) {
				dst.text += SanitizeUtf8(c.value(), std::strlen(c.value()));
			}
			break;
		default:
			break; // comments and processing instructions are not part of the model
		}
	}

	for (auto &p : pushed) {
		st.bindings[p].pop_back();
	}
	st.in_scope -= pushed.size();
}

// Position of `needle` at or after `from`, or n. Linear: memchr on the first byte.
size_t FindSeq(const unsigned char *p, size_t n, size_t from, const char *needle) {
	size_t len = std::strlen(needle);
	while (from + len <= n) {
		auto hit = static_cast<const unsigned char *>(std::memchr(p + from, needle[0], n - from - len + 1));
		if (!hit) {
			return n;
		}
		size_t at = static_cast<size_t>(hit - p);
		if (std::memcmp(p + at, needle, len) == 0) {
			return at;
		}
		from = at + 1;
	}
	return n;
}

// The nodes pugixml would build, counted before it builds anything (one linear pass): each start
// tag is one element and each '=' inside a start tag (outside quotes) one attribute. Text,
// comments, CDATA, processing instructions, the DOCTYPE, end tags and attribute values are skipped,
// so '=' as data (base64, notes) never counts. Malformed markup just ends the scan: pugixml
// reports it. UTF-16/32 input (BOM or NULs in the first two bytes) cannot be scanned bytewise;
// there the raw '<' and '=' bytes are counted against twice the limit.
void PreCountMarkup(ByteView bytes, ParseContext &ctx) {
	const unsigned char *p = reinterpret_cast<const unsigned char *>(bytes.data);
	size_t n = bytes.size;
	const uint64_t max = ctx.limits().max_nodes;
	bool wide = n >= 2 && ((p[0] == 0xFF && p[1] == 0xFE) || (p[0] == 0xFE && p[1] == 0xFF) || p[0] == 0 || p[1] == 0);
	uint64_t count = 0;
	auto charge = [&](uint64_t bound) {
		if (++count > bound) {
			ThrowLimit("limit.nodes", "document has more than " + std::to_string(max) +
			                              " elements and attributes (checked before parsing)");
		}
	};
	if (wide) {
		for (size_t i = 0; i < n; i++) {
			if (p[i] == '=' || p[i] == '<') {
				charge(2 * max);
			}
		}
		return;
	}
	size_t i = 0;
	while (i < n) {
		auto lt = static_cast<const unsigned char *>(std::memchr(p + i, '<', n - i));
		if (!lt) {
			return;
		}
		i = static_cast<size_t>(lt - p) + 1;
		if (i >= n) {
			return;
		}
		if (p[i] == '!') {
			if (n - i >= 3 && p[i + 1] == '-' && p[i + 2] == '-') {
				i = FindSeq(p, n, i + 3, "-->") + 3;
			} else if (n - i >= 8 && std::memcmp(p + i, "![CDATA[", 8) == 0) {
				i = FindSeq(p, n, i + 8, "]]>") + 3;
			} else {
				i = FindSeq(p, n, i, ">") + 1; // DOCTYPE (refused later) and other declarations
			}
		} else if (p[i] == '?') {
			i = FindSeq(p, n, i + 1, "?>") + 2;
		} else if (p[i] == '/') {
			i = FindSeq(p, n, i, ">") + 1;
		} else {
			charge(max); // a start tag: one element; then its attributes up to the closing '>'
			unsigned char quote = 0;
			for (; i < n; i++) {
				unsigned char c = p[i];
				if (quote) {
					if (c == quote) {
						quote = 0;
					}
				} else if (c == '"' || c == '\'') {
					quote = c;
				} else if (c == '=') {
					charge(max);
				} else if (c == '>') {
					i++;
					break;
				}
			}
		}
	}
}

} // namespace

XmlDocument ParseXml(ByteView bytes, ParseContext &ctx) {
	try {
		ctx.CheckInput(bytes.size);
		PreCountMarkup(bytes, ctx);
		pugi::xml_document doc;
		// parse_doctype keeps the DOCTYPE node so we can reject it: no DTDs, no entity
		// declarations, no external references. pugixml never expands entities beyond the
		// five predefined ones and never fetches anything.
		unsigned options = pugi::parse_default | pugi::parse_doctype;
		auto res = doc.load_buffer(bytes.data, bytes.size, options, pugi::encoding_auto);
		if (!res) {
			if (res.status == pugi::status_out_of_memory) {
				ThrowLimit("limit.memory", "out of memory while parsing XML");
			}
			ThrowParse("xml.malformed", std::string("malformed XML: ") + res.description() + " at byte " +
			                                std::to_string(res.offset));
		}
		pugi::xml_node root;
		for (auto c = doc.first_child(); c; c = c.next_sibling()) {
			if (c.type() == pugi::node_doctype) {
				ThrowParse("xml.doctype", "XML with a DOCTYPE declaration is refused (DTDs and entity declarations are "
				                          "not allowed in e-invoices)");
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
		ConvertState st(ctx);
		Convert(root, out.root, 1, st);
		return out;
	} catch (const EdiError &) {
		throw;
	} catch (const std::bad_alloc &) {
		ThrowLimit("limit.memory", "out of memory while parsing XML");
	} catch (const std::exception &) {
		ThrowParse("xml.internal", "internal error while parsing XML");
	}
}

} // namespace edi
