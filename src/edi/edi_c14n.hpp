#pragma once

// Byte-faithful XML parse and XML canonicalisation for signatures (ADR 0009 decision 13).
//
// Unlike ParseXml (edi_xml.hpp), which drops comments and whitespace for the invoice model, this keeps every node
// C14N needs: comments, processing instructions and whitespace text, with EOL and attribute-value normalisation and
// character references as XML 1.0 requires. It is deliberately strict: anything a conforming XML 1.0 + Namespaces
// parser would reject is rejected here too (a signature verifier and the caller's own XML reader must never see two
// different documents), plus a DOCTYPE and any encoding but UTF-8.
//
// Canonicalisation covers exactly what the accepted XAdES shapes use:
//  - exclusive C14N 1.0, with or without comments, over the document (minus one element subtree) or a subtree;
//  - inclusive C14N 1.0, with or without comments, over the same (used for the .NET SignedInfo).
// No InclusiveNamespaces PrefixList, no C14N 1.1, no XPath node sets.

#include "edi_core.hpp"

#include <pugixml.hpp>

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace edi {

//! Why a byte-faithful parse or a canonicalisation stopped. `limit` covers every budget of decision 13.
class C14nError : public std::runtime_error {
public:
	enum class Kind { Malformed, Limit };
	C14nError(Kind k, const std::string &msg) : std::runtime_error(msg), kind(k) {}
	Kind kind;
};

struct C14nLimits {
	uint64_t max_input_bytes = 16ull << 20; // decision 13: input at most 16 MiB
	uint64_t max_nodes = 1'000'000;         // elements, attributes, text runs, comments and PIs, pre-counted
	uint32_t max_depth = 256;
};

//! A parsed document with its namespace bindings resolved and the source offsets of the document element.
class C14nDocument {
public:
	//! Parse `bytes`. Throws C14nError (Malformed or Limit). `ctx` (optional) is polled for cancellation.
	static std::unique_ptr<C14nDocument> Parse(ByteView bytes, const C14nLimits &limits = C14nLimits(),
	                                           const ParseContext *ctx = nullptr);

	pugi::xml_node root() const { return doc_.document_element(); }
	const pugi::xml_document &doc() const { return doc_; }

	//! Namespace URI of an element or an attribute of it ("" for none); local name without prefix.
	const std::string &NsOf(pugi::xml_node element) const;
	std::string AttrNs(pugi::xml_node element, pugi::xml_attribute a) const;
	static const char *Local(const char *qname);
	static std::string Prefix(const char *qname);
	//! The namespace bound to `prefix` ("" = default namespace) in scope at `element`; "" if unbound.
	std::string LookupNs(pugi::xml_node element, const std::string &prefix) const;

	//! Byte offsets in the input: the '<' of the document element's start tag, and either the '<' of its end tag or,
	//! for an empty-element root (`<R/>`), the '/' of "/>" (root_empty).
	size_t root_start = 0;
	size_t root_end = 0;
	bool root_empty = false;
	uint64_t input_size = 0;
	uint64_t node_count = 0;

private:
	pugi::xml_document doc_;
	std::unordered_map<const void *, std::string> element_ns_; // keyed by xml_node::internal_object()
};

enum class C14nMethod { Inclusive, Exclusive };

//! Output budget shared by all canonicalisations of one operation (decision 13: at most 4 x input + 64 KiB);
//! `ctx` is polled for cancellation every 64 KiB of output.
struct C14nBudget {
	uint64_t remaining = 0;
	const ParseContext *ctx = nullptr;
	static C14nBudget ForInput(uint64_t input_size, const ParseContext *ctx = nullptr) {
		C14nBudget b;
		b.remaining = 4 * input_size + (64u << 10);
		b.ctx = ctx;
		return b;
	}
};

//! The whole document (`URI=""` node set when `with_comments` is false) without the subtree of `excluded` (may be
//! null), canonicalised. Throws C14nError{Limit} when the budget is exhausted.
std::string CanonicalDocument(const C14nDocument &d, C14nMethod method, bool with_comments, pugi::xml_node excluded,
                              C14nBudget &budget);

//! The subtree rooted at `apex` (a document subset in the inclusive case: in-scope namespaces and inherited xml:*
//! attributes are rendered on the apex as C14N 1.0 requires).
std::string CanonicalSubtree(const C14nDocument &d, pugi::xml_node apex, C14nMethod method, bool with_comments,
                             C14nBudget &budget);

} // namespace edi
