#pragma once
// Structural validation (HLD §8, D7): XSD rules compiled at build time into the tables below by
// codegen/xsd_codegen.py, run over the ordered XmlDocument by Validate(). There is no runtime XSD
// engine. Not executed: EN 16931 / XRechnung / Peppol Schematron business rules.
//
// The table format is the seam between the generator (codegen/) and the validator (edi_xsd.cpp):
// change it only together with both, and regenerate (`make xsd_tables`).
//
// Supported XSD subset, exactly what the CII (Factur-X/ZUGFeRD 2.x profiles), UBL 2.1 and KSeF FA(3)
// schemas use; the generator fails on anything else:
//   sequence, choice (with min/maxOccurs), element by name+type or ref, xs:any (namespace ##any or
//   ##other, processContents lax/skip), complexType with element content, simpleContent
//   (extension/restriction of a simple base, plus attributes), complexContent extension, mixed,
//   attribute (use required/optional), anyAttribute, fixed values on elements and attributes,
//   simpleType restriction of a built-in, union of simple types, xs:import / xs:include of local files.
//   Facets: minLength / maxLength / length / enumeration (in SimpleType), and in a Facets row
//   (ADR 0009 decision 10): whiteSpace, pattern, minInclusive / maxInclusive / minExclusive /
//   maxExclusive, totalDigits / fractionDigits.
//
// Patterns are compiled by the generator into NFA programs (Regex, RegexInst, RegexRange) from a
// subset of XSD regex: classes and negated classes with ranges, `.`, `\d`, `\s`, single-character
// escapes, groups, alternation, `?`, `*`, `+`, `{n}`, `{n,}`, `{n,m}`; at most 4 096 states. They match
// whole values, code point by code point (UTF-8 decoded), in O(text x states) without recursion.
// `\d` is ASCII [0-9] (XSD says \p{Nd}; libxml2 2.15 rejects other digits too). Patterns of one
// derivation step are alternatives; the steps must all match.
//
// Facet order: whiteSpace normalisation; the built-in's lexical check; length; pattern; enumeration
// (numeric built-ins compare values: "03" equals "3"); min/max (exact: decimal values, or dates and
// times, where a value without timezone compared with one with a timezone is undecided when they are
// equal, as in libxml2, which fails the facet); totalDigits / fractionDigits (of the value: leading and
// trailing zeros do not count); fixed (an empty element takes the fixed value).
//
// Wildcards: under processContents="skip" nothing is checked. Under "lax" (UBL extensions, xmldsig),
// as in libxml2: an element with a global declaration is validated strictly; an unknown one is not,
// but its children are processed laxly in turn; attributes of unknown elements are not checked.
// xsi:schemaLocation and xsi:noNamespaceSchemaLocation are ignored; any other xsi: attribute is
// reported (no element in these schemas is nillable, and xsi:type substitution is not supported).

#include "edi_core.hpp"
#include "edi_xml.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace edi {
namespace xsd {

constexpr uint32_t kUnbounded = 0xFFFFFFFFu;
constexpr uint32_t kNone = 0xFFFFFFFFu;

//! Built-in XSD types the schemas use, checked lexically (whitespace handling per XSD).
enum class Builtin : uint8_t {
	String,           // any text
	NormalizedString, // no CR, LF, TAB
	Token,            // whiteSpace=collapse, then no further lexical constraint (any collapsed value is valid)
	Decimal,          // [+-]?(digits)(.digits)?, at least one digit
	Integer,          // [+-]?digits
	Boolean,          // true|false|1|0
	Date,             // YYYY-MM-DD with optional timezone
	DateTime,         // YYYY-MM-DDThh:mm:ss(.s+)? with optional timezone
	Time,             // hh:mm:ss(.s+)? with optional timezone
	AnyURI,           // any text without control characters
	ID,               // NCName
	Language,         // [a-zA-Z]{1,8}(-[a-zA-Z0-9]{1,8})*
	Base64Binary,     // base64 alphabet, whitespace allowed, length multiple of 4 after removing whitespace
	Byte,             // xs:integer in -128..127
	Int,              // xs:integer in -2147483648..2147483647
	NonNegativeInteger, // xs:integer >= 0 ("-0" is 0)
	GYear,            // [-]YYYY(Y*) with optional timezone, no year 0000
};

//! whiteSpace facet; Builtin: the built-in's own (preserve for string, replace for normalizedString,
//! collapse for everything else).
enum class WhiteSpace : uint8_t { Builtin, Preserve, Replace, Collapse };

//! Facets beyond length and enumeration, referenced from SimpleType::facets. Values are string indices,
//! kNone when absent.
struct Facets {
	WhiteSpace white_space;
	uint32_t pattern_first; // Schema::facet_lists[pattern_first .. +pattern_count): Schema::regexes indices,
	uint32_t pattern_count; // one per derivation step; every one must match
	uint32_t min_inclusive; // lexical values (decimal, date, dateTime or gYear, as the base)
	uint32_t max_inclusive;
	uint32_t min_exclusive;
	uint32_t max_exclusive;
	int32_t total_digits;    // -1: none
	int32_t fraction_digits; // -1: none
	uint32_t member_first;   // union: Schema::facet_lists[member_first .. +member_count) are simple type indices;
	uint32_t member_count;   // the value must be valid for one of them. 0: not a union
	uint32_t fixed;          // the fixed value of the element or attribute, kNone: none
};

//! An NFA program: Schema::regex_insts[first_inst .. +inst_count); targets are relative to first_inst.
struct Regex {
	uint32_t source; // string index of the XSD pattern(s), for messages
	uint32_t first_inst;
	uint32_t inst_count;
};
enum class RegexOp : uint8_t {
	Class, // one code point in Schema::regex_ranges[x .. x + y), then the next instruction
	Split, // continue at x and at y
	Jump,  // continue at x
	Match, // the whole value matched (when the input is consumed)
};
struct RegexInst {
	RegexOp op;
	uint32_t x;
	uint32_t y;
};
struct RegexRange {
	uint32_t lo; // code points, inclusive
	uint32_t hi;
};

//! A simple type: a built-in base plus facets. Enumeration values index `Schema::strings`.
struct SimpleType {
	Builtin base;
	int32_t min_length; // -1: none (length facet sets both min and max)
	int32_t max_length; // -1: none
	uint32_t enum_first; // index into Schema::enum_values, kNone: no enumeration
	uint32_t enum_count;
	uint32_t facets = kNone; // index into Schema::facets, kNone: none (the CII/UBL tables have none)
};

//! Reference to an element's type: complex (index into Schema::complex_types) or simple
//! (index into Schema::simple_types).
struct TypeRef {
	bool simple;
	uint32_t index;
};

struct AttrDecl {
	uint32_t ns;          // string index of the attribute's namespace URI ("" = unqualified)
	uint32_t name;        // string index of the local name
	uint32_t simple_type; // index into Schema::simple_types
	bool required;
};

enum class ParticleKind : uint8_t { Element, Sequence, Choice, Any };
enum class AnyNs : uint8_t { Any, Other }; // ##any, ##other (= not the schema's target namespace)

struct Particle {
	ParticleKind kind;
	uint32_t min_occurs;
	uint32_t max_occurs; // kUnbounded for "unbounded"
	// Element
	uint32_t ns;   // string index of the element's namespace URI
	uint32_t name; // string index of the local name
	TypeRef type;
	// Sequence / Choice: children are Schema::particle_children[first_child .. first_child + child_count)
	uint32_t first_child;
	uint32_t child_count;
	// Any
	AnyNs any_ns;
	uint32_t target_ns; // string index of the target namespace (for ##other)
	bool lax;           // Any only: processContents="lax" (else skip)
};

struct ComplexType {
	uint32_t name;          // string index (for messages), "" for anonymous types
	uint32_t content;       // particle index of the content model, kNone: empty content
	bool simple_content;    // text only, checked against text_type
	uint32_t text_type;     // index into Schema::simple_types when simple_content
	bool mixed;             // text allowed between child elements
	uint32_t attr_first;    // Schema::attrs[attr_first .. attr_first + attr_count)
	uint32_t attr_count;
	bool any_attribute;     // anyAttribute: undeclared attributes are allowed
};

struct RootDecl {
	uint32_t ns;
	uint32_t name;
	uint32_t complex_type;
};

//! One schema set (e.g. "cii-en16931", "ubl-invoice"), generated as static data.
//! A global element declaration. Emitted only for schemas with a lax wildcard: an element matched by
//! one is validated against its global declaration when there is one (sorted by namespace, then name).
struct GlobalDecl {
	uint32_t ns;
	uint32_t name;
	TypeRef type;
};

struct Schema {
	const char *id;                 // "cii-en16931", "cii-extended", "ubl-invoice", ...
	const char *source;             // provenance, e.g. "Mustang 9728e23 ZF_260/EN16931/Factur-X_EN16931.xsd"
	const char *const *strings;     // string table; index 0 is ""
	uint32_t string_count;
	const uint32_t *enum_values;    // string indices
	uint32_t enum_value_count;
	const SimpleType *simple_types;
	uint32_t simple_type_count;
	const AttrDecl *attrs;
	uint32_t attr_count;
	const Particle *particles;
	uint32_t particle_count;
	const uint32_t *particle_children; // particle indices
	uint32_t particle_child_count;
	const ComplexType *complex_types;
	uint32_t complex_type_count;
	const RootDecl *roots;
	uint32_t root_count;
	const GlobalDecl *globals; // sorted by (namespace, name); empty without a lax wildcard
	uint32_t global_count;
	// facets beyond length/enumeration (FA(3)); absent in schemas that use none
	const Facets *facets = nullptr;
	uint32_t facet_count = 0;
	const uint32_t *facet_lists = nullptr; // regex and simple type indices, see Facets
	uint32_t facet_list_count = 0;
	const Regex *regexes = nullptr;
	uint32_t regex_count = 0;
	const RegexInst *regex_insts = nullptr;
	uint32_t regex_inst_count = 0;
	const RegexRange *regex_ranges = nullptr;
	uint32_t regex_range_count = 0;
};

//! All generated schemas (edi_xsd_gen_*.cpp), and lookup by id; nullptr if unknown.
const std::vector<const Schema *> &AllSchemas();
const Schema *FindSchema(const std::string &id);

//! One violation. location is an XPath with prefixes as in the document's conventional prefixes
//! (rsm/ram/udt/qdt for CII, ubl/cac/cbc/ext for UBL) and 1-based positions on every step:
//! "/rsm:CrossIndustryInvoice[1]/rsm:ExchangedDocument[1]/ram:ID[1]", or ".../@currencyID".
//! Rules:
//!   xsd.root               the root element is not a root of the schema
//!   xsd.unexpected_element an element that the content model does not allow at that point
//!   xsd.missing_element    a required element is missing (message names it)
//!   xsd.too_many           an element repeats more often than maxOccurs
//!   xsd.text               text where the type allows none (element-only, not mixed)
//!   xsd.datatype           text/attribute value is not a valid lexical value of the built-in
//!   xsd.length             minLength/maxLength/length violated
//!   xsd.enumeration        value not in the enumeration
//!   xsd.pattern            value does not match a pattern facet
//!   xsd.range              minInclusive / maxInclusive / minExclusive / maxExclusive violated
//!   xsd.digits             totalDigits / fractionDigits violated
//!   xsd.union              value is valid for none of the union's member types
//!   xsd.fixed              value differs from the fixed value
//!   xsd.attribute_missing  a required attribute is missing
//!   xsd.attribute_unexpected an undeclared attribute (no anyAttribute)
//!   xsd.too_many_violations the cap (max_violations) was reached; the rest is not reported
struct Violation {
	std::string rule;
	std::string location;
	std::string message; // bounded: document text only via BoundedSnippet
};

struct ValidateOptions {
	size_t max_violations = 1000;
};

//! Whether the whole of `utf8` matches regex `index` of `schema` (false for invalid UTF-8).
bool RegexMatches(const Schema &schema, uint32_t index, const std::string &utf8);

//! Validate `doc` against `schema`. Never throws for invalid documents (violations are returned);
//! throws EdiError only for limits/cancellation (ctx.CheckCancel is polled).
std::vector<Violation> Validate(const XmlDocument &doc, const Schema &schema, ParseContext &ctx,
                                const ValidateOptions &opts = ValidateOptions());

} // namespace xsd
} // namespace edi
