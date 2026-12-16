#include "edi_xsd.hpp"

#include "edi_decimal.hpp"

#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <iterator>

namespace edi {
namespace xsd {

namespace {

const char *const kXsiNs = "http://www.w3.org/2001/XMLSchema-instance";

// ---------------------------------------------------------------------------
// Lexical checks
// ---------------------------------------------------------------------------
inline bool IsDigit(char c) {
	return c >= '0' && c <= '9';
}
inline bool IsAlpha(char c) {
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
inline bool IsXmlSpace(char c) {
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

//! XSD whiteSpace=collapse.
std::string Collapse(const std::string &s) {
	std::string out;
	out.reserve(s.size());
	bool pending = false;
	for (char c : s) {
		if (IsXmlSpace(c)) {
			pending = !out.empty();
		} else {
			if (pending) {
				out.push_back(' ');
				pending = false;
			}
			out.push_back(c);
		}
	}
	return out;
}

bool IsCollapsed(const std::string &s) {
	if (s.empty()) {
		return true;
	}
	if (s.front() == ' ' || s.back() == ' ') {
		return false;
	}
	for (size_t i = 0; i < s.size(); i++) {
		char c = s[i];
		if (c == '\t' || c == '\r' || c == '\n') {
			return false;
		}
		if (c == ' ' && s[i + 1] == ' ') {
			return false;
		}
	}
	return true;
}

bool CheckDecimal(const std::string &s) {
	size_t i = 0;
	if (i < s.size() && (s[i] == '+' || s[i] == '-')) {
		i++;
	}
	size_t digits = 0;
	while (i < s.size() && IsDigit(s[i])) {
		i++;
		digits++;
	}
	if (i < s.size() && s[i] == '.') {
		i++;
		while (i < s.size() && IsDigit(s[i])) {
			i++;
			digits++;
		}
	}
	return i == s.size() && digits > 0;
}

bool CheckInteger(const std::string &s) {
	size_t i = 0;
	if (i < s.size() && (s[i] == '+' || s[i] == '-')) {
		i++;
	}
	if (i == s.size()) {
		return false;
	}
	for (; i < s.size(); i++) {
		if (!IsDigit(s[i])) {
			return false;
		}
	}
	return true;
}

bool Digits(const std::string &s, size_t &i, size_t n, int &out) {
	if (i + n > s.size()) {
		return false;
	}
	int v = 0;
	for (size_t k = 0; k < n; k++) {
		if (!IsDigit(s[i + k])) {
			return false;
		}
		v = v * 10 + (s[i + k] - '0');
	}
	i += n;
	out = v;
	return true;
}

bool Timezone(const std::string &s, size_t &i) {
	if (i == s.size()) {
		return true;
	}
	if (s[i] == 'Z') {
		i++;
		return i == s.size();
	}
	if (s[i] != '+' && s[i] != '-') {
		return false;
	}
	i++;
	int h, m;
	if (!Digits(s, i, 2, h) || i >= s.size() || s[i] != ':') {
		return false;
	}
	i++;
	if (!Digits(s, i, 2, m)) {
		return false;
	}
	if (h > 14 || m > 59 || (h == 14 && m != 0)) {
		return false;
	}
	return i == s.size();
}

//! [-]YYYY(Y*)-MM-DD, advances i.
bool DatePart(const std::string &s, size_t &i) {
	if (i < s.size() && s[i] == '-') {
		i++;
	}
	size_t j = i;
	long long year = 0;
	while (j < s.size() && IsDigit(s[j])) {
		if (j - i < 9) {
			year = year * 10 + (s[j] - '0');
		}
		j++;
	}
	size_t ylen = j - i;
	if (ylen < 4 || ylen > 9 || (ylen > 4 && s[i] == '0') || year == 0) {
		return false; // XSD 1.0 (and libxml2) have no year 0000
	}
	i = j;
	int mo, d;
	if (i >= s.size() || s[i] != '-') {
		return false;
	}
	i++;
	if (!Digits(s, i, 2, mo) || i >= s.size() || s[i] != '-') {
		return false;
	}
	i++;
	if (!Digits(s, i, 2, d)) {
		return false;
	}
	if (mo < 1 || mo > 12 || d < 1) {
		return false;
	}
	static const int dim[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	int max = dim[mo - 1];
	if (mo == 2 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0)) {
		max = 29;
	}
	return d <= max;
}

bool TimePart(const std::string &s, size_t &i) {
	int h, m, sec;
	if (!Digits(s, i, 2, h) || i >= s.size() || s[i] != ':') {
		return false;
	}
	i++;
	if (!Digits(s, i, 2, m) || i >= s.size() || s[i] != ':') {
		return false;
	}
	i++;
	if (!Digits(s, i, 2, sec)) {
		return false;
	}
	bool frac_nonzero = false;
	if (i < s.size() && s[i] == '.') {
		i++;
		size_t n = 0;
		while (i < s.size() && IsDigit(s[i])) {
			frac_nonzero |= s[i] != '0';
			i++;
			n++;
		}
		if (n == 0) {
			return false;
		}
	}
	if (m > 59 || sec > 59) {
		return false;
	}
	if (h == 24) {
		return m == 0 && sec == 0 && !frac_nonzero;
	}
	return h <= 23;
}

bool CheckDate(const std::string &s) {
	size_t i = 0;
	return DatePart(s, i) && Timezone(s, i);
}
bool CheckDateTime(const std::string &s) {
	size_t i = 0;
	if (!DatePart(s, i) || i >= s.size() || s[i] != 'T') {
		return false;
	}
	i++;
	return TimePart(s, i) && Timezone(s, i);
}
bool CheckTime(const std::string &s) {
	size_t i = 0;
	return TimePart(s, i) && Timezone(s, i);
}

//! [-]YYYY(Y*) with optional timezone; no year 0000 (as DatePart).
bool CheckGYear(const std::string &s) {
	size_t i = 0;
	if (i < s.size() && s[i] == '-') {
		i++;
	}
	size_t j = i;
	bool nonzero = false;
	while (j < s.size() && IsDigit(s[j])) {
		nonzero |= s[j] != '0';
		j++;
	}
	if (j - i < 4 || j - i > 9 || (j - i > 4 && s[i] == '0') || !nonzero) {
		return false;
	}
	return Timezone(s, j);
}

//! A decimal or integer lexical value without sign, leading zeros of the integer part and trailing zeros of
//! the fraction: the value's digits (XSD totalDigits/fractionDigits count these). Zero is never negative.
struct Canonical {
	bool negative = false;
	std::string integer;  // no leading zeros ("" for 0)
	std::string fraction; // no trailing zeros
};

Canonical Canonicalize(const std::string &s) {
	Canonical c;
	size_t i = 0;
	if (i < s.size() && (s[i] == '+' || s[i] == '-')) {
		c.negative = s[i] == '-';
		i++;
	}
	size_t dot = s.find('.', i);
	size_t int_end = dot == std::string::npos ? s.size() : dot;
	while (i < int_end && s[i] == '0') {
		i++;
	}
	c.integer = s.substr(i, int_end - i);
	if (dot != std::string::npos) {
		size_t end = s.size();
		while (end > dot + 1 && s[end - 1] == '0') {
			end--;
		}
		c.fraction = s.substr(dot + 1, end - dot - 1);
	}
	if (c.integer.empty() && c.fraction.empty()) {
		c.negative = false;
	}
	return c;
}

//! Exact comparison of two canonical decimals (edi_decimal; the canonical form keeps it linear).
int CompareCanonical(const Canonical &a, const Canonical &b) {
	auto text = [](const Canonical &c) {
		return std::string(c.negative ? "-" : "") + (c.integer.empty() ? "0" : c.integer) +
		       (c.fraction.empty() ? "" : "." + c.fraction);
	};
	Decimal x, y;
	Decimal::Parse(text(a), x);
	Decimal::Parse(text(b), y);
	return Decimal::Compare(x, y);
}

//! A date, dateTime or gYear (already lexically valid) as seconds since 0001-01-01 (proleptic Gregorian),
//! in UTC when it has a timezone. The fraction of a second is kept as digits, so comparison stays exact.
struct Instant {
	bool timezone = false;
	Canonical seconds; // integer seconds and fraction
};

int64_t DaysFromCivil(int64_t y, int64_t m, int64_t d) {
	y -= m <= 2;
	const int64_t era = (y >= 0 ? y : y - 399) / 400;
	const int64_t yoe = y - era * 400;
	const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
	const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + doe;
}

Instant ToInstant(const std::string &s, Builtin kind) {
	Instant out;
	size_t i = 0;
	bool negative = false;
	if (i < s.size() && s[i] == '-') {
		negative = true;
		i++;
	}
	int64_t year = 0;
	while (i < s.size() && IsDigit(s[i])) {
		year = year * 10 + (s[i] - '0');
		i++;
	}
	if (negative) {
		year = 1 - year; // XSD 1.0 has no year 0: -0001 is astronomical year 0
	}
	int64_t month = 1, day = 1, h = 0, mi = 0, sec = 0;
	std::string frac;
	auto two = [&](size_t at) { return int64_t((s[at] - '0') * 10 + (s[at + 1] - '0')); };
	if (kind != Builtin::GYear) {
		month = two(i + 1);
		day = two(i + 4);
		i += 6;
		if (kind == Builtin::DateTime) {
			h = two(i + 1);
			mi = two(i + 4);
			sec = two(i + 7);
			i += 9;
			if (i < s.size() && s[i] == '.') {
				size_t j = ++i;
				while (i < s.size() && IsDigit(s[i])) {
					i++;
				}
				frac = s.substr(j, i - j);
			}
		}
	}
	int64_t tz_minutes = 0;
	if (i < s.size()) {
		out.timezone = true;
		if (s[i] != 'Z') {
			tz_minutes = two(i + 1) * 60 + two(i + 4);
			if (s[i] == '-') {
				tz_minutes = -tz_minutes;
			}
		}
	}
	int64_t total = (DaysFromCivil(year, month, day) * 86400) + h * 3600 + mi * 60 + sec - tz_minutes * 60;
	out.seconds = Canonicalize(std::to_string(total) + (frac.empty() ? "" : "." + frac));
	return out;
}

bool IsNumeric(Builtin b) {
	return b == Builtin::Decimal || b == Builtin::Integer || b == Builtin::Byte || b == Builtin::Int ||
	       b == Builtin::NonNegativeInteger;
}

//! -1, 0, 1, or 2 when undecided: a value with a timezone and one without that are equal as written
//! (libxml2 2.15 xmlSchemaCompareDates; the facet then fails).
int CompareValues(Builtin base, const std::string &a, const std::string &b) {
	if (IsNumeric(base)) {
		return CompareCanonical(Canonicalize(a), Canonicalize(b));
	}
	Instant x = ToInstant(a, base), y = ToInstant(b, base);
	int c = CompareCanonical(x.seconds, y.seconds);
	return (c == 0 && x.timezone != y.timezone) ? 2 : c;
}

//! Decodes the code point at s[i] and advances i; false on invalid UTF-8.
bool NextCodePoint(const std::string &s, size_t &i, uint32_t &cp) {
	unsigned char c = static_cast<unsigned char>(s[i]);
	size_t n;
	if (c < 0x80) {
		cp = c;
		i++;
		return true;
	} else if ((c >> 5) == 6) {
		n = 1;
		cp = c & 0x1F;
	} else if ((c >> 4) == 14) {
		n = 2;
		cp = c & 0x0F;
	} else if ((c >> 3) == 30) {
		n = 3;
		cp = c & 0x07;
	} else {
		return false;
	}
	if (s.size() - i <= n) {
		return false;
	}
	for (size_t k = 1; k <= n; k++) {
		unsigned char d = static_cast<unsigned char>(s[i + k]);
		if ((d & 0xC0) != 0x80) {
			return false;
		}
		cp = (cp << 6) | (d & 0x3F);
	}
	static const uint32_t min_cp[] = {0, 0x80, 0x800, 0x10000};
	if (cp < min_cp[n] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
		return false;
	}
	i += n + 1;
	return true;
}

bool CheckNCName(const std::string &s) {
	if (s.empty()) {
		return false;
	}
	for (size_t i = 0; i < s.size(); i++) {
		unsigned char c = static_cast<unsigned char>(s[i]);
		bool start = IsAlpha(static_cast<char>(c)) || c == '_' || c >= 0x80;
		bool rest = start || IsDigit(static_cast<char>(c)) || c == '.' || c == '-';
		if (i == 0 ? !start : !rest) {
			return false;
		}
	}
	return true;
}

bool CheckLanguage(const std::string &s) {
	size_t i = 0;
	size_t part = 0;
	while (i <= s.size()) {
		size_t j = i;
		while (j < s.size() && s[j] != '-') {
			bool ok = part == 0 ? IsAlpha(s[j]) : (IsAlpha(s[j]) || IsDigit(s[j]));
			if (!ok) {
				return false;
			}
			j++;
		}
		if (j == i || j - i > 8) {
			return false;
		}
		part++;
		if (j == s.size()) {
			return true;
		}
		i = j + 1;
	}
	return false;
}

//! Returns decoded length in octets, or -1 if not valid base64.
long long Base64Octets(const std::string &s) {
	size_t n = 0, pad = 0;
	char last = 0; // last data character
	for (char c : s) {
		if (IsXmlSpace(c)) {
			continue;
		}
		if (c == '=') {
			pad++;
		} else if (IsAlpha(c) || IsDigit(c) || c == '+' || c == '/') {
			if (pad) {
				return -1;
			}
			last = c;
		} else {
			return -1;
		}
		n++;
	}
	if (n % 4 != 0 || pad > 2) {
		return -1;
	}
	// the unused bits of the last data character must be zero
	if ((pad == 2 && !std::strchr("AQgw", last)) || (pad == 1 && !std::strchr("AEIMQUYcgkosw048", last))) {
		return -1;
	}
	return static_cast<long long>(n / 4 * 3) - static_cast<long long>(pad);
}

bool CheckAnyUri(const std::string &s) {
	for (unsigned char c : s) {
		if (c < 0x20 || c == 0x7f) {
			return false;
		}
	}
	return true;
}

const char *BuiltinName(Builtin b) {
	switch (b) {
	case Builtin::String:
		return "xs:string";
	case Builtin::NormalizedString:
		return "xs:normalizedString";
	case Builtin::Token:
		return "xs:token";
	case Builtin::Decimal:
		return "xs:decimal";
	case Builtin::Integer:
		return "xs:integer";
	case Builtin::Boolean:
		return "xs:boolean";
	case Builtin::Date:
		return "xs:date";
	case Builtin::DateTime:
		return "xs:dateTime";
	case Builtin::Time:
		return "xs:time";
	case Builtin::AnyURI:
		return "xs:anyURI";
	case Builtin::ID:
		return "xs:ID";
	case Builtin::Language:
		return "xs:language";
	case Builtin::Base64Binary:
		return "xs:base64Binary";
	case Builtin::Byte:
		return "xs:byte";
	case Builtin::Int:
		return "xs:int";
	case Builtin::NonNegativeInteger:
		return "xs:nonNegativeInteger";
	case Builtin::GYear:
		return "xs:gYear";
	}
	return "xs:string";
}

//! An xs:integer-derived built-in's value range (the lexical form is already an integer).
bool InIntegerRange(Builtin b, const std::string &v) {
	Canonical c = Canonicalize(v);
	switch (b) {
	case Builtin::Byte:
		return CompareCanonical(c, Canonicalize("-128")) >= 0 && CompareCanonical(c, Canonicalize("127")) <= 0;
	case Builtin::Int:
		return CompareCanonical(c, Canonicalize("-2147483648")) >= 0 &&
		       CompareCanonical(c, Canonicalize("2147483647")) <= 0;
	case Builtin::NonNegativeInteger:
		return !c.negative;
	default:
		return true;
	}
}

std::string Snip(const std::string &v) {
	return "'" + BoundedSnippet(v) + "'";
}

size_t CodePoints(const std::string &s) {
	size_t n = 0;
	for (unsigned char c : s) {
		n += (c & 0xC0) != 0x80;
	}
	return n;
}

// ---------------------------------------------------------------------------
// The validator
// ---------------------------------------------------------------------------
class Validator {
public:
	Validator(const XmlDocument &doc, const Schema &schema, ParseContext &ctx, const ValidateOptions &opts)
	    : doc_(doc), sch_(schema), ctx_(ctx), opts_(opts) {
		elem_cache_.resize(schema.complex_type_count);
		lax_cache_.resize(schema.complex_type_count);
		elem_cached_.assign(schema.complex_type_count, 0);
	}

	std::vector<Violation> Run() {
		const XmlNode &root = doc_.root;
		const RootDecl *decl = nullptr;
		for (uint32_t i = 0; i < sch_.root_count; i++) {
			const RootDecl &r = sch_.roots[i];
			if (Str(r.ns) == root.ns.str() && Str(r.name) == root.name) {
				decl = &r;
				break;
			}
		}
		frames_.push_back({&root, nullptr, 0});
		if (!decl) {
			Report("xsd.root", "root element " + BoundedSnippet(root.name) + " is not declared in schema " + sch_.id);
			return std::move(out_);
		}
		frames_.pop_back();
		Element(root, nullptr, 0, TypeRef {false, decl->complex_type}, 0);
		return std::move(out_);
	}

private:
	struct Frame {
		const XmlNode *node;
		const XmlNode *parent;
		size_t idx;
	};
	struct Attempt {
		uint32_t particle;
		bool required;
	};
	using Set = std::vector<uint32_t>;

	const char *Str(uint32_t i) const { return sch_.strings[i]; }

	// ----- reporting -----
	void Report(const char *rule, const std::string &msg, const std::string &suffix = std::string()) {
		if (stop_) {
			return;
		}
		std::string loc = Location() + suffix;
		if (out_.size() >= opts_.max_violations) {
			out_.push_back({"xsd.too_many_violations", loc,
			                "more than " + std::to_string(opts_.max_violations) + " violations; the rest is not reported"});
			stop_ = true;
			return;
		}
		out_.push_back({rule, std::move(loc), msg});
	}

	std::string Location() {
		std::string loc;
		for (const Frame &f : frames_) {
			loc += '/';
			loc += Step(f);
		}
		return loc;
	}

	std::string Step(const Frame &f) {
		size_t k = f.parent ? Ordinals(*f.parent)[f.idx] : 1;
		return QName(f.node->ns.str(), f.node->name) + "[" + std::to_string(k) + "]";
	}

	//! XPath positions of all children of `parent` (1-based among same-name siblings), O(children) once.
	const std::vector<uint32_t> &Ordinals(const XmlNode &parent) {
		auto it = ordinals_.find(&parent);
		if (it != ordinals_.end()) {
			return it->second;
		}
		std::vector<uint32_t> ord(parent.children.size());
		std::unordered_map<std::string, uint32_t> seen;
		std::string key;
		for (size_t i = 0; i < parent.children.size(); i++) {
			if ((i & 1023) == 1023) {
				ctx_.CheckCancel();
			}
			const XmlNode &c = parent.children[i];
			key.assign(c.ns.str());
			key += '\x01';
			key += c.name;
			ord[i] = ++seen[key];
		}
		return ordinals_.emplace(&parent, std::move(ord)).first->second;
	}

	const char *Prefix(const std::string &ns) {
		if (ns.empty()) {
			return "";
		}
		if (!walked_) {
			walked_ = true;
			Walk(doc_.root);
		}
		return PrefixOf(ns);
	}

	const char *PrefixOf(const std::string &ns) {
		struct Known {
			const char *uri;
			const char *prefix;
		};
		static const Known known[] = {
		    {ns::CII_RSM, "rsm"}, {ns::CII_RAM, "ram"}, {ns::CII_UDT, "udt"}, {ns::CII_QDT, "qdt"},
		    {ns::UBL_INVOICE, "ubl"}, {ns::UBL_CREDITNOTE, "ubl"}, {ns::UBL_CAC, "cac"}, {ns::UBL_CBC, "cbc"},
		    {ns::UBL_EXT, "ext"},
		    {"urn:oasis:names:specification:ubl:schema:xsd:QualifiedDataTypes-2", "qdt"},
		    {"urn:oasis:names:specification:ubl:schema:xsd:UnqualifiedDataTypes-2", "udt"},
		    {kXsiNs, "xsi"},
		};
		for (auto &k : known) {
			if (ns == k.uri) {
				return k.prefix;
			}
		}
		auto it = unknown_.find(ns);
		if (it == unknown_.end()) {
			// node-based map: the prefix strings never move
			it = unknown_.emplace(ns, "ns" + std::to_string(unknown_.size() + 1)).first;
		}
		return it->second.c_str();
	}

	//! Assign unknown-namespace prefixes in document order.
	void Walk(const XmlNode &root) {
		std::vector<const XmlNode *> stack {&root};
		while (!stack.empty()) {
			const XmlNode *n = stack.back();
			stack.pop_back();
			if ((++walked_nodes_ & 1023) == 0) {
				ctx_.CheckCancel();
			}
			PrefixOf(n->ns.str());
			for (auto &a : n->attrs) {
				if (!a.ns.empty()) {
					PrefixOf(a.ns.str());
				}
			}
			for (size_t i = n->children.size(); i-- > 0;) {
				stack.push_back(&n->children[i]);
			}
		}
	}

	//! Element and attribute names come from the document: cap them (a legitimate name is far shorter).
	static std::string Bounded(const std::string &name) {
		return name.size() <= kMaxName ? name : BoundedSnippet(name, kMaxName);
	}

	std::string QName(const std::string &ns, const std::string &local) {
		const char *p = Prefix(ns);
		return *p ? std::string(p) + ":" + Bounded(local) : Bounded(local);
	}

	// ----- simple types -----
	struct Finding {
		const char *rule = nullptr;
		std::string message;
	};

	const Facets *FacetsOf(const SimpleType &st) const {
		return st.facets == kNone ? nullptr : &sch_.facets[st.facets];
	}

	//! The fixed value of a simple type, or nullptr.
	const char *FixedOf(const SimpleType &st) const {
		const Facets *fx = FacetsOf(st);
		return fx && fx->fixed != kNone ? Str(fx->fixed) : nullptr;
	}

	//! Returns true if valid. On failure reports at the current location (+suffix).
	bool CheckSimple(const SimpleType &st, const std::string &raw, const std::string &suffix) {
		if (stop_) {
			return true;
		}
		Finding f;
		if (Verdict(st, raw, f)) {
			return true;
		}
		Report(f.rule, f.message, suffix);
		return false;
	}

	//! The facets in the documented order (edi_xsd.hpp); true if valid, else the first finding.
	bool Verdict(const SimpleType &st, const std::string &raw, Finding &f) {
		const Facets *fx = FacetsOf(st);
		if (fx && fx->member_count > 0) {
			bool any = false;
			for (uint32_t k = 0; k < fx->member_count && !any; k++) {
				Finding ignored;
				any = Verdict(sch_.simple_types[sch_.facet_lists[fx->member_first + k]], raw, ignored);
			}
			if (!any) {
				f = {"xsd.union", Snip(raw) + " is valid for none of the union's member types"};
				return false;
			}
			if (fx->fixed != kNone && raw != Str(fx->fixed)) {
				f = {"xsd.fixed", Snip(raw) + " differs from the fixed value '" + Str(fx->fixed) + "'"};
				return false;
			}
			return true;
		}
		WhiteSpace ws = fx ? fx->white_space : WhiteSpace::Builtin;
		if (ws == WhiteSpace::Builtin) {
			ws = st.base == Builtin::String             ? WhiteSpace::Preserve
			     : st.base == Builtin::NormalizedString ? WhiteSpace::Replace
			                                            : WhiteSpace::Collapse;
		}
		const std::string *v = &raw;
		std::string tmp;
		if (ws == WhiteSpace::Replace) {
			// TAB/CR/LF are spaces before the facets apply
			if (raw.find_first_of("\r\n\t") != std::string::npos) {
				tmp = raw;
				for (char &c : tmp) {
					if (c == '\r' || c == '\n' || c == '\t') {
						c = ' ';
					}
				}
				v = &tmp;
			}
		} else if (ws == WhiteSpace::Collapse && !IsCollapsed(raw)) {
			tmp = Collapse(raw);
			v = &tmp;
		}
		bool ok = true;
		long long octets = -1;
		switch (st.base) {
		case Builtin::String:
		case Builtin::NormalizedString:
		case Builtin::Token:
			break;
		case Builtin::Decimal:
			ok = CheckDecimal(*v);
			break;
		case Builtin::Integer:
			ok = CheckInteger(*v);
			break;
		case Builtin::Byte:
		case Builtin::Int:
		case Builtin::NonNegativeInteger:
			ok = CheckInteger(*v) && InIntegerRange(st.base, *v);
			break;
		case Builtin::Boolean:
			ok = *v == "true" || *v == "false" || *v == "1" || *v == "0";
			break;
		case Builtin::Date:
			ok = CheckDate(*v);
			break;
		case Builtin::DateTime:
			ok = CheckDateTime(*v);
			break;
		case Builtin::Time:
			ok = CheckTime(*v);
			break;
		case Builtin::GYear:
			ok = CheckGYear(*v);
			break;
		case Builtin::AnyURI:
			ok = CheckAnyUri(*v);
			break;
		case Builtin::ID:
			ok = CheckNCName(*v);
			break;
		case Builtin::Language:
			ok = CheckLanguage(*v);
			break;
		case Builtin::Base64Binary:
			octets = Base64Octets(*v);
			ok = octets >= 0;
			break;
		}
		if (!ok) {
			f = {"xsd.datatype", Snip(*v) + " is not a valid " + BuiltinName(st.base)};
			return false;
		}
		if (st.min_length >= 0 || st.max_length >= 0) {
			long long len = st.base == Builtin::Base64Binary ? octets : static_cast<long long>(CodePoints(*v));
			if (st.min_length >= 0 && len < st.min_length) {
				f = {"xsd.length", Snip(*v) + " has length " + std::to_string(len) + ", minimum is " +
				                       std::to_string(st.min_length)};
				return false;
			}
			if (st.max_length >= 0 && len > st.max_length) {
				f = {"xsd.length", Snip(*v) + " has length " + std::to_string(len) + ", maximum is " +
				                       std::to_string(st.max_length)};
				return false;
			}
		}
		for (uint32_t k = 0; fx && k < fx->pattern_count; k++) {
			uint32_t r = sch_.facet_lists[fx->pattern_first + k];
			if (!RegexMatches(sch_, r, *v)) {
				f = {"xsd.pattern", Snip(*v) + " does not match the pattern " + BoundedSnippet(Str(sch_.regexes[r].source))};
				return false;
			}
		}
		if (st.enum_first != kNone && st.enum_count > 0) {
			bool numeric = IsNumeric(st.base);
			Canonical cv = numeric ? Canonicalize(*v) : Canonical();
			for (uint32_t i = 0; i < st.enum_count; i++) {
				const char *e = Str(sch_.enum_values[st.enum_first + i]);
				// numeric built-ins compare values ("03" is 3); the enumeration values are integers
				if (numeric ? (CheckDecimal(e) && CompareCanonical(cv, Canonicalize(e)) == 0) : *v == e) {
					goto enum_ok;
				}
			}
			{
				std::string list;
				for (uint32_t i = 0; i < st.enum_count && i < 5; i++) {
					list += (i ? ", " : "");
					list += Str(sch_.enum_values[st.enum_first + i]);
				}
				if (st.enum_count > 5) {
					list += ", ...";
				}
				f = {"xsd.enumeration", Snip(*v) + " is not one of " + list};
				return false;
			}
		enum_ok:;
		}
		if (!fx) {
			return true;
		}
		struct Bound {
			uint32_t value;
			bool ok_less, ok_equal, ok_greater;
			const char *what;
		};
		const Bound bounds[] = {{fx->min_inclusive, false, true, true, "minimum"},
		                        {fx->max_inclusive, true, true, false, "maximum"},
		                        {fx->min_exclusive, false, false, true, "exclusive minimum"},
		                        {fx->max_exclusive, true, false, false, "exclusive maximum"}};
		for (const Bound &b : bounds) {
			if (b.value == kNone) {
				continue;
			}
			int c = CompareValues(st.base, *v, Str(b.value));
			bool fine = (c == -1 && b.ok_less) || (c == 0 && b.ok_equal) || (c == 1 && b.ok_greater);
			if (!fine) {
				f = {"xsd.range", Snip(*v) + " is outside the " + b.what + " '" + Str(b.value) + "'"};
				return false;
			}
		}
		if (fx->total_digits >= 0 || fx->fraction_digits >= 0) {
			Canonical c = Canonicalize(*v);
			size_t total = std::max<size_t>(1, c.integer.size() + c.fraction.size());
			if (fx->total_digits >= 0 && total > size_t(fx->total_digits)) {
				f = {"xsd.digits", Snip(*v) + " has " + std::to_string(total) + " digits, at most " +
				                       std::to_string(fx->total_digits) + " are allowed"};
				return false;
			}
			if (fx->fraction_digits >= 0 && c.fraction.size() > size_t(fx->fraction_digits)) {
				f = {"xsd.digits", Snip(*v) + " has " + std::to_string(c.fraction.size()) +
				                       " fraction digits, at most " + std::to_string(fx->fraction_digits) +
				                       " are allowed"};
				return false;
			}
		}
		if (fx->fixed != kNone) {
			const char *fixed = Str(fx->fixed);
			bool same = IsNumeric(st.base) ? CompareCanonical(Canonicalize(*v), Canonicalize(fixed)) == 0 : *v == fixed;
			if (!same) {
				f = {"xsd.fixed", Snip(*v) + " differs from the fixed value '" + std::string(fixed) + "'"};
				return false;
			}
		}
		return true;
	}

	static bool HasText(const std::string &s) {
		for (char c : s) {
			if (!IsXmlSpace(c)) {
				return true;
			}
		}
		return false;
	}

	// ----- attributes -----
	void Attributes(const XmlNode &n, uint32_t first, uint32_t count, bool any_attr) {
		for (const XmlAttr &a : n.attrs) {
			if (a.ns == kXsiNs && (a.name == "schemaLocation" || a.name == "noNamespaceSchemaLocation")) {
				continue; // hints only; xsi:nil (nothing here is nillable) and xsi:type are reported below
			}
			const AttrDecl *decl = nullptr;
			for (uint32_t i = 0; i < count; i++) {
				const AttrDecl &d = sch_.attrs[first + i];
				if (Str(d.name) == a.name && Str(d.ns) == a.ns.str()) {
					decl = &d;
					break;
				}
			}
			std::string suffix = "/@" + (a.ns.empty() ? Bounded(a.name) : QName(a.ns.str(), a.name));
			if (decl) {
				CheckSimple(sch_.simple_types[decl->simple_type], a.value, suffix);
			} else if (!any_attr) {
				Report("xsd.attribute_unexpected", "unexpected attribute " + (a.ns.empty() ? Bounded(a.name) : QName(a.ns.str(), a.name)), suffix);
			}
		}
		for (uint32_t i = 0; i < count; i++) {
			const AttrDecl &d = sch_.attrs[first + i];
			if (!d.required) {
				continue;
			}
			bool found = false;
			for (const XmlAttr &a : n.attrs) {
				if (Str(d.name) == a.name && Str(d.ns) == a.ns.str()) {
					found = true;
					break;
				}
			}
			if (!found) {
				Report("xsd.attribute_missing", "attribute " + std::string(Str(d.name)) + " is required");
			}
		}
	}

	// ----- content model matcher -----
	bool Matches(const Particle &p, const XmlNode &c) const {
		if (p.kind == ParticleKind::Element) {
			return c.name == Str(p.name) && c.ns.str() == Str(p.ns);
		}
		if (p.any_ns == AnyNs::Any) {
			return true;
		}
		return !c.ns.empty() && c.ns.str() != Str(p.target_ns);
	}

	static Set Union(const Set &a, const Set &b) {
		if (a.empty()) {
			return b;
		}
		if (b.empty()) {
			return a;
		}
		Set r;
		r.reserve(a.size() + b.size());
		std::set_union(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(r));
		return r;
	}

	void Reached(size_t pos) {
		if (pos > far_) {
			far_ = pos;
			attempts_.clear();
		}
	}

	void Record(size_t pos, uint32_t particle, bool req) {
		Reached(pos);
		if (pos != far_ || attempts_.size() >= 256) {
			return;
		}
		for (auto &a : attempts_) {
			if (a.particle == particle) {
				a.required = a.required || req;
				return;
			}
		}
		attempts_.push_back({particle, req});
	}

	//! One occurrence of particle `pi` from each start position in S: the set of end positions.
	Set Once(uint32_t pi, const Set &S, bool req) {
		const Particle &p = sch_.particles[pi];
		Set out;
		switch (p.kind) {
		case ParticleKind::Element:
		case ParticleKind::Any:
			for (uint32_t i : S) {
				Record(i, pi, req);
				if (i < children_->size() && Matches(p, (*children_)[i])) {
					out.push_back(i + 1);
					Reached(i + 1);
				}
			}
			break;
		case ParticleKind::Sequence: {
			Set cur = S;
			for (uint32_t k = 0; k < p.child_count && !cur.empty(); k++) {
				cur = Match(sch_.particle_children[p.first_child + k], cur, req);
			}
			return cur;
		}
		case ParticleKind::Choice:
			for (uint32_t k = 0; k < p.child_count; k++) {
				out = Union(out, Match(sch_.particle_children[p.first_child + k], S, req));
			}
			break;
		}
		return out;
	}

	//! The particle with its own occurrence bounds applied.
	Set Match(uint32_t pi, const Set &S, bool req) {
		const Particle &p = sch_.particles[pi];
		bool r = req && p.min_occurs >= 1;
		Set res;
		if (S.empty()) {
			return res;
		}
		if (p.min_occurs == 0) {
			res = S;
		}
		Set cur = S;
		const uint64_t n = children_->size();
		for (uint64_t count = 1; p.max_occurs == kUnbounded || count <= p.max_occurs; ++count) {
			Set next = Once(pi, cur, r);
			if (next.empty()) {
				break;
			}
			if (count >= p.min_occurs) {
				// Each occurrence usually ends strictly after everything reached so far: append
				// instead of merging, so n repetitions stay O(n) instead of O(n^2).
				if (res.empty() || next.front() > res.back()) {
					res.insert(res.end(), next.begin(), next.end());
				} else {
					res = Union(res, next);
				}
			}
			if (next == cur) { // no progress: every further iteration gives the same set
				if (count < p.min_occurs) {
					res = Union(res, next);
				}
				break;
			}
			cur = std::move(next);
			if (count > static_cast<uint64_t>(p.min_occurs) + n + 1) {
				break;
			}
		}
		return res;
	}

	std::string ParticleName(const Particle &p) {
		if (p.kind == ParticleKind::Element) {
			return QName(Str(p.ns), Str(p.name));
		}
		return p.any_ns == AnyNs::Any ? "any element" : "any element from another namespace";
	}

	const std::vector<uint32_t> &DeclaredElements(uint32_t ct) {
		if (!elem_cached_[ct]) {
			elem_cached_[ct] = 1;
			std::vector<uint32_t> &list = elem_cache_[ct];
			if (sch_.complex_types[ct].content != kNone) {
				std::vector<uint32_t> stack {sch_.complex_types[ct].content};
				while (!stack.empty()) {
					uint32_t pi = stack.back();
					stack.pop_back();
					const Particle &p = sch_.particles[pi];
					if (p.kind == ParticleKind::Element) {
						list.push_back(pi);
					} else if (p.kind == ParticleKind::Any) {
						if (p.lax) {
							lax_cache_[ct].push_back(pi);
						}
					} else {
						for (uint32_t k = p.child_count; k-- > 0;) {
							stack.push_back(sch_.particle_children[p.first_child + k]);
						}
					}
				}
			}
		}
		return elem_cache_[ct];
	}

	// Reports at most one content-model violation for `n`.
	void ContentModel(const XmlNode &n, const ComplexType &ct) {
		const std::vector<XmlNode> &ch = n.children;
		if (ct.content == kNone) {
			if (!ch.empty()) {
				ReportChild(n, 0, "xsd.unexpected_element",
				            "unexpected " + QName(ch[0].ns.str(), ch[0].name) + "; no child elements are allowed here");
			}
			return;
		}
		children_ = &ch;
		far_ = 0;
		attempts_.clear();
		Set start {0};
		Set fin = Match(ct.content, start, true);
		bool ok = std::binary_search(fin.begin(), fin.end(), static_cast<uint32_t>(ch.size()));
		if (ok) {
			return;
		}
		std::vector<Attempt> att = attempts_;
		size_t far = far_;
		if (far < ch.size()) {
			const XmlNode &c = ch[far];
			std::string name = QName(c.ns.str(), c.name);
			bool declared = false;
			for (uint32_t pi : DeclaredElements(static_cast<uint32_t>(&ct - sch_.complex_types))) {
				if (Matches(sch_.particles[pi], c)) {
					declared = true;
					break;
				}
			}
			bool in_first = false;
			for (auto &a : att) {
				in_first |= Matches(sch_.particles[a.particle], c);
			}
			if (declared && !in_first && far > 0 && ch[far - 1].name == c.name && ch[far - 1].ns == c.ns) {
				ReportChild(n, far, "xsd.too_many", name + " occurs more often than allowed");
				return;
			}
			std::string msg = "unexpected " + name;
			if (!att.empty()) {
				msg += "; expected ";
				size_t shown = std::min<size_t>(att.size(), 5);
				msg += shown > 1 ? "one of " : "";
				for (size_t i = 0; i < shown; i++) {
					msg += (i ? ", " : "") + ParticleName(sch_.particles[att[i].particle]);
				}
				if (att.size() > shown) {
					msg += ", ...";
				}
			}
			ReportChild(n, far, "xsd.unexpected_element", msg);
			return;
		}
		// everything consumed but the model is incomplete
		std::vector<const Attempt *> pick;
		for (auto &a : att) {
			if (a.required) {
				pick.push_back(&a);
			}
		}
		if (pick.empty()) {
			for (auto &a : att) {
				pick.push_back(&a);
			}
		}
		std::string msg;
		if (pick.empty()) {
			msg = "required element is missing";
		} else {
			size_t shown = std::min<size_t>(pick.size(), 5);
			for (size_t i = 0; i < shown; i++) {
				msg += (i ? ", " : "") + ParticleName(sch_.particles[pick[i]->particle]);
			}
			msg = shown > 1 ? "one of " + msg + " is required here" : msg + " is required here";
		}
		Report("xsd.missing_element", msg);
	}

	void ReportChild(const XmlNode &parent, size_t idx, const char *rule, const std::string &msg) {
		if (stop_) {
			return;
		}
		frames_.push_back({&parent.children[idx], &parent, idx});
		Report(rule, msg);
		frames_.pop_back();
	}

	// ----- elements -----
	void Element(const XmlNode &n, const XmlNode *parent, size_t idx, TypeRef type, uint32_t depth) {
		if (stop_) {
			return;
		}
		if ((++count_ & 1023) == 0) {
			ctx_.CheckCancel();
		}
		if (depth > ctx_.limits().max_depth + kDepthSlack) {
			ThrowLimit("limit.depth", "element nesting too deep for validation");
		}
		frames_.push_back({&n, parent, idx});
		if (type.simple) {
			Attributes(n, 0, 0, false);
			if (!n.children.empty()) {
				ReportChild(n, 0, "xsd.unexpected_element",
				            "unexpected " + QName(n.children[0].ns.str(), n.children[0].name) +
				                "; this element has a simple type and no child elements");
			}
			const SimpleType &st = sch_.simple_types[type.index];
			const char *fixed = FixedOf(st);
			// an empty element takes its fixed value (XSD 3.3.4); no text at all, not whitespace
			CheckSimple(st, fixed && n.text.empty() ? std::string(fixed) : n.text, "");
			frames_.pop_back();
			return;
		}
		const ComplexType &ct = sch_.complex_types[type.index];
		Attributes(n, ct.attr_first, ct.attr_count, ct.any_attribute);
		if (ct.simple_content) {
			if (!n.children.empty()) {
				ReportChild(n, 0, "xsd.unexpected_element",
				            "unexpected " + QName(n.children[0].ns.str(), n.children[0].name) +
				                "; this element has text content only");
			}
			CheckSimple(sch_.simple_types[ct.text_type], n.text, "");
			frames_.pop_back();
			return;
		}
		if (!ct.mixed && HasText(n.text)) {
			Report("xsd.text", "text is not allowed here (element-only content)");
		}
		ContentModel(n, ct);
		if (ct.content != kNone && !n.children.empty()) {
			const std::vector<uint32_t> &decls = DeclaredElements(type.index);
			const std::vector<uint32_t> &lax = lax_cache_[type.index];
			for (size_t i = 0; i < n.children.size() && !stop_; i++) {
				const XmlNode &c = n.children[i];
				bool done = false;
				for (uint32_t pi : decls) {
					const Particle &p = sch_.particles[pi];
					if (Matches(p, c)) {
						Element(c, &n, i, p.type, depth + 1);
						done = true;
						break;
					}
				}
				for (size_t k = 0; !done && k < lax.size(); k++) {
					if (Matches(sch_.particles[lax[k]], c)) {
						Lax(c, &n, i, depth + 1);
						done = true;
					}
				}
			}
		}
		frames_.pop_back();
	}

	//! An element matched by a lax wildcard: strict against its global declaration if there is one;
	//! otherwise unchecked itself, with its children processed laxly (libxml2 does the same).
	void Lax(const XmlNode &n, const XmlNode *parent, size_t idx, uint32_t depth) {
		if (stop_) {
			return;
		}
		if (const GlobalDecl *g = FindGlobal(n)) {
			Element(n, parent, idx, g->type, depth);
			return;
		}
		if ((++count_ & 1023) == 0) {
			ctx_.CheckCancel();
		}
		if (depth > ctx_.limits().max_depth + kDepthSlack) {
			ThrowLimit("limit.depth", "element nesting too deep for validation");
		}
		frames_.push_back({&n, parent, idx});
		for (size_t i = 0; i < n.children.size() && !stop_; i++) {
			Lax(n.children[i], &n, i, depth + 1);
		}
		frames_.pop_back();
	}

	const GlobalDecl *FindGlobal(const XmlNode &n) const {
		const std::string ns = n.ns.str();
		const GlobalDecl *lo = sch_.globals, *hi = sch_.globals + sch_.global_count;
		while (lo < hi) {
			const GlobalDecl *mid = lo + (hi - lo) / 2;
			int c = std::strcmp(Str(mid->ns), ns.c_str());
			if (c == 0) {
				c = std::strcmp(Str(mid->name), n.name.c_str());
			}
			if (c == 0) {
				return mid;
			}
			if (c < 0) {
				lo = mid + 1;
			} else {
				hi = mid;
			}
		}
		return nullptr;
	}

	const XmlDocument &doc_;
	const Schema &sch_;
	ParseContext &ctx_;
	ValidateOptions opts_;
	std::vector<Violation> out_;
	std::vector<Frame> frames_;
	bool stop_ = false;
	uint64_t count_ = 0;

	// matcher state (valid during one ContentModel call)
	const std::vector<XmlNode> *children_ = nullptr;
	size_t far_ = 0;
	std::vector<Attempt> attempts_;

	std::vector<std::vector<uint32_t>> elem_cache_;
	std::vector<std::vector<uint32_t>> lax_cache_; // per complex type: its lax wildcard particles
	std::vector<char> elem_cached_;

	static constexpr size_t kMaxName = 128;
	// the parser already enforces max_depth; the slack only guards against a table cycle
	static constexpr uint32_t kDepthSlack = 8;
	bool walked_ = false;
	uint64_t walked_nodes_ = 0;
	std::unordered_map<std::string, std::string> unknown_;
	// same-name ordinals of a parent's children, computed once per parent that gets a report
	std::unordered_map<const XmlNode *, std::vector<uint32_t>> ordinals_;
};

} // namespace

bool RegexMatches(const Schema &schema, uint32_t index, const std::string &utf8) {
	const Regex &r = schema.regexes[index];
	const RegexInst *prog = schema.regex_insts + r.first_inst;
	const uint32_t n = r.inst_count;
	// Thompson simulation: the set of live states per code point, epsilon closure with an explicit stack
	std::vector<uint32_t> cur, next, stack;
	std::vector<uint32_t> mark(n, 0);
	uint32_t gen = 1;
	cur.reserve(n);
	next.reserve(n);
	auto add = [&](std::vector<uint32_t> &list, uint32_t pc0) {
		stack.push_back(pc0);
		while (!stack.empty()) {
			uint32_t pc = stack.back();
			stack.pop_back();
			if (pc >= n || mark[pc] == gen) {
				continue;
			}
			mark[pc] = gen;
			const RegexInst &in = prog[pc];
			if (in.op == RegexOp::Split) {
				stack.push_back(in.y);
				stack.push_back(in.x);
			} else if (in.op == RegexOp::Jump) {
				stack.push_back(in.x);
			} else {
				list.push_back(pc);
			}
		}
	};
	add(cur, 0);
	for (size_t i = 0; i < utf8.size();) {
		uint32_t cp;
		if (!NextCodePoint(utf8, i, cp)) {
			return false;
		}
		gen++;
		next.clear();
		for (uint32_t pc : cur) {
			const RegexInst &in = prog[pc];
			if (in.op != RegexOp::Class) {
				continue;
			}
			const RegexRange *lo = schema.regex_ranges + in.x, *hi = lo + in.y;
			const RegexRange *it = std::upper_bound(lo, hi, cp, [](uint32_t c, const RegexRange &rr) { return c < rr.lo; });
			if (it != lo && cp <= (it - 1)->hi) {
				add(next, pc + 1);
			}
		}
		cur.swap(next);
		if (cur.empty()) {
			return false;
		}
	}
	for (uint32_t pc : cur) {
		if (prog[pc].op == RegexOp::Match) {
			return true;
		}
	}
	return false;
}

std::vector<Violation> Validate(const XmlDocument &doc, const Schema &schema, ParseContext &ctx,
                                const ValidateOptions &opts) {
	Validator v(doc, schema, ctx, opts);
	return v.Run();
}

} // namespace xsd
} // namespace edi
