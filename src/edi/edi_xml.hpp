#pragma once

// Ordered, namespace-aware XML tree (CONTRACTS.md §3): the authoritative form of an
// XML document. Element order, attributes and text are kept (the XML infoset);
// the grouped `raw` VARIANT is a view built from it (edi_raw.hpp).
//
// Parsing: pugixml with DOCTYPE rejected outright (no DTD, no entities beyond the
// five predefined ones, no external fetches), charged against the ParseContext.

#include "edi_core.hpp"

#include <memory>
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

//! A namespace URI as stored in nodes: a shared, interned string (one copy per distinct URI
//! per document, however many nodes use it). Behaves like a read-only std::string for
//! comparison, find/rfind and conversion to `const std::string &`. Copies share storage
//! (safe after the XmlDocument is gone).
class NsUri {
public:
	NsUri() = default;
	explicit NsUri(std::shared_ptr<const std::string> p) : p_(std::move(p)) {}
	const std::string &str() const {
		static const std::string empty_str;
		return p_ ? *p_ : empty_str;
	}
	operator const std::string &() const { return str(); }
	bool empty() const { return str().empty(); }
	size_t size() const { return str().size(); }
	template <class... A>
	size_t find(A &&...a) const { return str().find(std::forward<A>(a)...); }
	template <class... A>
	size_t rfind(A &&...a) const { return str().rfind(std::forward<A>(a)...); }
	//! True if both refer to the same interned string (non-empty).
	bool shares_storage(const NsUri &o) const { return p_ && p_ == o.p_; }

	friend bool operator==(const NsUri &a, const NsUri &b) { return a.str() == b.str(); }
	friend bool operator!=(const NsUri &a, const NsUri &b) { return a.str() != b.str(); }
	friend bool operator==(const NsUri &a, const char *b) { return a.str() == b; }
	friend bool operator!=(const NsUri &a, const char *b) { return a.str() != b; }
	friend bool operator==(const NsUri &a, const std::string &b) { return a.str() == b; }
	friend bool operator!=(const NsUri &a, const std::string &b) { return a.str() != b; }
	friend bool operator==(const std::string &a, const NsUri &b) { return a == b.str(); }
	friend bool operator!=(const std::string &a, const NsUri &b) { return a != b.str(); }

private:
	std::shared_ptr<const std::string> p_;
};

struct XmlAttr {
	NsUri ns;          // resolved URI ("" for unprefixed attributes)
	std::string name;  // local name
	std::string value;
};

struct XmlNode {
	NsUri ns;          // resolved namespace URI (interned per document)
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
	//! Invalid UTF-8 sequences in the input that were replaced by U+FFFD (0: none, or the input was decoded
	//! from a declared Latin-1/Windows-1252 encoding, or is UTF-16/32), the byte offset of the first one, and
	//! the encoding name the XML declaration gave (lower case, bounded; "" if there is no declaration).
	uint64_t invalid_utf8 = 0;
	uint64_t first_invalid_byte = 0;
	std::string declared_encoding;
	//! The declaration names an encoding the reader does not decode (not UTF-8/16/32, ASCII, Latin-1 or
	//! Windows-1252): the file was read as UTF-8, so its text may be wrong even without invalid bytes.
	bool unsupported_encoding = false;
};

//! Parse an XML document. Throws EdiError (Parse for malformed XML or a DOCTYPE,
//! Limit for size/depth/node/namespace/memory limits; never std::exception).
//!
//! Hardening (all in ParseXml):
//!  - Markup is pre-counted before pugixml builds its DOM: more than `max_nodes`
//!    start tags + '=' bytes is refused as limit.nodes without allocating.
//!  - Every xmlns/xmlns:* declaration is charged as a node; at most kMaxNamespaceDecls
//!    declarations may be in scope along one element chain (limit.namespaces).
//!  - Namespace URIs are interned per document (NsUri); prefix lookup is O(1).
//!  - UTF-8: every string leaving this layer (names, text, attribute values) is valid
//!    UTF-8. Invalid sequences are REPLACED by U+FFFD (one per bad byte), not refused: a
//!    mail-inbox reader must not lose an invoice over one bad byte in a note.
//!  - Diagnostics carry at most ~32 characters of document text (BoundedSnippet).
XmlDocument ParseXml(ByteView bytes, ParseContext &ctx);

constexpr size_t kMaxNamespaceDecls = 256;

//! Document text for a diagnostic: printable ASCII kept, everything else '?', cut to
//! `max_chars` characters followed by "..." when longer.
std::string BoundedSnippet(const std::string &s, size_t max_chars = 32);

//! ToValidUtf8 over a (pointer, length) pair: one U+FFFD per maximal invalid subpart.
std::string SanitizeUtf8(const char *s, size_t len);

//! Fixed canonical prefix for a namespace URI ("rsm", "ram", "udt", "qdt", "cac",
//! "cbc", "ext", "ubl", ...); "" if the URI is not one we know.
const char *CanonicalPrefix(const std::string &ns_uri);

} // namespace edi
