// Byte-faithful XML parse and C14N for signatures (ADR 0009 decision 13). See edi_c14n.hpp.
//
// Two passes. A byte scanner checks what pugixml does not (UTF-8 and XML Char, references, '<' in attribute values,
// "]]>" in text, one document element, no DOCTYPE, the XML declaration's encoding, matching tags), counts every node
// kind and the depth against the budgets before the tree is built, and records the document element's offsets.
// Then pugixml builds the tree with EOL and attribute-value normalisation, the tree is cross-checked against the
// scan, and a namespace pass resolves and checks every prefix and every attribute's expanded name.

#include "edi_c14n.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <set>

namespace edi {

namespace {

const char *const kXmlNs = "http://www.w3.org/XML/1998/namespace";
const char *const kXmlnsNs = "http://www.w3.org/2000/xmlns/";

[[noreturn]] void Malformed(const std::string &m) {
	throw C14nError(C14nError::Kind::Malformed, m);
}
[[noreturn]] void Limit(const std::string &m) {
	throw C14nError(C14nError::Kind::Limit, m);
}

bool IsXmlChar(uint32_t c) {
	return c == 0x9 || c == 0xA || c == 0xD || (c >= 0x20 && c <= 0xD7FF) || (c >= 0xE000 && c <= 0xFFFD) ||
	       (c >= 0x10000 && c <= 0x10FFFF);
}

//! Strict UTF-8 decoding of the whole input; every code point must be an XML Char.
void CheckUtf8Chars(const uint8_t *s, size_t n, const ParseContext *ctx) {
	size_t i = 0;
	size_t next_poll = 1u << 20;
	while (i < n) {
		if (i >= next_poll) {
			next_poll += 1u << 20;
			if (ctx) {
				ctx->CheckCancel();
			}
		}
		uint8_t b = s[i];
		uint32_t c;
		size_t len;
		if (b < 0x80) {
			c = b;
			len = 1;
		} else if (b >= 0xC2 && b <= 0xDF) {
			c = b & 0x1F;
			len = 2;
		} else if (b >= 0xE0 && b <= 0xEF) {
			c = b & 0x0F;
			len = 3;
		} else if (b >= 0xF0 && b <= 0xF4) {
			c = b & 0x07;
			len = 4;
		} else {
			Malformed("input is not UTF-8 (byte offset " + std::to_string(i) + ")");
		}
		if (i + len > n) {
			Malformed("input is not UTF-8 (truncated sequence at the end)");
		}
		for (size_t k = 1; k < len; k++) {
			if ((s[i + k] & 0xC0) != 0x80) {
				Malformed("input is not UTF-8 (byte offset " + std::to_string(i) + ")");
			}
			c = (c << 6) | (s[i + k] & 0x3F);
		}
		if ((len == 3 && c < 0x800) || (len == 4 && (c < 0x10000 || c > 0x10FFFF)) || (c >= 0xD800 && c <= 0xDFFF)) {
			Malformed("input is not UTF-8 (byte offset " + std::to_string(i) + ")");
		}
		if (!IsXmlChar(c)) {
			Malformed("a character that XML 1.0 does not allow (byte offset " + std::to_string(i) + ")");
		}
		i += len;
	}
}

bool IsWs(uint8_t c) {
	return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}
bool IsNameStart(uint8_t c) {
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == ':' || c >= 0x80;
}
bool IsNameChar(uint8_t c) {
	return IsNameStart(c) || (c >= '0' && c <= '9') || c == '-' || c == '.';
}

struct Scanner {
	Scanner(const uint8_t *s_, size_t n_, const C14nLimits &l, const ParseContext *c) : s(s_), n(n_), lim(l), ctx(c) {}
	const uint8_t *s;
	size_t n;
	const C14nLimits &lim;
	const ParseContext *ctx;
	uint64_t nodes = 0;
	uint64_t elements = 0;
	size_t root_start = 0, root_end = 0;
	bool root_empty = false;
	std::string root_name;

	void Count() {
		nodes++;
		if (nodes > lim.max_nodes) {
			Limit("more than " + std::to_string(lim.max_nodes) + " nodes");
		}
		if ((nodes & 0x3FFF) == 0 && ctx) {
			ctx->CheckCancel();
		}
	}
	bool At(size_t i, const char *lit) const {
		size_t l = std::strlen(lit);
		return i + l <= n && std::memcmp(s + i, lit, l) == 0;
	}
	size_t Find(size_t from, const char *lit) const {
		size_t l = std::strlen(lit);
		for (size_t i = from; i + l <= n; i++) {
			if (s[i] == (uint8_t)lit[0] && std::memcmp(s + i, lit, l) == 0) {
				return i;
			}
		}
		return std::string::npos;
	}
	size_t Name(size_t i) const {
		if (i >= n || !IsNameStart(s[i])) {
			Malformed("a name expected at byte offset " + std::to_string(i));
		}
		while (i < n && IsNameChar(s[i])) {
			i++;
		}
		return i;
	}
	//! A reference starting at s[i] == '&'; returns the offset after its ';'.
	size_t Ref(size_t i) const {
		size_t j = i + 1;
		if (j < n && s[j] == '#') {
			j++;
			uint32_t v = 0;
			bool hex = j < n && s[j] == 'x';
			if (hex) {
				j++;
			}
			size_t digits = 0;
			while (j < n && s[j] != ';') {
				uint8_t c = s[j];
				int d = (c >= '0' && c <= '9')            ? c - '0'
				        : (hex && c >= 'a' && c <= 'f') ? c - 'a' + 10
				        : (hex && c >= 'A' && c <= 'F') ? c - 'A' + 10
				                                        : -1;
				if (d < 0 || ++digits > 8) {
					Malformed("a malformed character reference at byte offset " + std::to_string(i));
				}
				v = v * (hex ? 16 : 10) + (uint32_t)d;
				j++;
			}
			if (j >= n || digits == 0 || !IsXmlChar(v)) {
				Malformed("a character reference to a character XML 1.0 does not allow at byte offset " +
				          std::to_string(i));
			}
			return j + 1;
		}
		for (const char *e : {"amp;", "lt;", "gt;", "apos;", "quot;"}) {
			if (At(j, e)) {
				return j + std::strlen(e);
			}
		}
		Malformed("an undeclared entity reference at byte offset " + std::to_string(i));
	}

	static void Declaration(const std::string &d) {
		// XMLDecl ::= '<?xml' VersionInfo EncodingDecl? SDDecl? S? '?>' (XML 1.0 [23]), exactly in this order and
		// with nothing else; XML 1.0 in UTF-8 only. `d` is everything between "<?xml" and "?>".
		size_t p = 0;
		auto bad = [] { Malformed("a malformed XML declaration"); };
		// [S name Eq quoted-value] at p, if the next pseudo-attribute is `name`
		auto pseudo = [&](const char *name, std::string &out) -> bool {
			size_t q = p;
			while (q < d.size() && IsWs((uint8_t)d[q])) {
				q++;
			}
			size_t len = std::strlen(name);
			if (q == p || d.compare(q, len, name) != 0) {
				return false;
			}
			q += len;
			while (q < d.size() && IsWs((uint8_t)d[q])) {
				q++;
			}
			if (q >= d.size() || d[q] != '=') {
				bad();
			}
			q++;
			while (q < d.size() && IsWs((uint8_t)d[q])) {
				q++;
			}
			if (q >= d.size() || (d[q] != '"' && d[q] != '\'')) {
				bad();
			}
			auto e = d.find(d[q], q + 1);
			if (e == std::string::npos) {
				bad();
			}
			out = d.substr(q + 1, e - q - 1);
			p = e + 1;
			return true;
		};
		std::string v;
		if (!pseudo("version", v) || v != "1.0") {
			Malformed("only XML 1.0 is accepted");
		}
		if (pseudo("encoding", v)) {
			std::transform(v.begin(), v.end(), v.begin(), [](char c) { return (char)std::tolower((unsigned char)c); });
			if (v != "utf-8") {
				Malformed("input must be UTF-8 (the XML declaration names another encoding)");
			}
		}
		if (pseudo("standalone", v) && v != "yes" && v != "no") {
			bad();
		}
		while (p < d.size() && IsWs((uint8_t)d[p])) {
			p++;
		}
		if (p != d.size()) {
			bad(); // an unknown or misplaced pseudo-attribute, or stray characters
		}
	}

	void Run() {
		size_t i = 0;
		if (At(0, "\xEF\xBB\xBF")) {
			i = 3;
		}
		if (At(i, "<?xml") && i + 5 < n && IsWs(s[i + 5])) {
			size_t e = Find(i, "?>");
			if (e == std::string::npos) {
				Malformed("an unterminated XML declaration");
			}
			Declaration(std::string(reinterpret_cast<const char *>(s + i + 5), e - i - 5));
			i = e + 2;
		}
		std::vector<std::pair<size_t, size_t>> stack; // name offset, length
		bool seen_root = false, root_closed = false;
		size_t next_poll = 64u << 10;
		while (i < n) {
			if (i >= next_poll) {
				next_poll = i + (64u << 10);
				if (ctx) {
					ctx->CheckCancel();
				}
			}
			if (s[i] != '<') {
				size_t e = i;
				while (e < n && s[e] != '<') {
					e++;
				}
				if (stack.empty()) {
					for (size_t k = i; k < e; k++) {
						if (!IsWs(s[k])) {
							Malformed("text outside the document element");
						}
					}
				} else {
					for (size_t k = i; k < e; k++) {
						if (s[k] == '&') {
							k = Ref(k) - 1;
						} else if (s[k] == '>' && k >= i + 2 && s[k - 1] == ']' && s[k - 2] == ']') {
							Malformed("']]>' in text");
						}
					}
					Count();
				}
				i = e;
				continue;
			}
			if (At(i, "<?")) {
				size_t e = Find(i + 2, "?>");
				if (e == std::string::npos) {
					Malformed("an unterminated processing instruction");
				}
				size_t t = Name(i + 2);
				if (t != e && !IsWs(s[t])) {
					Malformed("a malformed processing instruction target");
				}
				std::string target(reinterpret_cast<const char *>(s + i + 2), t - i - 2);
				std::string lower = target;
				std::transform(lower.begin(), lower.end(), lower.begin(),
				               [](char c) { return (char)std::tolower((unsigned char)c); });
				if (lower == "xml" || target.find(':') != std::string::npos) {
					Malformed("a processing instruction named xml, or with a colon");
				}
				Count();
				i = e + 2;
				continue;
			}
			if (At(i, "<!--")) {
				size_t e = Find(i + 4, "--");
				if (e == std::string::npos || !At(e, "-->")) {
					Malformed("a malformed comment ('--' inside, or unterminated)");
				}
				Count();
				i = e + 3;
				continue;
			}
			if (At(i, "<![CDATA[")) {
				if (stack.empty()) {
					Malformed("a CDATA section outside the document element");
				}
				size_t e = Find(i + 9, "]]>");
				if (e == std::string::npos) {
					Malformed("an unterminated CDATA section");
				}
				Count();
				i = e + 3;
				continue;
			}
			if (At(i, "<!")) {
				Malformed(At(i, "<!DOCTYPE") ? "XML with a DOCTYPE declaration is refused"
				                             : "a markup declaration outside a DTD");
			}
			if (At(i, "</")) {
				size_t ne = Name(i + 2);
				size_t j = ne;
				while (j < n && IsWs(s[j])) {
					j++;
				}
				if (j >= n || s[j] != '>' || stack.empty()) {
					Malformed("a malformed end tag at byte offset " + std::to_string(i));
				}
				auto top = stack.back();
				if (top.second != ne - i - 2 || std::memcmp(s + top.first, s + i + 2, top.second) != 0) {
					Malformed("an end tag that does not match its start tag at byte offset " + std::to_string(i));
				}
				stack.pop_back();
				if (stack.empty()) {
					root_end = i;
					root_closed = true;
				}
				i = j + 1;
				continue;
			}
			// a start tag
			if (stack.empty() && seen_root) {
				Malformed("more than one document element");
			}
			size_t tag = i;
			size_t ne = Name(i + 1);
			Count();
			elements++;
			size_t j = ne;
			bool empty = false;
			for (;;) {
				size_t ws = j;
				while (j < n && IsWs(s[j])) {
					j++;
				}
				if (j >= n) {
					Malformed("an unterminated start tag at byte offset " + std::to_string(tag));
				}
				if (s[j] == '>') {
					j++;
					break;
				}
				if (s[j] == '/' && j + 1 < n && s[j + 1] == '>') {
					empty = true;
					break;
				}
				if (j == ws) {
					Malformed("attributes must be separated by white space (byte offset " + std::to_string(j) + ")");
				}
				j = Name(j);
				while (j < n && IsWs(s[j])) {
					j++;
				}
				if (j >= n || s[j] != '=') {
					Malformed("an attribute without '=' at byte offset " + std::to_string(j));
				}
				j++;
				while (j < n && IsWs(s[j])) {
					j++;
				}
				if (j >= n || (s[j] != '"' && s[j] != '\'')) {
					Malformed("an unquoted attribute value at byte offset " + std::to_string(j));
				}
				uint8_t q = s[j++];
				while (j < n && s[j] != q) {
					if (s[j] == '<') {
						Malformed("'<' in an attribute value at byte offset " + std::to_string(j));
					}
					j = s[j] == '&' ? Ref(j) : j + 1;
				}
				if (j >= n) {
					Malformed("an unterminated attribute value");
				}
				j++;
				Count();
			}
			if (stack.empty()) {
				seen_root = true;
				root_start = tag;
				root_name.assign(reinterpret_cast<const char *>(s + tag + 1), ne - tag - 1);
			}
			if (empty) {
				if (stack.empty()) {
					root_end = j; // the '/' of "/>"
					root_empty = true;
					root_closed = true;
				}
				i = j + 2;
			} else {
				stack.emplace_back(tag + 1, ne - tag - 1);
				if (stack.size() > lim.max_depth) {
					Limit("nesting deeper than " + std::to_string(lim.max_depth));
				}
				i = j;
			}
		}
		if (!seen_root || !root_closed || !stack.empty()) {
			Malformed("no complete document element");
		}
	}
};

bool AbsoluteUri(const std::string &u) {
	// scheme ":" ... (RFC 3986): a letter, then letters, digits, '+', '-', '.'
	auto c = u.find(':');
	if (c == std::string::npos || c == 0 || !std::isalpha((unsigned char)u[0])) {
		return false;
	}
	for (size_t i = 1; i < c; i++) {
		char ch = u[i];
		if (!std::isalnum((unsigned char)ch) && ch != '+' && ch != '-' && ch != '.') {
			return false;
		}
	}
	return true;
}

bool ValidQName(const char *q) {
	const char *c = std::strchr(q, ':');
	if (!c) {
		return *q != 0;
	}
	return c != q && c[1] != 0 && std::strchr(c + 1, ':') == nullptr;
}

bool IsNsDecl(const char *name) {
	return std::strcmp(name, "xmlns") == 0 || std::strncmp(name, "xmlns:", 6) == 0;
}

using NsMap = std::map<std::string, std::string>; // prefix ("" = default) -> URI; an empty default is erased

//! A namespace map changed on the way down the tree and restored on the way up (crew F7): the work is linear in the
//! declarations, where a copy per element was depth x declarations.
class NsStack {
public:
	NsStack() = default;
	explicit NsStack(NsMap initial) : m_(std::move(initial)) {}
	const NsMap &map() const { return m_; }
	size_t Mark() const { return log_.size(); }
	void Set(const std::string &k, const std::string &v) {
		Log(k);
		m_[k] = v;
	}
	void Erase(const std::string &k) {
		Log(k);
		m_.erase(k);
	}
	void Rollback(size_t mark) {
		while (log_.size() > mark) {
			auto &u = log_.back();
			if (u.had) {
				m_[u.key] = std::move(u.old);
			} else {
				m_.erase(u.key);
			}
			log_.pop_back();
		}
	}

private:
	struct Undo {
		std::string key;
		bool had;
		std::string old;
	};
	void Log(const std::string &k) {
		auto it = m_.find(k);
		log_.push_back({k, it != m_.end(), it != m_.end() ? it->second : std::string()});
	}
	NsMap m_;
	std::vector<Undo> log_;
};

struct NsPass {
	std::unordered_map<const void *, std::string> &out;
	const ParseContext *ctx;
	uint64_t seen = 0;
	NsStack scope_;

	void Element(pugi::xml_node e) {
		const size_t mark = scope_.Mark();
		if (++seen % 4096 == 0 && ctx) {
			ctx->CheckCancel();
		}
		if (!ValidQName(e.name())) {
			Malformed("an element name with an empty or a second prefix");
		}
		for (auto a : e.attributes()) {
			const char *n = a.name();
			if (!ValidQName(n)) {
				Malformed("an attribute name with an empty or a second prefix");
			}
			std::string v = a.value();
			if (std::strcmp(n, "xmlns") == 0) {
				if (v == kXmlNs || v == kXmlnsNs) {
					Malformed("the default namespace bound to a reserved namespace");
				}
				if (!v.empty() && !AbsoluteUri(v)) {
					Malformed("a relative namespace URI");
				}
				if (v.empty()) {
					scope_.Erase("");
				} else {
					scope_.Set("", v);
				}
			} else if (std::strncmp(n, "xmlns:", 6) == 0) {
				std::string p = n + 6;
				if (v.empty()) {
					Malformed("a prefix undeclared with an empty URI (Namespaces 1.0)");
				}
				if (p == "xmlns" || v == kXmlnsNs || (p == "xml") != (v == kXmlNs)) {
					Malformed("a reserved prefix or namespace bound wrongly");
				}
				if (!AbsoluteUri(v)) {
					Malformed("a relative namespace URI");
				}
				if (p != "xml") {
					scope_.Set(p, v);
				}
			}
		}
		auto resolve = [&](const std::string &p) -> std::string {
			if (p == "xml") {
				return kXmlNs;
			}
			if (p == "xmlns") {
				Malformed("the xmlns prefix on an element");
			}
			auto it = scope_.map().find(p);
			if (it == scope_.map().end()) {
				if (p.empty()) {
					return std::string();
				}
				Malformed("an undeclared namespace prefix");
			}
			return it->second;
		};
		out[e.internal_object()] = resolve(C14nDocument::Prefix(e.name()));
		std::vector<std::pair<std::string, std::string>> expanded;
		std::vector<std::string> qnames;
		for (auto a : e.attributes()) {
			std::string n = a.name();
			qnames.push_back(n);
			if (IsNsDecl(n.c_str())) {
				continue;
			}
			auto p = C14nDocument::Prefix(n.c_str());
			expanded.emplace_back(p.empty() ? std::string() : resolve(p), C14nDocument::Local(n.c_str()));
		}
		std::sort(qnames.begin(), qnames.end());
		std::sort(expanded.begin(), expanded.end());
		if (std::adjacent_find(qnames.begin(), qnames.end()) != qnames.end() ||
		    std::adjacent_find(expanded.begin(), expanded.end()) != expanded.end()) {
			Malformed("an attribute given twice");
		}
		for (auto c : e.children()) {
			if (c.type() == pugi::node_element) {
				Element(c);
			}
		}
		scope_.Rollback(mark);
	}
};

uint64_t CountElements(pugi::xml_node n) {
	uint64_t k = 0;
	for (auto c : n.children()) {
		if (c.type() == pugi::node_element) {
			k += 1 + CountElements(c);
		}
	}
	return k;
}

// ---------------------------------------------------------------------------------------------------------------
// Canonical output
// ---------------------------------------------------------------------------------------------------------------

struct Writer {
	std::string out;
	C14nBudget &b;
	uint64_t since_poll = 0;
	explicit Writer(C14nBudget &budget) : b(budget) {}
	void Put(const char *s, size_t n) {
		if (n > b.remaining) {
			Limit("canonical output above 4 x input + 64 KiB");
		}
		b.remaining -= n;
		since_poll += n;
		if (since_poll >= (64u << 10)) {
			since_poll = 0;
			if (b.ctx) {
				b.ctx->CheckCancel();
			}
		}
		out.append(s, n);
	}
	void Put(const std::string &s) { Put(s.data(), s.size()); }
	void Put(const char *s) { Put(s, std::strlen(s)); }
	void Escaped(const char *s, bool attr) {
		const char *run = s;
		for (; *s; s++) {
			const char *rep = nullptr;
			switch (*s) {
			case '&': rep = "&amp;"; break;
			case '<': rep = "&lt;"; break;
			case '>': rep = attr ? nullptr : "&gt;"; break;
			case '"': rep = attr ? "&quot;" : nullptr; break;
			case '\t': rep = attr ? "&#x9;" : nullptr; break;
			case '\n': rep = attr ? "&#xA;" : nullptr; break;
			case '\r': rep = "&#xD;"; break;
			default: break;
			}
			if (!rep) {
				continue;
			}
			Put(run, (size_t)(s - run));
			Put(rep);
			run = s + 1;
		}
		Put(run, (size_t)(s - run));
	}
};

struct AttrOut {
	std::string ns, local, qname;
	const char *value;
};

struct Canon {
	C14nMethod method;
	bool comments;
	pugi::xml_node excluded;
	Writer w;

	Canon(C14nMethod m, bool c, pugi::xml_node ex, C14nBudget &b) : method(m), comments(c), excluded(ex), w(b) {}

	static void Declare(pugi::xml_node e, NsMap &scope) {
		for (auto a : e.attributes()) {
			if (std::strcmp(a.name(), "xmlns") == 0) {
				if (*a.value()) {
					scope[""] = a.value();
				} else {
					scope.erase("");
				}
			} else if (std::strncmp(a.name(), "xmlns:", 6) == 0 && std::strcmp(a.name() + 6, "xml") != 0) {
				scope[a.name() + 6] = a.value();
			}
		}
	}

	void Pi(pugi::xml_node n) {
		w.Put("<?");
		w.Put(n.name());
		if (*n.value()) {
			w.Put(" ");
			w.Put(n.value());
		}
		w.Put("?>");
	}
	void Comment(pugi::xml_node n) {
		w.Put("<!--");
		w.Put(n.value());
		w.Put("-->");
	}

	NsStack scope_;    // the namespaces in scope at the element being written
	NsStack rendered_; // exclusive: what output ancestors rendered

	//! `apex`: the first element written (a document's root, a subset's apex), whose output ancestors rendered
	//! nothing; below it, inclusive C14N declares only what an element changes against its parent (whose scope its
	//! output parent rendered). `inherited`: xml:* attributes to add (the inclusive apex of a document subset).
	void Element(pugi::xml_node e, const std::vector<AttrOut> &inherited, bool apex) {
		const size_t scope_mark = scope_.Mark(), rendered_mark = rendered_.Mark();
		// what e declares, with the parent's binding of each prefix
		std::vector<std::string> declared, parent_uris; // the prefixes e declares, and the parent's URI for each
		for (auto a : e.attributes()) {
			const char *n = a.name();
			if (std::strcmp(n, "xmlns") == 0) {
				declared.emplace_back();
			} else if (std::strncmp(n, "xmlns:", 6) == 0 && std::strcmp(n + 6, "xml") != 0) {
				declared.emplace_back(n + 6);
			}
		}
		std::sort(declared.begin(), declared.end());
		declared.erase(std::unique(declared.begin(), declared.end()), declared.end());
		parent_uris.reserve(declared.size());
		std::vector<bool> had(declared.size());
		for (size_t i = 0; i < declared.size(); i++) {
			auto it = scope_.map().find(declared[i]);
			had[i] = it != scope_.map().end();
			parent_uris.push_back(had[i] ? it->second : std::string());
		}
		for (auto a : e.attributes()) {
			if (std::strcmp(a.name(), "xmlns") == 0) {
				if (*a.value()) {
					scope_.Set("", a.value());
				} else {
					scope_.Erase("");
				}
			} else if (std::strncmp(a.name(), "xmlns:", 6) == 0 && std::strcmp(a.name() + 6, "xml") != 0) {
				scope_.Set(a.name() + 6, a.value());
			}
		}
		const NsMap &scope = scope_.map();
		std::vector<std::pair<std::string, std::string>> decls; // prefix, uri ("" uri = xmlns="")
		if (method == C14nMethod::Inclusive) {
			if (apex) {
				for (auto &kv : scope) {
					decls.emplace_back(kv.first, kv.second);
				}
			} else {
				for (size_t i = 0; i < declared.size(); i++) {
					auto it = scope.find(declared[i]);
					if (it != scope.end()) {
						if (!had[i] || parent_uris[i] != it->second) {
							decls.emplace_back(it->first, it->second);
						}
					} else if (had[i]) { // xmlns="" undeclaring the parent's default
						decls.emplace_back("", "");
					}
				}
			}
		} else {
			std::vector<std::string> used;
			used.push_back(C14nDocument::Prefix(e.name()));
			for (auto a : e.attributes()) {
				if (IsNsDecl(a.name())) {
					continue;
				}
				auto p = C14nDocument::Prefix(a.name());
				if (!p.empty() && p != "xml") {
					used.push_back(p);
				}
			}
			std::sort(used.begin(), used.end());
			used.erase(std::unique(used.begin(), used.end()), used.end());
			for (auto &p : used) {
				if (p == "xml") {
					continue;
				}
				auto it = scope.find(p);
				std::string uri = it == scope.end() ? std::string() : it->second;
				auto r = rendered_.map().find(p);
				if (p.empty() && uri.empty()) {
					if (r != rendered_.map().end() && !r->second.empty()) {
						decls.emplace_back("", "");
						rendered_.Set("", "");
					}
					continue;
				}
				if (r == rendered_.map().end() || r->second != uri) {
					decls.emplace_back(p, uri);
					rendered_.Set(p, uri);
				}
			}
		}
		std::sort(decls.begin(), decls.end());
		std::vector<AttrOut> attrs;
		for (auto a : e.attributes()) {
			if (IsNsDecl(a.name())) {
				continue;
			}
			auto p = C14nDocument::Prefix(a.name());
			std::string ns = p.empty() ? std::string() : p == "xml" ? std::string(kXmlNs) : scope.at(p);
			attrs.push_back({ns, C14nDocument::Local(a.name()), a.name(), a.value()});
		}
		if (!inherited.empty()) { // an own attribute wins over an inherited one (one set lookup each: crew F7)
			std::set<std::pair<std::string, std::string>> own;
			for (auto &x : attrs) {
				own.emplace(x.ns, x.local);
			}
			for (auto &x : inherited) {
				if (!own.count({x.ns, x.local})) {
					attrs.push_back(x);
				}
			}
		}
		std::sort(attrs.begin(), attrs.end(), [](const AttrOut &x, const AttrOut &y) {
			return x.ns != y.ns ? x.ns < y.ns : x.local < y.local;
		});
		w.Put("<");
		w.Put(e.name());
		for (auto &dcl : decls) {
			if (dcl.first.empty()) {
				w.Put(" xmlns=\"");
			} else {
				w.Put(" xmlns:");
				w.Put(dcl.first);
				w.Put("=\"");
			}
			w.Escaped(dcl.second.c_str(), true);
			w.Put("\"");
		}
		for (auto &a : attrs) {
			w.Put(" ");
			w.Put(a.qname);
			w.Put("=\"");
			w.Escaped(a.value, true);
			w.Put("\"");
		}
		w.Put(">");
		static const std::vector<AttrOut> none;
		for (auto c : e.children()) {
			switch (c.type()) {
			case pugi::node_element:
				if (c != excluded) {
					Element(c, none, false);
				}
				break;
			case pugi::node_pcdata:
			case pugi::node_cdata:
				w.Escaped(c.value(), false);
				break;
			case pugi::node_comment:
				if (comments) {
					Comment(c);
				}
				break;
			case pugi::node_pi:
				Pi(c);
				break;
			default:
				break;
			}
		}
		w.Put("</");
		w.Put(e.name());
		w.Put(">");
		scope_.Rollback(scope_mark);
		rendered_.Rollback(rendered_mark);
	}
};

} // namespace

std::unique_ptr<C14nDocument> C14nDocument::Parse(ByteView bytes, const C14nLimits &limits, const ParseContext *ctx) {
	if (ctx) {
		ctx->CheckCancel();
	}
	if (bytes.size > limits.max_input_bytes) {
		Limit("input above " + std::to_string(limits.max_input_bytes) + " bytes");
	}
	if (bytes.size == 0) {
		Malformed("empty input");
	}
	CheckUtf8Chars(bytes.data, bytes.size, ctx);
	Scanner sc(bytes.data, bytes.size, limits, ctx);
	sc.Run();

	std::unique_ptr<C14nDocument> d(new C14nDocument());
	unsigned flags = pugi::parse_cdata | pugi::parse_escapes | pugi::parse_wconv_attribute | pugi::parse_eol |
	                 pugi::parse_comments | pugi::parse_pi | pugi::parse_ws_pcdata | pugi::parse_declaration;
	auto res = d->doc_.load_buffer(bytes.data, bytes.size, flags, pugi::encoding_utf8);
	if (!res) {
		Malformed(std::string("malformed XML: ") + res.description());
	}
	// cross-check the tree against the scan: one document element, the same name, the same element count
	pugi::xml_node root;
	for (auto c : d->doc_.children()) {
		if (c.type() == pugi::node_element) {
			if (root) {
				Malformed("more than one document element");
			}
			root = c;
		} else if (c.type() == pugi::node_pcdata || c.type() == pugi::node_cdata) {
			for (const char *p = c.value(); *p; p++) {
				if (!IsWs((uint8_t)*p)) {
					Malformed("text outside the document element");
				}
			}
		} else if (c.type() == pugi::node_doctype) {
			Malformed("XML with a DOCTYPE declaration is refused");
		}
	}
	if (!root || sc.root_name != root.name() || CountElements(d->doc_) != sc.elements) {
		Malformed("the parsed tree differs from the scanned markup");
	}
	NsPass ns {d->element_ns_, ctx, 0, NsStack()};
	ns.Element(root);
	d->root_start = sc.root_start;
	d->root_end = sc.root_end;
	d->root_empty = sc.root_empty;
	d->input_size = bytes.size;
	d->node_count = sc.nodes;
	return d;
}

const std::string &C14nDocument::NsOf(pugi::xml_node element) const {
	static const std::string empty;
	auto it = element_ns_.find(element.internal_object());
	return it == element_ns_.end() ? empty : it->second;
}

std::string C14nDocument::AttrNs(pugi::xml_node element, pugi::xml_attribute a) const {
	auto p = Prefix(a.name());
	if (p.empty() || p == "xmlns") {
		return std::string();
	}
	return LookupNs(element, p);
}

const char *C14nDocument::Local(const char *qname) {
	const char *c = std::strchr(qname, ':');
	return c ? c + 1 : qname;
}

std::string C14nDocument::Prefix(const char *qname) {
	const char *c = std::strchr(qname, ':');
	return c ? std::string(qname, (size_t)(c - qname)) : std::string();
}

std::string C14nDocument::LookupNs(pugi::xml_node element, const std::string &prefix) const {
	if (prefix == "xml") {
		return kXmlNs;
	}
	std::string attr = prefix.empty() ? "xmlns" : "xmlns:" + prefix;
	for (auto e = element; e && e.type() == pugi::node_element; e = e.parent()) {
		auto a = e.attribute(attr.c_str());
		if (a) {
			return a.value();
		}
	}
	return std::string();
}

std::string CanonicalDocument(const C14nDocument &d, C14nMethod method, bool with_comments, pugi::xml_node excluded,
                              C14nBudget &budget) {
	Canon c(method, with_comments, excluded, budget);
	bool after = false;
	for (auto n : d.doc().children()) {
		if (n.type() == pugi::node_element) {
			c.Element(n, {}, true);
			after = true;
			continue;
		}
		if (n.type() != pugi::node_pi && !(n.type() == pugi::node_comment && with_comments)) {
			continue;
		}
		if (after) {
			c.w.Put("\n");
		}
		if (n.type() == pugi::node_pi) {
			c.Pi(n);
		} else {
			c.Comment(n);
		}
		if (!after) {
			c.w.Put("\n");
		}
	}
	return std::move(c.w.out);
}

std::string CanonicalSubtree(const C14nDocument &d, pugi::xml_node apex, C14nMethod method, bool with_comments,
                             C14nBudget &budget) {
	(void)d;
	Canon c(method, with_comments, pugi::xml_node(), budget);
	std::vector<pugi::xml_node> chain; // ancestors, nearest first
	for (auto p = apex.parent(); p && p.type() == pugi::node_element; p = p.parent()) {
		chain.push_back(p);
	}
	NsMap scope;
	for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
		Canon::Declare(*it, scope);
	}
	std::vector<AttrOut> inherited; // C14N 1.0 document subsets: xml:* of ancestors outside the node set
	std::set<std::string> seen;
	if (method == C14nMethod::Inclusive) {
		for (auto &p : chain) {
			for (auto a : p.attributes()) {
				if (std::strncmp(a.name(), "xml:", 4) != 0) {
					continue;
				}
				std::string local = a.name() + 4;
				if (seen.insert(local).second) { // the nearest ancestor's value
					inherited.push_back({kXmlNs, local, a.name(), a.value()});
				}
			}
		}
	}
	c.scope_ = NsStack(std::move(scope));
	c.Element(apex, inherited, true);
	return std::move(c.w.out);
}

} // namespace edi
