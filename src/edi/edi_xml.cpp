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

std::string SanitizeUtf8(const char *str, size_t len) {
	return ToValidUtf8(std::string(str, len));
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

namespace {

enum class EncKind { Utf8Scan, Latin1, Cp1252, Skip, Unsupported };

struct EncInfo {
	EncKind kind = EncKind::Utf8Scan;
	std::string declared; // lower case, bounded
};

std::string LowerAscii(std::string s) {
	for (auto &c : s) {
		if (c >= 'A' && c <= 'Z') {
			c = static_cast<char>(c - 'A' + 'a');
		}
	}
	return s;
}

bool StartsWith(const std::string &s, const char *p) {
	return s.compare(0, std::strlen(p), p) == 0;
}

// What the XML declaration says about the encoding, and what we do with the bytes because of it.
EncInfo InspectEncoding(ByteView bytes) {
	EncInfo info;
	const unsigned char *p = bytes.data;
	size_t n = bytes.size;
	if (n >= 2 && ((p[0] == 0xFF && p[1] == 0xFE) || (p[0] == 0xFE && p[1] == 0xFF) || p[0] == 0 || p[1] == 0)) {
		info.kind = EncKind::Skip; // UTF-16/32: converted by pugixml, no byte-wise UTF-8 view
		return info;
	}
	size_t i = n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF ? 3 : 0;
	if (n < i + 5 || std::memcmp(p + i, "<?xml", 5) != 0) {
		return info;
	}
	size_t end = std::min<size_t>(n, i + 512);
	size_t close = FindSeq(p, end, i, "?>");
	std::string decl(reinterpret_cast<const char *>(p + i), std::min(close, end) - i);
	auto at = decl.find("encoding");
	if (at == std::string::npos) {
		return info;
	}
	size_t k = at + 8;
	while (k < decl.size() && (decl[k] == ' ' || decl[k] == '\t' || decl[k] == '\r' || decl[k] == '\n')) {
		k++;
	}
	if (k >= decl.size() || decl[k] != '=') {
		return info;
	}
	k++;
	while (k < decl.size() && (decl[k] == ' ' || decl[k] == '\t' || decl[k] == '\r' || decl[k] == '\n')) {
		k++;
	}
	if (k >= decl.size() || (decl[k] != '"' && decl[k] != '\'')) {
		return info;
	}
	char q = decl[k++];
	size_t e = decl.find(q, k);
	if (e == std::string::npos) {
		return info;
	}
	std::string name = LowerAscii(decl.substr(k, std::min<size_t>(e - k, 40)));
	std::string shown;
	for (char c : name) {
		shown += (c >= 0x20 && c < 0x7F) ? c : '?';
	}
	info.declared = shown;
	if (name == "iso-8859-1" || name == "iso_8859-1" || name == "iso8859-1" || name == "iso_8859-1:1987" ||
	    name == "latin1" || name == "latin-1" || name == "l1" || name == "ibm819" || name == "cp819") {
		info.kind = EncKind::Latin1;
	} else if (name == "windows-1252" || name == "cp1252" || name == "cp-1252") {
		info.kind = EncKind::Cp1252;
	} else if (StartsWith(name, "utf-16") || StartsWith(name, "utf16") || StartsWith(name, "utf-32") ||
	           StartsWith(name, "utf32") || StartsWith(name, "ucs-")) {
		info.kind = EncKind::Skip;
	} else if (name != "utf-8" && name != "utf8" && name != "us-ascii" && name != "ascii") {
		info.kind = EncKind::Unsupported; // read as UTF-8, and always said so
	}
	return info;
}

// Windows-1252 0x80..0x9F -> code point (the five undefined bytes map to the C1 controls, as WHATWG does).
const uint16_t CP1252_HIGH[32] = {0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
                                  0x2039, 0x0152, 0x008D, 0x017D, 0x008F, 0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
                                  0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178};

void AppendUtf8(std::string &out, uint32_t cp) {
	if (cp < 0x80) {
		out += static_cast<char>(cp);
	} else if (cp < 0x800) {
		out += static_cast<char>(0xC0 | (cp >> 6));
		out += static_cast<char>(0x80 | (cp & 0x3F));
	} else {
		out += static_cast<char>(0xE0 | (cp >> 12));
		out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
		out += static_cast<char>(0x80 | (cp & 0x3F));
	}
}

//! A single-byte encoding to UTF-8: Latin-1 maps byte to code point, Windows-1252 differs in 0x80..0x9F.
std::string SingleByteToUtf8(ByteView bytes, ParseContext &ctx, bool cp1252) {
	std::string out;
	out.reserve(bytes.size + bytes.size / 8);
	for (size_t i = 0; i < bytes.size; i++) {
		if ((i & 0xFFFFF) == 0) {
			ctx.CheckCancel();
		}
		unsigned char c = bytes.data[i];
		AppendUtf8(out, cp1252 && c >= 0x80 && c < 0xA0 ? CP1252_HIGH[c - 0x80] : c);
	}
	return out;
}

} // namespace

XmlDocument ParseXml(ByteView bytes, ParseContext &ctx) {
	try {
		ctx.CheckInput(bytes.size);
		PreCountMarkup(bytes, ctx);
		auto enc = InspectEncoding(bytes);
		uint64_t invalid = 0, first_invalid = 0;
		std::string converted;
		pugi::xml_encoding penc = pugi::encoding_auto;
		if (enc.kind == EncKind::Utf8Scan || enc.kind == EncKind::Unsupported) {
			invalid = CountInvalidUtf8(bytes.data, bytes.size, first_invalid, &ctx);
		} else if (enc.kind == EncKind::Cp1252 || enc.kind == EncKind::Latin1) {
			// pugixml knows neither Windows-1252 nor every Latin-1 alias: decode here and hand over UTF-8. The
			// UTF-8 text (up to twice, for Windows-1252 three times, the file) is charged to the decoded
			// budget, not to the file size limit.
			converted = SingleByteToUtf8(bytes, ctx, enc.kind == EncKind::Cp1252);
			ctx.ChargeDecoded(converted.size());
			bytes = ByteView(converted);
			penc = pugi::encoding_utf8;
		}
		pugi::xml_document doc;
		// parse_doctype keeps the DOCTYPE node so we can reject it: no DTDs, no entity
		// declarations, no external references. pugixml never expands entities beyond the
		// five predefined ones and never fetches anything.
		unsigned options = pugi::parse_default | pugi::parse_doctype;
		auto res = doc.load_buffer(bytes.data, bytes.size, options, penc);
		if (!res) {
			if (res.status == pugi::status_out_of_memory) {
				ThrowLimit("limit.memory", "out of memory while parsing XML");
			}
			// An error at (or within a few bytes of) the end of the input is a cut-off file, not a typo.
			// Offsets are in the buffer pugixml saw, so only byte-for-byte encodings are compared.
			bool byte_exact = enc.kind != EncKind::Skip;
			bool structural = res.status != pugi::status_no_document_element && res.status != pugi::status_file_not_found &&
			                  res.status != pugi::status_io_error && res.status != pugi::status_internal_error &&
			                  res.status != pugi::status_append_invalid_root;
			if (byte_exact && structural && res.offset >= 0 && static_cast<size_t>(res.offset) <= bytes.size &&
			    static_cast<size_t>(res.offset) + 8 >= bytes.size) {
				ThrowParse("xml.malformed", "the XML ends unexpectedly at byte " + std::to_string(res.offset) +
				                                " (truncated file?)");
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
		out.invalid_utf8 = invalid;
		out.first_invalid_byte = first_invalid;
		out.declared_encoding = enc.declared;
		out.unsupported_encoding = enc.kind == EncKind::Unsupported;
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
