#include "edi_pdf.hpp"

// Hardened PDF attachment reader (zlib + std only). See edi_pdf.hpp.
//
// Design: objects are parsed lazily by number (xref table / xref stream / object stream, with a full
// "N G obj" scan as fallback for broken files) and cached. Everything reachable is charged to the
// ParseContext: values and objects (ChargeNodes), nesting (CheckDepth), inflated bytes (ChargeDecoded,
// chunk by chunk). Reference cycles raise pdf.cycle; structural damage raises pdf.malformed.
// Also bounded here (not in the ParseContext): the nesting of object materialisations (limit.depth, so
// acyclic reference chains cannot exhaust the stack), the bytes the lexer scans while parsing strings, names
// and comments (limit.work), the XMP packet size, and the length of document text in diagnostics.

#include <zlib.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <new>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace edi {

namespace {

const size_t NPOS = static_cast<size_t>(-1);

//! Document-derived text for a diagnostic: at most 32 printable ASCII characters ('?' for anything else),
//! "..." when cut. Messages and locations must never carry document content beyond that.
std::string Safe(const std::string &s) {
	std::string out;
	for (size_t i = 0; i < s.size() && i < 32; i++) {
		uint8_t c = static_cast<uint8_t>(s[i]);
		out += (c >= 0x20 && c < 0x7F) ? static_cast<char>(c) : '?';
	}
	if (s.size() > 32) {
		out += "...";
	}
	return out;
}

[[noreturn]] void Fail(const char *rule, const std::string &msg, const std::string &loc) {
	Diagnostic d;
	d.kind = DiagKind::Pdf;
	d.rule = rule;
	d.message = msg.size() > 200 ? msg.substr(0, 200) + "..." : msg; // defence in depth; callers use Safe()
	d.location = loc.size() > 200 ? loc.substr(0, 200) + "..." : loc;
	throw EdiError(std::move(d));
}

std::string ObjLoc(uint32_t n) {
	return "pdf:obj " + std::to_string(n);
}
std::string ByteLoc(size_t p) {
	return "pdf:byte " + std::to_string(p);
}

bool IsWs(uint8_t c) {
	return c == 0 || c == 9 || c == 10 || c == 12 || c == 13 || c == 32;
}
bool IsDelim(uint8_t c) {
	return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' ||
	       c == '/' || c == '%';
}
bool IsRegular(uint8_t c) {
	return !IsWs(c) && !IsDelim(c);
}
bool IsDigit(uint8_t c) {
	return c >= '0' && c <= '9';
}

//! First occurrence of `needle` in d[from, to), or NPOS.
size_t FindBytes(const uint8_t *d, size_t n, size_t from, size_t to, const char *needle) {
	size_t m = std::strlen(needle);
	if (to > n) {
		to = n;
	}
	if (from >= to || to - from < m) {
		return NPOS;
	}
	const uint8_t *p = d + from;
	const uint8_t *end = d + (to - m) + 1;
	while (p < end) {
		p = static_cast<const uint8_t *>(std::memchr(p, static_cast<uint8_t>(needle[0]), end - p));
		if (!p) {
			return NPOS;
		}
		if (std::memcmp(p, needle, m) == 0) {
			return static_cast<size_t>(p - d);
		}
		++p;
	}
	return NPOS;
}

//! Monotonic "next occurrence at or after q" finder: total cost O(n) over increasing queries.
struct NextFinder {
	const uint8_t *d;
	size_t n;
	const char *needle;
	size_t cached = 0;
	bool have = false;
	bool exhausted = false;
	size_t At(size_t q) {
		if (exhausted) {
			return NPOS;
		}
		if (!have || cached < q) {
			cached = FindBytes(d, n, q, n, needle);
			have = true;
			if (cached == NPOS) {
				exhausted = true;
				return NPOS;
			}
		}
		return cached;
	}
};

// ---------------------------------------------------------------------------------------------
// Values
// ---------------------------------------------------------------------------------------------

struct Val {
	enum Type : uint8_t { Null, Bool, Int, Real, Str, Name, Arr, Dict, Ref };
	Type t = Null;
	uint32_t gen = 0;
	int64_t i = 0;      // Int / Real (truncated) / Bool / Ref object number
	std::string s;      // Str / Name
	std::vector<Val> a; // Arr: elements; Dict: flat [Name, value, Name, value, ...]

	const Val *Find(const char *key) const {
		if (t != Dict) {
			return nullptr;
		}
		for (size_t k = 0; k + 1 < a.size(); k += 2) {
			if (a[k].s == key) {
				return &a[k + 1];
			}
		}
		return nullptr;
	}
};

struct Lex {
	const uint8_t *d;
	size_t n;
	size_t pos;
	uint64_t skipped = 0; // bytes skipped inside comments; Doc::Skip charges them to the work budget

	void SkipWs() {
		while (pos < n) {
			uint8_t c = d[pos];
			if (IsWs(c)) {
				pos++;
			} else if (c == '%') {
				size_t from = pos;
				while (pos < n && d[pos] != 10 && d[pos] != 13) {
					pos++;
				}
				skipped += pos - from;
			} else {
				break;
			}
		}
	}
	//! Consume `kw` if it is next and followed by a non-regular character.
	bool Match(const char *kw) {
		SkipWs();
		size_t m = std::strlen(kw);
		if (pos + m > n || std::memcmp(d + pos, kw, m) != 0) {
			return false;
		}
		if (pos + m < n && IsRegular(d[pos + m])) {
			return false;
		}
		pos += m;
		return true;
	}
	bool ReadInt(int64_t &out) {
		SkipWs();
		size_t p = pos;
		bool neg = false;
		if (p < n && (d[p] == '+' || d[p] == '-')) {
			neg = d[p] == '-';
			p++;
		}
		if (p >= n || !IsDigit(d[p])) {
			return false;
		}
		int64_t v = 0;
		while (p < n && IsDigit(d[p])) {
			if (v < (int64_t(1) << 50)) {
				v = v * 10 + (d[p] - '0');
			}
			p++;
		}
		pos = p;
		out = neg ? -v : v;
		return true;
	}
};

int HexVal(uint8_t c) {
	if (c >= '0' && c <= '9') {
		return c - '0';
	}
	if (c >= 'a' && c <= 'f') {
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F') {
		return c - 'A' + 10;
	}
	return -1;
}

void AppendUtf8(std::string &out, uint32_t cp) {
	if ((cp >= 0xD800 && cp < 0xE000) || cp > 0x10FFFF) {
		cp = 0xFFFD; // lone surrogates and out-of-range values are not UTF-8
	}
	if (cp < 0x80) {
		out += static_cast<char>(cp);
	} else if (cp < 0x800) {
		out += static_cast<char>(0xC0 | (cp >> 6));
		out += static_cast<char>(0x80 | (cp & 0x3F));
	} else if (cp < 0x10000) {
		out += static_cast<char>(0xE0 | (cp >> 12));
		out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
		out += static_cast<char>(0x80 | (cp & 0x3F));
	} else {
		out += static_cast<char>(0xF0 | (cp >> 18));
		out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
		out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
		out += static_cast<char>(0x80 | (cp & 0x3F));
	}
}

//! Valid UTF-8 out of arbitrary bytes: every maximal invalid subpart becomes one U+FFFD (same rule as
//! WHATWG/Unicode "best practice"); overlongs, surrogates and values above U+10FFFF are invalid.
std::string ToValidUtf8(const std::string &s) {
	auto cont = [&](size_t i) { return i < s.size() && (static_cast<uint8_t>(s[i]) & 0xC0) == 0x80; };
	size_t i = 0, bad = NPOS;
	// fast path: find the first invalid position
	std::string out;
	while (i < s.size()) {
		uint8_t c = static_cast<uint8_t>(s[i]);
		size_t len = 0; // length of the valid sequence at i, 0 if invalid
		size_t consumed = 1;
		if (c < 0x80) {
			len = 1;
		} else if (c >= 0xC2 && c <= 0xDF) {
			if (cont(i + 1)) {
				len = 2;
			} else {
				consumed = 1;
			}
		} else if (c >= 0xE0 && c <= 0xEF) {
			uint8_t lo = c == 0xE0 ? 0xA0 : 0x80, hi = c == 0xED ? 0x9F : 0xBF;
			if (i + 1 < s.size() && static_cast<uint8_t>(s[i + 1]) >= lo && static_cast<uint8_t>(s[i + 1]) <= hi) {
				if (cont(i + 2)) {
					len = 3;
				} else {
					consumed = 2;
				}
			}
		} else if (c >= 0xF0 && c <= 0xF4) {
			uint8_t lo = c == 0xF0 ? 0x90 : 0x80, hi = c == 0xF4 ? 0x8F : 0xBF;
			if (i + 1 < s.size() && static_cast<uint8_t>(s[i + 1]) >= lo && static_cast<uint8_t>(s[i + 1]) <= hi) {
				if (cont(i + 2)) {
					if (cont(i + 3)) {
						len = 4;
					} else {
						consumed = 3;
					}
				} else {
					consumed = 2;
				}
			}
		}
		if (len) {
			if (bad != NPOS) {
				out.append(s, i, len);
			}
			i += len;
		} else {
			if (bad == NPOS) {
				bad = i;
				out.assign(s, 0, i);
			}
			out += "\xEF\xBF\xBD";
			i += consumed;
		}
	}
	return bad == NPOS ? s : out;
}

//! PDF text string -> UTF-8 (UTF-16BE/LE with BOM, UTF-8 with BOM, else PDFDocEncoding ~ Latin-1).
std::string TextString(const std::string &s) {
	std::string out;
	auto u = [&](size_t i) { return static_cast<uint32_t>(static_cast<uint8_t>(s[i])); };
	if (s.size() >= 2 && ((u(0) == 0xFE && u(1) == 0xFF) || (u(0) == 0xFF && u(1) == 0xFE))) {
		bool be = u(0) == 0xFE;
		for (size_t i = 2; i + 1 < s.size(); i += 2) {
			uint32_t c = be ? (u(i) << 8 | u(i + 1)) : (u(i + 1) << 8 | u(i));
			if (c >= 0xD800 && c < 0xDC00 && i + 3 < s.size()) {
				uint32_t c2 = be ? (u(i + 2) << 8 | u(i + 3)) : (u(i + 3) << 8 | u(i + 2));
				if (c2 >= 0xDC00 && c2 < 0xE000) {
					c = 0x10000 + ((c - 0xD800) << 10) + (c2 - 0xDC00);
					i += 2;
				}
			}
			AppendUtf8(out, c);
		}
		return out;
	}
	if (s.size() >= 3 && u(0) == 0xEF && u(1) == 0xBB && u(2) == 0xBF) {
		return s.substr(3);
	}
	for (size_t i = 0; i < s.size(); i++) {
		AppendUtf8(out, u(i));
	}
	return out;
}

// ---------------------------------------------------------------------------------------------
// Document
// ---------------------------------------------------------------------------------------------

struct Entry {
	uint8_t type; // 0 free, 1 at byte offset, 2 inside object stream
	uint64_t a;   // offset | object stream number
	uint32_t b;   // generation | index in object stream
};

struct Obj {
	Val v;
	bool stream = false;
	size_t off = 0, len = 0; // raw stream data in the input
};

struct ObjStm {
	std::string data;
	std::vector<std::pair<uint32_t, uint32_t>> items; // object number, offset (relative to First)
	size_t first = 0;
};

class Doc {
public:
	Doc(ByteView b, ParseContext &ctx) : d_(b.data), n_(b.size), ctx_(ctx) {
		work_limit_ = (64ull << 20) + 4ull * b.size;
	}
	PdfInfo Run(const PdfSelection &sel);

private:
	const uint8_t *d_;
	size_t n_;
	ParseContext &ctx_;
	size_t base_ = 0; // offset of "%PDF-"
	std::unordered_map<uint32_t, Entry> xref_, scan_;
	uint32_t hybrid_overrides_ = 0; // free table entries replaced by /XRefStm entries (R-S15)
	std::unordered_map<uint32_t, std::unique_ptr<Obj>> cache_;
	std::unordered_set<uint32_t> in_progress_;
	std::unordered_map<uint32_t, std::unique_ptr<ObjStm>> objstms_;
	Val root_;
	bool have_root_ = false;
	bool scanned_ = false;
	bool xref_loading_ = false;
	Val null_;
	// Budgets that are not in the ParseContext. Nested materialisations: Get -> LoadObjectAt -> StreamLength -> Get
	// (an indirect /Length) and GetObjStm/Decode -> Deref -> Get recurse once per link of an acyclic chain, so the
	// depth is capped well below any stack size.
	static constexpr size_t MAX_GET_DEPTH = 32;
	static constexpr size_t MAX_XMP = 1u << 20; // larger XMP packets are ignored
	static constexpr size_t MAX_EOF_RUNS = 16;  // candidates whose parse ran to EOF before the loop gives up
	uint64_t work_ = 0, work_limit_ = 0;        // bytes scanned in strings, names and comments
	size_t eof_failures_ = 0;                   // parses that failed because they hit the end of the data

	// parsing
	void ChargeWork(uint64_t n);
	void Skip(Lex &lx);
	[[noreturn]] void FailEof(const char *msg, size_t pos);
	Val ParseValue(Lex &lx, uint32_t depth);
	Val ParseName(Lex &lx);
	Val ParseString(Lex &lx);
	Val ParseHexString(Lex &lx);
	std::unique_ptr<Obj> LoadObjectAt(size_t off, int64_t expect);
	size_t StreamLength(const Val &dict, size_t data_off, uint32_t num);
	bool EndstreamFollows(size_t p) const;

	// xref
	bool LoadXref();
	size_t ResolvePos(int64_t off) const;
	void ParseXrefTable(Lex &lx, Val &trailer, std::unordered_set<uint32_t> &freed);
	void ParseXrefStream(size_t pos, Val &dict, const std::unordered_set<uint32_t> *freed);
	void MergeTrailer(const Val &t);
	void EnsureScan();
	void RegisterObjStms(const std::vector<std::pair<uint32_t, size_t>> &objstms);

	// objects
	const Obj *Get(uint32_t num);
	std::unique_ptr<Obj> Materialize(uint32_t num);
	std::unique_ptr<Obj> LoadEntry(const Entry &e, uint32_t num);
	ObjStm &GetObjStm(uint32_t stm);
	const Val &Deref(const Val &v);
	//! dict[key], dereferenced; nullptr if absent or null.
	const Val *Find(const Val &dict, const char *key);

	// streams
	std::string Decode(const Obj &o, uint32_t num, uint64_t cap = UINT64_MAX);
	std::string Inflate(const uint8_t *in, size_t n, uint32_t num, uint64_t cap);
	std::string Predict(std::string data, const Val *parms, uint32_t num);

	const Val *FindCatalogue();
	std::string XmpOf(const Val &root);
	void ParseXmpFields(PdfInfo &info);
};

// -- values -------------------------------------------------------------------------------------

void Doc::ChargeWork(uint64_t n) {
	work_ += n;
	if (work_ > work_limit_) {
		ThrowLimit("limit.work", "the PDF needs more than " + std::to_string(work_limit_) +
		                             " bytes of lexical scanning (overlapping or unterminated constructs?)");
	}
	if (n >= 4096) {
		ctx_.CheckCancel();
	}
}

void Doc::Skip(Lex &lx) {
	lx.SkipWs();
	if (lx.skipped) {
		uint64_t k = lx.skipped;
		lx.skipped = 0;
		ChargeWork(k);
	}
}

void Doc::FailEof(const char *msg, size_t pos) {
	eof_failures_++;
	Fail("pdf.malformed", msg, ByteLoc(pos));
}

Val Doc::ParseName(Lex &lx) {
	size_t start = lx.pos;
	lx.pos++; // '/'
	Val v;
	v.t = Val::Name;
	while (lx.pos < lx.n && IsRegular(lx.d[lx.pos])) {
		uint8_t c = lx.d[lx.pos];
		if (c == '#' && lx.pos + 2 < lx.n && HexVal(lx.d[lx.pos + 1]) >= 0 && HexVal(lx.d[lx.pos + 2]) >= 0) {
			v.s += static_cast<char>(HexVal(lx.d[lx.pos + 1]) * 16 + HexVal(lx.d[lx.pos + 2]));
			lx.pos += 3;
		} else {
			v.s += static_cast<char>(c);
			lx.pos++;
		}
	}
	ChargeWork(lx.pos - start);
	return v;
}

Val Doc::ParseString(Lex &lx) {
	size_t start = lx.pos;
	const uint8_t *d = lx.d;
	Val v;
	v.t = Val::Str;
	lx.pos++;
	try {
		int nest = 1;
		while (true) {
			if (lx.pos >= lx.n) {
				FailEof("unterminated string", lx.pos);
			}
			uint8_t ch = d[lx.pos++];
			if (ch == '\\') {
				if (lx.pos >= lx.n) {
					FailEof("unterminated string", lx.pos);
				}
				uint8_t e = d[lx.pos++];
				switch (e) {
				case 'n':
					v.s += '\n';
					break;
				case 'r':
					v.s += '\r';
					break;
				case 't':
					v.s += '\t';
					break;
				case 'b':
					v.s += '\b';
					break;
				case 'f':
					v.s += '\f';
					break;
				case '\r':
					if (lx.pos < lx.n && d[lx.pos] == '\n') {
						lx.pos++;
					}
					break;
				case '\n':
					break;
				default:
					if (e >= '0' && e <= '7') {
						int val = e - '0';
						for (int k = 0; k < 2 && lx.pos < lx.n && d[lx.pos] >= '0' && d[lx.pos] <= '7'; k++) {
							val = val * 8 + (d[lx.pos++] - '0');
						}
						v.s += static_cast<char>(val & 0xFF);
					} else {
						v.s += static_cast<char>(e);
					}
				}
			} else if (ch == '(') {
				nest++;
				v.s += '(';
			} else if (ch == ')') {
				if (--nest == 0) {
					break;
				}
				v.s += ')';
			} else {
				v.s += static_cast<char>(ch);
			}
		}
		ChargeWork(lx.pos - start);
		return v;
	} catch (const EdiError &) {
		ChargeWork(lx.pos - start); // a failed parse is charged too: overlapping candidates are not free
		throw;
	}
}

Val Doc::ParseHexString(Lex &lx) {
	size_t start = lx.pos;
	const uint8_t *d = lx.d;
	Val v;
	v.t = Val::Str;
	lx.pos++;
	try {
		int hi = -1;
		while (true) {
			if (lx.pos >= lx.n) {
				FailEof("unterminated hex string", lx.pos);
			}
			uint8_t ch = d[lx.pos++];
			if (ch == '>') {
				break;
			}
			if (IsWs(ch)) {
				continue;
			}
			int h = HexVal(ch);
			if (h < 0) {
				Fail("pdf.malformed", "invalid character in hex string", ByteLoc(lx.pos - 1));
			}
			if (hi < 0) {
				hi = h;
			} else {
				v.s += static_cast<char>(hi * 16 + h);
				hi = -1;
			}
		}
		if (hi >= 0) {
			v.s += static_cast<char>(hi * 16);
		}
		ChargeWork(lx.pos - start);
		return v;
	} catch (const EdiError &) {
		ChargeWork(lx.pos - start); // a failed parse is charged too: overlapping candidates are not free
		throw;
	}
}

Val Doc::ParseValue(Lex &lx, uint32_t depth) {
	Skip(lx);
	if (lx.pos >= lx.n) {
		FailEof("unexpected end of data inside an object", lx.pos);
	}
	ctx_.ChargeNodes(1);
	const uint8_t *d = lx.d;
	uint8_t c = d[lx.pos];
	Val v;
	if (c == '<' && lx.pos + 1 < lx.n && d[lx.pos + 1] == '<') {
		ctx_.CheckDepth(depth + 1);
		lx.pos += 2;
		v.t = Val::Dict;
		for (;;) {
			Skip(lx);
			if (lx.pos >= lx.n) {
				FailEof("unterminated dictionary", lx.pos);
			}
			if (d[lx.pos] == '>') {
				if (lx.pos + 1 < lx.n && d[lx.pos + 1] == '>') {
					lx.pos += 2;
					break;
				}
				Fail("pdf.malformed", "stray '>' in dictionary", ByteLoc(lx.pos));
			}
			if (d[lx.pos] != '/') {
				Fail("pdf.malformed", "dictionary key is not a name", ByteLoc(lx.pos));
			}
			ctx_.ChargeNodes(1);
			v.a.push_back(ParseName(lx));
			v.a.push_back(ParseValue(lx, depth + 1));
		}
		return v;
	}
	if (c == '[') {
		ctx_.CheckDepth(depth + 1);
		lx.pos++;
		v.t = Val::Arr;
		for (;;) {
			Skip(lx);
			if (lx.pos >= lx.n) {
				FailEof("unterminated array", lx.pos);
			}
			if (d[lx.pos] == ']') {
				lx.pos++;
				break;
			}
			v.a.push_back(ParseValue(lx, depth + 1));
		}
		return v;
	}
	if (c == '/') {
		return ParseName(lx);
	}
	if (c == '(') {
		return ParseString(lx);
	}
	if (c == '<') {
		return ParseHexString(lx);
	}
	if (IsDigit(c) || c == '+' || c == '-' || c == '.') {
		size_t p = lx.pos;
		bool neg = false;
		while (p < lx.n && (d[p] == '+' || d[p] == '-')) {
			neg = neg || d[p] == '-';
			p++;
		}
		int64_t val = 0;
		size_t digits = 0;
		bool real = false;
		while (p < lx.n && IsDigit(d[p])) {
			if (val < (int64_t(1) << 50)) {
				val = val * 10 + (d[p] - '0');
			}
			p++;
			digits++;
		}
		if (p < lx.n && d[p] == '.') {
			real = true;
			p++;
			while (p < lx.n && IsDigit(d[p])) {
				p++;
				digits++;
			}
		}
		if (digits == 0) {
			Fail("pdf.malformed", "invalid number", ByteLoc(lx.pos));
		}
		lx.pos = p;
		v.t = real ? Val::Real : Val::Int;
		v.i = neg ? -val : val;
		if (!real && !neg && val <= 0x7FFFFFFF) {
			// "N G R" indirect reference?
			size_t q = p;
			while (q < lx.n && IsWs(d[q])) {
				q++;
			}
			size_t gs = q;
			int64_t gen = 0;
			while (q < lx.n && IsDigit(d[q]) && q - gs < 6) {
				gen = gen * 10 + (d[q] - '0');
				q++;
			}
			if (q > gs && q < lx.n && IsWs(d[q])) {
				while (q < lx.n && IsWs(d[q])) {
					q++;
				}
				if (q < lx.n && d[q] == 'R' && (q + 1 >= lx.n || !IsRegular(d[q + 1]))) {
					v.t = Val::Ref;
					v.gen = static_cast<uint32_t>(gen);
					lx.pos = q + 1;
				}
			}
		}
		return v;
	}
	// keywords
	size_t s = lx.pos;
	while (lx.pos < lx.n && IsRegular(d[lx.pos])) {
		lx.pos++;
	}
	std::string kw(reinterpret_cast<const char *>(d + s), std::min<size_t>(lx.pos - s, 16));
	if (kw == "true" || kw == "false") {
		v.t = Val::Bool;
		v.i = kw == "true";
		return v;
	}
	if (kw == "null") {
		return v;
	}
	Fail("pdf.malformed", "unexpected token in object", ByteLoc(s));
}

// -- objects ------------------------------------------------------------------------------------

bool Doc::EndstreamFollows(size_t p) const {
	size_t q = p;
	while (q < n_ && q - p < 8 && IsWs(d_[q])) {
		q++;
	}
	return q + 9 <= n_ && std::memcmp(d_ + q, "endstream", 9) == 0;
}

size_t Doc::StreamLength(const Val &dict, size_t data_off, uint32_t num) {
	int64_t len = -1;
	const Val *L = dict.Find("Length");
	if (L) {
		if (L->t == Val::Int) {
			len = L->i;
		} else if (L->t == Val::Ref && !xref_loading_) {
			const Obj *lo = Get(static_cast<uint32_t>(L->i)); // a self-reference throws pdf.cycle
			if (lo && lo->v.t == Val::Int) {
				len = lo->v.i;
			}
		}
	}
	if (len >= 0 && static_cast<uint64_t>(len) <= n_ - data_off && EndstreamFollows(data_off + len)) {
		return static_cast<size_t>(len);
	}
	size_t e = FindBytes(d_, n_, data_off, n_, "endstream");
	if (e == NPOS) {
		Fail("pdf.malformed", "stream is not terminated (truncated file?)", ObjLoc(num));
	}
	size_t end = e;
	if (end > data_off && d_[end - 1] == '\n') {
		end--;
	}
	if (end > data_off && d_[end - 1] == '\r') {
		end--;
	}
	return end - data_off;
}

std::unique_ptr<Obj> Doc::LoadObjectAt(size_t off, int64_t expect) {
	if (off >= n_) {
		Fail("pdf.malformed", "object offset beyond end of file", ByteLoc(off));
	}
	Lex lx {d_, n_, off};
	int64_t num = 0, gen = 0;
	if (!lx.ReadInt(num) || !lx.ReadInt(gen) || !lx.Match("obj")) {
		Fail("pdf.malformed", "expected 'N G obj'", ByteLoc(off));
	}
	if (expect >= 0 && num != expect) {
		Fail("pdf.malformed", "object header does not match the cross-reference entry", ByteLoc(off));
	}
	uint32_t unum = static_cast<uint32_t>(std::min<int64_t>(std::max<int64_t>(num, 0), 0x7FFFFFFF));
	ctx_.ChargeNodes(1);
	auto o = std::unique_ptr<Obj>(new Obj());
	o->v = ParseValue(lx, 0);
	if (o->v.t == Val::Dict && lx.Match("stream")) {
		size_t p = lx.pos;
		if (p < n_ && d_[p] == '\r') {
			p++;
		}
		if (p < n_ && d_[p] == '\n') {
			p++;
		}
		o->stream = true;
		o->off = p;
		o->len = StreamLength(o->v, p, unum);
	}
	return o;
}

const Obj *Doc::Get(uint32_t num) {
	if (xref_loading_) {
		// the cross-reference data is only half loaded: nothing may be resolved through it (F14)
		Fail("pdf.malformed", "indirect reference inside cross-reference stream data", ObjLoc(num));
	}
	auto c = cache_.find(num);
	if (c != cache_.end()) {
		return c->second.get();
	}
	if (in_progress_.count(num)) {
		Fail("pdf.cycle", "reference cycle", ObjLoc(num));
	}
	// in_progress_ is exactly the set of materialisations on the stack (inserted below, erased on every exit)
	if (in_progress_.size() >= MAX_GET_DEPTH) {
		ThrowLimit("limit.depth", "indirect references nested deeper than " + std::to_string(MAX_GET_DEPTH) +
		                              " levels (/Length or /Filter chains?)");
	}
	in_progress_.insert(num);
	std::unique_ptr<Obj> o;
	try {
		o = Materialize(num);
	} catch (...) {
		in_progress_.erase(num);
		throw;
	}
	in_progress_.erase(num);
	const Obj *raw = o.get();
	cache_[num] = std::move(o);
	return raw;
}

std::unique_ptr<Obj> Doc::LoadEntry(const Entry &e, uint32_t num) {
	if (e.type == 1) {
		if (base_ > 0) {
			// offsets are relative to "%PDF-" in well-formed files; some writers count from byte 0
			try {
				return LoadObjectAt(static_cast<size_t>(e.a) + base_, num);
			} catch (const EdiError &err) {
				if (err.diag.rule != "pdf.malformed") {
					throw;
				}
			}
		}
		return LoadObjectAt(static_cast<size_t>(e.a), num);
	}
	// inside an object stream
	ObjStm &os = GetObjStm(static_cast<uint32_t>(e.a));
	size_t idx = NPOS;
	if (e.b < os.items.size() && os.items[e.b].first == num) {
		idx = e.b;
	} else {
		for (size_t k = 0; k < os.items.size(); k++) {
			if (os.items[k].first == num) {
				idx = k;
				break;
			}
		}
	}
	if (idx == NPOS) {
		Fail("pdf.malformed", "object not found in its object stream", ObjLoc(num));
	}
	size_t at = os.first + os.items[idx].second;
	if (at >= os.data.size()) {
		Fail("pdf.malformed", "object offset beyond its object stream", ObjLoc(num));
	}
	Lex lx {reinterpret_cast<const uint8_t *>(os.data.data()), os.data.size(), at};
	ctx_.ChargeNodes(1);
	auto o = std::unique_ptr<Obj>(new Obj());
	o->v = ParseValue(lx, 0);
	return o;
}

std::unique_ptr<Obj> Doc::Materialize(uint32_t num) {
	auto it = xref_.find(num);
	bool failed = false;
	Entry failed_entry {0, 0, 0};
	std::unique_ptr<EdiError> pending;
	if (it != xref_.end()) {
		if (it->second.type == 0) {
			return nullptr;
		}
		Entry entry = it->second; // EnsureScan below does not touch xref_, but keep a copy anyway
		try {
			return LoadEntry(entry, num);
		} catch (const EdiError &e) {
			if (e.diag.kind != DiagKind::Pdf || e.diag.rule != "pdf.malformed") {
				throw;
			}
			failed = true;
			failed_entry = entry;
			pending.reset(new EdiError(e));
		}
		EnsureScan();
	} else if (!scanned_) {
		return nullptr; // not in the cross-reference table: a null object
	}
	auto s = scan_.find(num);
	if (s == scan_.end()) {
		if (pending) {
			throw *pending;
		}
		return nullptr;
	}
	if (failed && s->second.type == failed_entry.type && s->second.a == failed_entry.a) {
		throw *pending;
	}
	return LoadEntry(s->second, num);
}

ObjStm &Doc::GetObjStm(uint32_t stm) {
	auto it = objstms_.find(stm);
	if (it != objstms_.end()) {
		return *it->second;
	}
	const Obj *o = Get(stm);
	if (!o || !o->stream) {
		Fail("pdf.malformed", "object stream is missing or not a stream", ObjLoc(stm));
	}
	const Val *N = o->v.Find("N");
	const Val *First = o->v.Find("First");
	if (!N || N->t != Val::Int || !First || First->t != Val::Int || N->i < 0 || First->i < 0) {
		Fail("pdf.malformed", "object stream without /N or /First", ObjLoc(stm));
	}
	std::unique_ptr<ObjStm> os(new ObjStm());
	os->data = Decode(*o, stm);
	if (static_cast<uint64_t>(First->i) > os->data.size() || static_cast<uint64_t>(N->i) > os->data.size() / 2) {
		Fail("pdf.malformed", "object stream header exceeds its data", ObjLoc(stm));
	}
	os->first = static_cast<size_t>(First->i);
	ctx_.ChargeNodes(static_cast<uint64_t>(N->i));
	Lex lx {reinterpret_cast<const uint8_t *>(os->data.data()), os->first, 0};
	for (int64_t k = 0; k < N->i; k++) {
		int64_t a = 0, b = 0;
		if (!lx.ReadInt(a) || !lx.ReadInt(b) || a < 0 || b < 0 || a > 0x7FFFFFFF) {
			Fail("pdf.malformed", "bad object stream header", ObjLoc(stm));
		}
		os->items.emplace_back(static_cast<uint32_t>(a), static_cast<uint32_t>(std::min<int64_t>(b, 0x7FFFFFFF)));
	}
	auto &slot = objstms_[stm];
	slot = std::move(os);
	return *slot;
}

const Val &Doc::Deref(const Val &v) {
	const Val *cur = &v;
	for (int hops = 0; hops < 32; hops++) {
		if (cur->t != Val::Ref) {
			return *cur;
		}
		const Obj *o = Get(static_cast<uint32_t>(cur->i));
		if (!o) {
			return null_;
		}
		cur = &o->v;
	}
	Fail("pdf.cycle", "reference chain too long (cycle?)", ObjLoc(static_cast<uint32_t>(v.i)));
}

const Val *Doc::Find(const Val &dict, const char *key) {
	const Val *v = dict.Find(key);
	if (!v) {
		return nullptr;
	}
	const Val &r = Deref(*v);
	return r.t == Val::Null ? nullptr : &r;
}

// -- xref ---------------------------------------------------------------------------------------

size_t Doc::ResolvePos(int64_t off) const {
	if (off < 0) {
		return NPOS;
	}
	size_t cands[2] = {static_cast<size_t>(off), static_cast<size_t>(off) + base_};
	for (size_t c : cands) {
		if (c >= n_) {
			continue;
		}
		Lex lx {d_, n_, c};
		lx.SkipWs();
		size_t save = lx.pos;
		if (lx.Match("xref")) {
			return save;
		}
		lx.pos = save;
		int64_t a, b;
		if (lx.ReadInt(a) && lx.ReadInt(b) && lx.Match("obj")) {
			return save;
		}
	}
	return NPOS;
}

void Doc::ParseXrefTable(Lex &lx, Val &trailer, std::unordered_set<uint32_t> &freed) {
	for (;;) {
		if (lx.Match("trailer")) {
			break;
		}
		int64_t start = 0, count = 0;
		if (!lx.ReadInt(start) || !lx.ReadInt(count) || start < 0 || count < 0) {
			Fail("pdf.malformed", "bad xref subsection header", ByteLoc(lx.pos));
		}
		if (static_cast<uint64_t>(count) > (n_ - std::min(lx.pos, n_)) / 6 + 1 || start + count > 0x7FFFFFFF) {
			Fail("pdf.malformed", "xref subsection larger than the file", ByteLoc(lx.pos));
		}
		for (int64_t i = 0; i < count; i++) {
			int64_t off = 0, gen = 0;
			if (!lx.ReadInt(off) || !lx.ReadInt(gen)) {
				Fail("pdf.malformed", "bad xref entry", ByteLoc(lx.pos));
			}
			lx.SkipWs();
			if (lx.pos >= n_ || (d_[lx.pos] != 'n' && d_[lx.pos] != 'f')) {
				Fail("pdf.malformed", "bad xref entry type", ByteLoc(lx.pos));
			}
			bool inuse = d_[lx.pos++] == 'n';
			ctx_.ChargeNodes(1);
			Entry e {static_cast<uint8_t>(inuse && off > 0 ? 1 : 0), static_cast<uint64_t>(std::max<int64_t>(off, 0)),
			         static_cast<uint32_t>(gen & 0xFFFF)};
			if (xref_.emplace(static_cast<uint32_t>(start + i), e).second && e.type == 0) {
				freed.insert(static_cast<uint32_t>(start + i)); // this section's /XRefStm may supersede it
			}
		}
	}
	Val t = ParseValue(lx, 0);
	if (t.t != Val::Dict) {
		Fail("pdf.malformed", "trailer is not a dictionary", ByteLoc(lx.pos));
	}
	trailer = std::move(t);
}

void Doc::ParseXrefStream(size_t pos, Val &dict, const std::unordered_set<uint32_t> *freed) {
	struct Flag {
		bool &f;
		explicit Flag(bool &x) : f(x) { f = true; }
		~Flag() { f = false; }
	} flag(xref_loading_);
	auto o = LoadObjectAt(pos, -1);
	if (!o->stream) {
		Fail("pdf.malformed", "xref object is not a stream", ByteLoc(pos));
	}
	const Val *type = o->v.Find("Type");
	if (!type || type->t != Val::Name || type->s != "XRef") {
		Fail("pdf.malformed", "xref stream without /Type /XRef", ByteLoc(pos));
	}
	std::string data = Decode(*o, 0);
	const Val *W = o->v.Find("W");
	if (!W || W->t != Val::Arr || W->a.size() != 3) {
		Fail("pdf.malformed", "xref stream without /W [a b c]", ByteLoc(pos));
	}
	size_t w[3];
	for (int k = 0; k < 3; k++) {
		if (W->a[k].t != Val::Int || W->a[k].i < 0 || W->a[k].i > 8) {
			Fail("pdf.malformed", "bad /W in xref stream", ByteLoc(pos));
		}
		w[k] = static_cast<size_t>(W->a[k].i);
	}
	size_t rowlen = w[0] + w[1] + w[2];
	if (rowlen == 0) {
		Fail("pdf.malformed", "empty /W in xref stream", ByteLoc(pos));
	}
	const Val *Size = o->v.Find("Size");
	int64_t size = Size && Size->t == Val::Int ? Size->i : 0;
	std::vector<std::pair<int64_t, int64_t>> sections;
	const Val *Index = o->v.Find("Index");
	if (Index && Index->t == Val::Arr) {
		for (size_t k = 0; k + 1 < Index->a.size(); k += 2) {
			if (Index->a[k].t != Val::Int || Index->a[k + 1].t != Val::Int) {
				Fail("pdf.malformed", "bad /Index in xref stream", ByteLoc(pos));
			}
			sections.emplace_back(Index->a[k].i, Index->a[k + 1].i);
		}
	} else {
		sections.emplace_back(0, size);
	}
	size_t rows = data.size() / rowlen;
	size_t at = 0;
	auto field = [&](size_t width) {
		uint64_t v = 0;
		for (size_t k = 0; k < width; k++) {
			v = (v << 8) | static_cast<uint8_t>(data[at++]);
		}
		return v;
	};
	for (auto &sec : sections) {
		if (sec.first < 0 || sec.second < 0 || static_cast<uint64_t>(sec.second) > rows ||
		    sec.first + sec.second > 0x7FFFFFFF) {
			Fail("pdf.malformed", "xref stream section exceeds its data", ByteLoc(pos));
		}
		rows -= static_cast<size_t>(sec.second);
		for (int64_t k = 0; k < sec.second; k++) {
			uint64_t type_f = w[0] == 0 ? 1 : field(w[0]);
			uint64_t f2 = field(w[1]);
			uint64_t f3 = field(w[2]);
			ctx_.ChargeNodes(1);
			Entry e {0, 0, 0};
			if (type_f == 1) {
				e = Entry {1, f2, static_cast<uint32_t>(f3 & 0xFFFF)};
			} else if (type_f == 2) {
				if (f2 > 0x7FFFFFFF) {
					Fail("pdf.malformed", "bad object stream number in xref stream", ByteLoc(pos));
				}
				e = Entry {2, f2, static_cast<uint32_t>(std::min<uint64_t>(f3, 0x7FFFFFFF))};
			}
			uint32_t onum = static_cast<uint32_t>(sec.first + k);
			auto ins = xref_.emplace(onum, e);
			if (!ins.second && freed && e.type != 0 && ins.first->second.type == 0 && freed->count(onum)) {
				// hybrid-reference file: the table of the same section lists the object as free (it is "hidden"
				// from old readers); the /XRefStm section is where it really lives
				ins.first->second = e;
				hybrid_overrides_++;
			}
		}
	}
	dict = o->v;
}

void Doc::MergeTrailer(const Val &t) {
	const Val *enc = t.Find("Encrypt");
	if (enc && enc->t != Val::Null) {
		Fail("pdf.encrypted", "encrypted PDFs are not supported", "pdf:trailer");
	}
	const Val *size = t.Find("Size");
	if (size && size->t == Val::Int && size->i > 0 && static_cast<uint64_t>(size->i) > ctx_.limits().max_nodes) {
		Fail("pdf.absurd_size", "implausible /Size " + std::to_string(size->i) + " in the trailer", "pdf:trailer");
	}
	const Val *root = t.Find("Root");
	if (!have_root_ && root && root->t == Val::Ref) {
		root_ = *root;
		have_root_ = true;
	}
}

bool Doc::LoadXref() {
	size_t sx = NPOS;
	size_t p = n_ > 2048 ? n_ - 2048 : 0;
	while (true) {
		size_t f = FindBytes(d_, n_, p, n_, "startxref");
		if (f == NPOS) {
			break;
		}
		sx = f;
		p = f + 1;
	}
	if (sx == NPOS) {
		return false;
	}
	Lex lx {d_, n_, sx + 9};
	int64_t start = 0;
	if (!lx.ReadInt(start)) {
		return false;
	}
	try {
		std::set<size_t> seen;
		std::vector<int64_t> pending {start};
		size_t hops = 0;
		while (!pending.empty()) {
			int64_t off = pending.back();
			pending.pop_back();
			if (++hops > 4096) {
				Fail("pdf.malformed", "too many incremental updates", "pdf:trailer");
			}
			size_t pos = ResolvePos(off);
			if (pos == NPOS) {
				Fail("pdf.malformed", "xref offset does not point at an xref section",
				     ByteLoc(off < 0 ? 0 : static_cast<size_t>(off)));
			}
			if (!seen.insert(pos).second) {
				Fail("pdf.cycle", "cycle in the /Prev chain of cross-reference sections", ByteLoc(pos));
			}
			ctx_.CheckCancel();
			Lex xl {d_, n_, pos};
			Val tr;
			if (xl.Match("xref")) {
				std::unordered_set<uint32_t> freed;
				ParseXrefTable(xl, tr, freed);
				const Val *stm = tr.Find("XRefStm");
				if (stm && stm->t == Val::Int) {
					size_t sp = ResolvePos(stm->i);
					if (sp != NPOS && seen.insert(sp).second) {
						Val ignore;
						ParseXrefStream(sp, ignore, &freed);
					}
				}
			} else {
				ParseXrefStream(pos, tr, nullptr);
			}
			MergeTrailer(tr);
			const Val *prev = tr.Find("Prev");
			if (prev && (prev->t == Val::Int || prev->t == Val::Real) && prev->i > 0) {
				pending.push_back(prev->i);
			}
		}
	} catch (const EdiError &e) {
		if (e.diag.kind == DiagKind::Pdf && e.diag.rule == "pdf.malformed") {
			xref_.clear();
			have_root_ = false;
			return false;
		}
		throw;
	}
	return !xref_.empty();
}

void Doc::RegisterObjStms(const std::vector<std::pair<uint32_t, size_t>> &objstms) {
	for (auto &st : objstms) {
		try {
			ObjStm &os = GetObjStm(st.first);
			for (size_t k = 0; k < os.items.size(); k++) {
				uint32_t num = os.items[k].first;
				auto it = scan_.find(num);
				// a plain definition later in the file wins over this object stream
				if (it != scan_.end() && it->second.type == 1 && it->second.a > st.second) {
					continue;
				}
				scan_[num] = Entry {2, st.first, static_cast<uint32_t>(k)};
			}
		} catch (const EdiError &e) {
			if (e.diag.kind != DiagKind::Pdf || e.diag.rule == "pdf.encrypted") {
				throw;
			}
		}
	}
}

void Doc::EnsureScan() {
	if (scanned_) {
		return;
	}
	scanned_ = true;
	for (auto it = cache_.begin(); it != cache_.end();) {
		it = it->second ? std::next(it) : cache_.erase(it);
	}
	NextFinder stream_f {d_, n_, "stream"}, endobj_f {d_, n_, "endobj"}, endstream_f {d_, n_, "endstream"};
	std::vector<std::pair<uint32_t, size_t>> objstms;
	std::vector<size_t> xrefstms;
	size_t pos = 0;
	while (pos < n_) {
		size_t p = FindBytes(d_, n_, pos, n_, "obj");
		if (p == NPOS) {
			break;
		}
		pos = p + 3;
		if (p == 0 || !IsWs(d_[p - 1]) || (p + 3 < n_ && IsRegular(d_[p + 3]))) {
			continue;
		}
		// walk back: ws, generation digits, ws, number digits
		size_t q = p;
		while (q > 0 && IsWs(d_[q - 1])) {
			q--;
		}
		size_t ge = q;
		while (q > 0 && IsDigit(d_[q - 1])) {
			q--;
		}
		if (q == ge || ge - q > 5 || q == 0 || !IsWs(d_[q - 1])) {
			continue;
		}
		while (q > 0 && IsWs(d_[q - 1])) {
			q--;
		}
		size_t ne = q;
		while (q > 0 && IsDigit(d_[q - 1])) {
			q--;
		}
		if (q == ne || ne - q > 10) {
			continue;
		}
		if (q > 0 && !IsWs(d_[q - 1]) && !IsDelim(d_[q - 1])) {
			continue;
		}
		uint64_t num = 0;
		for (size_t k = q; k < ne; k++) {
			num = num * 10 + (d_[k] - '0');
		}
		if (num > 0x7FFFFFFF) {
			continue;
		}
		ctx_.ChargeNodes(1);
		scan_[static_cast<uint32_t>(num)] = Entry {1, q, 0};
		// does a stream follow before the object ends?
		size_t s = stream_f.At(pos);
		size_t e = endobj_f.At(pos);
		if (s == NPOS || (e != NPOS && e < s)) {
			continue;
		}
		size_t ds = s + 6;
		if (!(ds < n_ && (d_[ds] == '\r' || d_[ds] == '\n')) || !(IsWs(d_[s - 1]) || d_[s - 1] == '>')) {
			continue;
		}
		if (d_[ds] == '\r') {
			ds++;
		}
		if (ds < n_ && d_[ds] == '\n') {
			ds++;
		}
		// the dictionary text between "obj" and "stream"
		bool is_objstm = FindBytes(d_, n_, pos, s, "/ObjStm") != NPOS;
		bool is_xref = FindBytes(d_, n_, pos, s, "/XRef") != NPOS;
		size_t lp = FindBytes(d_, n_, pos, s, "/Length");
		size_t end = NPOS;
		if (lp != NPOS) {
			Lex ll {d_, s, lp + 7};
			int64_t len = 0;
			if (ll.ReadInt(len) && len >= 0 && static_cast<uint64_t>(len) <= n_ - ds && EndstreamFollows(ds + len)) {
				end = ds + static_cast<size_t>(len);
			}
		}
		if (end == NPOS) {
			size_t es = endstream_f.At(ds);
			end = es == NPOS ? n_ : es;
		}
		if (is_objstm) {
			objstms.emplace_back(static_cast<uint32_t>(num), q);
		}
		if (is_xref) {
			xrefstms.push_back(q);
		}
		pos = end;
	}
	// trailers: classic "trailer" dictionaries and xref stream dictionaries; the last /Root wins
	std::vector<Val> trailers;
	size_t tp = 0;
	size_t ntr = 0;
	size_t eof_runs = 0; // candidates whose parse ran into the end of the data
	while (true) {
		size_t f = FindBytes(d_, n_, tp, n_, "trailer");
		if (f == NPOS || ++ntr > 100000) {
			break;
		}
		tp = f + 7;
		Lex lx {d_, n_, tp};
		Skip(lx);
		if (lx.pos + 1 < n_ && d_[lx.pos] == '<' && d_[lx.pos + 1] == '<') {
			size_t before = eof_failures_;
			try {
				Val t = ParseValue(lx, 0);
				if (t.t == Val::Dict) {
					trailers.push_back(std::move(t));
				}
			} catch (const EdiError &err) {
				if (err.diag.kind != DiagKind::Pdf) {
					throw;
				}
			}
			// An unterminated construct that ran to EOF will do so again for the next candidate (they lie
			// inside it): after a few such runs the file has no more trailers worth looking for.
			if (eof_failures_ != before && ++eof_runs >= MAX_EOF_RUNS) {
				break;
			}
		}
	}
	for (size_t xp : xrefstms) {
		try {
			Lex lx {d_, n_, xp};
			int64_t a = 0, b = 0;
			lx.ReadInt(a);
			lx.ReadInt(b);
			lx.Match("obj");
			Val t = ParseValue(lx, 0);
			if (t.t == Val::Dict) {
				trailers.push_back(std::move(t));
			}
		} catch (const EdiError &err) {
			if (err.diag.kind != DiagKind::Pdf) {
				throw;
			}
		}
	}
	for (auto &t : trailers) {
		const Val *enc = t.Find("Encrypt");
		if (enc && enc->t != Val::Null) {
			Fail("pdf.encrypted", "encrypted PDFs are not supported", "pdf:trailer");
		}
		const Val *root = t.Find("Root");
		if (root && root->t == Val::Ref) {
			root_ = *root; // later trailers override earlier ones
			have_root_ = true;
		}
	}
	RegisterObjStms(objstms);
}

// -- streams ------------------------------------------------------------------------------------

std::string Doc::Inflate(const uint8_t *in, size_t n, uint32_t num, uint64_t cap) {
	if (n > 0xFFFFFFFFull) {
		Fail("pdf.malformed", "stream too large", ObjLoc(num));
	}
	z_stream zs;
	std::memset(&zs, 0, sizeof(zs));
	if (inflateInit(&zs) != Z_OK) {
		Fail("pdf.malformed", "zlib initialisation failed", ObjLoc(num));
	}
	struct End {
		z_stream *z;
		~End() { inflateEnd(z); }
	} guard {&zs};
	zs.next_in = const_cast<Bytef *>(in);
	zs.avail_in = static_cast<uInt>(n);
	std::string out;
	std::vector<uint8_t> buf(65536); // heap: nested decodes must not stack 64 KiB frames
	const uint64_t budget = ctx_.limits().max_decoded_bytes;
	// first guess: a few times the input, never more than what is left of the decoded budget
	{
		uint64_t left = budget > ctx_.decoded() ? budget - ctx_.decoded() : 0;
		uint64_t guess = std::min<uint64_t>(std::max<uint64_t>(buf.size(), 4ull * n), uint64_t(1) << 28);
		out.reserve(static_cast<size_t>(std::min<uint64_t>({guess, left, cap == UINT64_MAX ? guess : cap})));
	}
	for (;;) {
		zs.next_out = buf.data();
		zs.avail_out = static_cast<uInt>(buf.size());
		int rc = inflate(&zs, Z_NO_FLUSH);
		size_t produced = buf.size() - zs.avail_out;
		if (produced) {
			if (out.size() + produced > cap) {
				Fail("pdf.too_large", "decoded stream is larger than the " + std::to_string(cap) + " bytes allowed here",
				     ObjLoc(num));
			}
			ctx_.ChargeDecoded(produced); // stops a bomb before it is allocated
			if (out.capacity() < out.size() + produced) {
				// grow geometrically, but never past what the budget still allows (no 2x overshoot of a big stream)
				uint64_t left = budget > ctx_.decoded() ? budget - ctx_.decoded() : 0;
				uint64_t want = std::max<uint64_t>(out.size() + produced, uint64_t(out.capacity()) * 2);
				out.reserve(static_cast<size_t>(std::min<uint64_t>(want, out.size() + produced + left)));
			}
			out.append(reinterpret_cast<char *>(buf.data()), produced);
		}
		ctx_.CheckCancel();
		if (rc == Z_STREAM_END) {
			break;
		}
		if (rc == Z_DATA_ERROR && zs.msg && std::strstr(zs.msg, "incorrect data check")) {
			break; // all data was decoded; only the Adler-32 is wrong
		}
		if (rc == Z_OK && (produced > 0 || zs.avail_in > 0)) {
			continue;
		}
		if (rc == Z_OK || rc == Z_BUF_ERROR) {
			Fail("pdf.malformed", "truncated flate stream", ObjLoc(num));
		}
		Fail("pdf.malformed", "corrupt flate stream", ObjLoc(num));
	}
	return out;
}

std::string Doc::Predict(std::string data, const Val *parms, uint32_t num) {
	int64_t pred = 1, colors = 1, bpc = 8, columns = 1;
	if (parms && parms->t == Val::Dict) {
		auto geti = [&](const char *k, int64_t &out) {
			const Val *v = Find(*parms, k);
			if (v && v->t == Val::Int) {
				out = v->i;
			}
		};
		geti("Predictor", pred);
		geti("Colors", colors);
		geti("BitsPerComponent", bpc);
		geti("Columns", columns);
	}
	if (pred <= 1) {
		return data;
	}
	if (pred == 2) {
		Fail("pdf.unsupported_filter", "TIFF predictor is not supported", ObjLoc(num));
	}
	if (pred < 10 || pred > 15 || colors < 1 || colors > 32 || columns < 1 || columns > (1 << 24) ||
	    (bpc != 1 && bpc != 2 && bpc != 4 && bpc != 8 && bpc != 16)) {
		Fail("pdf.malformed", "invalid /DecodeParms for the predictor", ObjLoc(num));
	}
	size_t rowbytes = static_cast<size_t>((colors * bpc * columns + 7) / 8);
	size_t bpp = static_cast<size_t>(std::max<int64_t>(1, (colors * bpc + 7) / 8));
	std::string out;
	out.reserve(data.size());
	std::vector<uint8_t> prev(std::min(rowbytes, data.size()), 0), cur;
	size_t at = 0;
	while (at < data.size()) {
		uint8_t ft = static_cast<uint8_t>(data[at++]);
		size_t len = std::min(rowbytes, data.size() - at);
		cur.assign(data.begin() + at, data.begin() + at + len);
		at += len;
		if (prev.size() < len) {
			prev.resize(len, 0);
		}
		for (size_t k = 0; k < len; k++) {
			int a = k >= bpp ? cur[k - bpp] : 0;
			int b = prev[k];
			int c = k >= bpp ? prev[k - bpp] : 0;
			int add = 0;
			switch (ft) {
			case 0:
				break;
			case 1:
				add = a;
				break;
			case 2:
				add = b;
				break;
			case 3:
				add = (a + b) / 2;
				break;
			case 4: {
				int pp = a + b - c, pa = std::abs(pp - a), pb = std::abs(pp - b), pc = std::abs(pp - c);
				add = (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
				break;
			}
			default:
				Fail("pdf.malformed", "invalid PNG predictor row type", ObjLoc(num));
			}
			cur[k] = static_cast<uint8_t>(cur[k] + add);
		}
		out.append(reinterpret_cast<char *>(cur.data()), len);
		prev = cur;
	}
	return out;
}

std::string Doc::Decode(const Obj &o, uint32_t num, uint64_t cap) {
	const uint8_t *raw = d_ + o.off;
	std::vector<std::string> filters;
	std::vector<const Val *> parms;
	const Val *F = Find(o.v, "Filter");
	const Val *P = Find(o.v, "DecodeParms");
	if (!P) {
		P = Find(o.v, "DP");
	}
	if (F) {
		if (F->t == Val::Name) {
			filters.push_back(F->s);
			const Val *p0 = nullptr;
			if (P && P->t == Val::Dict) {
				p0 = P;
			} else if (P && P->t == Val::Arr && !P->a.empty()) {
				p0 = &Deref(P->a[0]);
			}
			parms.push_back(p0);
		} else if (F->t == Val::Arr) {
			if (F->a.size() > 8) {
				Fail("pdf.malformed", "too many stream filters", ObjLoc(num));
			}
			for (size_t k = 0; k < F->a.size(); k++) {
				const Val &f = Deref(F->a[k]);
				if (f.t != Val::Name) {
					Fail("pdf.malformed", "bad /Filter entry", ObjLoc(num));
				}
				filters.push_back(f.s);
				const Val *pk = nullptr;
				if (P && P->t == Val::Arr && k < P->a.size()) {
					pk = &Deref(P->a[k]);
				} else if (P && P->t == Val::Dict && F->a.size() == 1) {
					pk = P;
				}
				parms.push_back(pk);
			}
		} else {
			Fail("pdf.malformed", "bad /Filter", ObjLoc(num));
		}
	}
	if (filters.empty()) {
		if (o.len > cap) {
			Fail("pdf.too_large", "stream is larger than the " + std::to_string(cap) + " bytes allowed here", ObjLoc(num));
		}
		ctx_.ChargeDecoded(o.len);
		return std::string(reinterpret_cast<const char *>(raw), o.len);
	}
	std::string cur;
	for (size_t k = 0; k < filters.size(); k++) {
		const std::string &f = filters[k];
		if (f != "FlateDecode" && f != "Fl") {
			Fail("pdf.unsupported_filter", "unsupported stream filter /" + Safe(f), ObjLoc(num));
		}
		std::string out = k == 0 ? Inflate(raw, o.len, num, cap)
		                         : Inflate(reinterpret_cast<const uint8_t *>(cur.data()), cur.size(), num, cap);
		cur = Predict(std::move(out), parms[k], num);
	}
	return cur;
}

// -- catalogue ----------------------------------------------------------------------------------

const Val *Doc::FindCatalogue() {
	// last resort for damaged files: the highest-numbered object with /Type /Catalog
	std::vector<uint32_t> nums;
	for (auto &kv : scan_) {
		nums.push_back(kv.first);
	}
	std::sort(nums.begin(), nums.end(), std::greater<uint32_t>());
	size_t eof_runs = 0;
	for (uint32_t num : nums) {
		const Obj *o = nullptr;
		size_t before = eof_failures_;
		try {
			o = Get(num);
		} catch (const EdiError &e) {
			if (e.diag.kind != DiagKind::Pdf || e.diag.rule == "pdf.encrypted") {
				throw; // limits and encryption stop the read; malformed and cyclic objects are just skipped
			}
			if (eof_failures_ != before && ++eof_runs >= MAX_EOF_RUNS) {
				break; // 'N 0 obj (' x N: every candidate would run to EOF again
			}
			continue;
		}
		if (o && o->v.t == Val::Dict) {
			const Val *t = o->v.Find("Type");
			if (t && t->t == Val::Name && t->s == "Catalog") {
				return &o->v;
			}
		}
	}
	return nullptr;
}

// -- XMP ----------------------------------------------------------------------------------------

//! First `c` in s[from, from + window), or npos. Every XMP search is windowed: an unbounded find() restarted at
//! each of N candidates is O(N^2) on a hostile packet.
size_t FindIn(const std::string &s, char c, size_t from, size_t window) {
	if (from >= s.size()) {
		return std::string::npos;
	}
	size_t end = std::min(s.size(), from + window);
	const void *p = std::memchr(s.data() + from, static_cast<unsigned char>(c), end - from);
	return p ? static_cast<size_t>(static_cast<const char *>(p) - s.data()) : std::string::npos;
}

std::string XmlUnescape(const std::string &s, ParseContext &ctx) {
	std::string out;
	out.reserve(s.size());
	for (size_t i = 0; i < s.size(); i++) {
		if ((i & 0xFFFF) == 0) {
			ctx.CheckCancel();
		}
		if (s[i] == '&') {
			size_t e = FindIn(s, ';', i, 11); // an entity is at most "&#x10FFFF;" = 10 characters after '&'
			if (e != std::string::npos) {
				std::string ent = s.substr(i + 1, e - i - 1);
				if (ent == "amp") {
					out += '&';
				} else if (ent == "lt") {
					out += '<';
				} else if (ent == "gt") {
					out += '>';
				} else if (ent == "quot") {
					out += '"';
				} else if (ent == "apos") {
					out += '\'';
				} else if (ent.size() > 1 && ent[0] == '#') {
					long cp = ent[1] == 'x' ? std::strtol(ent.c_str() + 2, nullptr, 16)
					                        : std::strtol(ent.c_str() + 1, nullptr, 10);
					if (cp > 0 && cp < 0x110000) {
						AppendUtf8(out, static_cast<uint32_t>(cp));
					}
				} else {
					out += s.substr(i, e - i + 1);
				}
				i = e;
				continue;
			}
		}
		out += s[i];
	}
	return out;
}

std::string Trim(const std::string &s) {
	size_t a = 0, b = s.size();
	while (a < b && IsWs(static_cast<uint8_t>(s[a]))) {
		a++;
	}
	while (b > a && IsWs(static_cast<uint8_t>(s[b - 1]))) {
		b--;
	}
	return s.substr(a, b - a);
}

//! Value of `<qname>text</qname>` or `qname="text"` in an XMP packet; "" if absent.
std::string XmpValue(const std::string &x, const std::string &qname, ParseContext &ctx) {
	size_t p = 0;
	size_t rounds = 0;
	while ((p = x.find(qname, p)) != std::string::npos) {
		if ((++rounds & 0x3FF) == 0) {
			ctx.CheckCancel();
		}
		size_t after = p + qname.size();
		char before = p > 0 ? x[p - 1] : ' ';
		char next = after < x.size() ? x[after] : ' ';
		p = after;
		if (before == '<') {
			if (next != '>' && !IsWs(static_cast<uint8_t>(next))) {
				continue;
			}
			size_t gt = FindIn(x, '>', after, 4096); // a start tag is short
			if (gt == std::string::npos) {
				return "";
			}
			if (x[gt - 1] == '/') {
				continue;
			}
			size_t lt = x.find('<', gt + 1);
			if (lt == std::string::npos) {
				return "";
			}
			std::string v = Trim(x.substr(gt + 1, lt - gt - 1));
			if (!v.empty()) {
				return XmlUnescape(v, ctx);
			}
		} else if (IsWs(static_cast<uint8_t>(before))) {
			size_t q = after;
			while (q < x.size() && IsWs(static_cast<uint8_t>(x[q]))) {
				q++;
			}
			if (q >= x.size() || x[q] != '=') {
				continue;
			}
			q++;
			while (q < x.size() && IsWs(static_cast<uint8_t>(x[q]))) {
				q++;
			}
			if (q >= x.size() || (x[q] != '"' && x[q] != '\'')) {
				continue;
			}
			size_t e = x.find(x[q], q + 1);
			if (e == std::string::npos) {
				return "";
			}
			return XmlUnescape(Trim(x.substr(q + 1, e - q - 1)), ctx);
		}
	}
	return "";
}

void Doc::ParseXmpFields(PdfInfo &info) {
	const std::string &x = info.xmp;
	std::vector<std::string> prefixes;
	size_t p = 0;
	size_t rounds = 0;
	while (prefixes.size() < 8 && (p = x.find("xmlns:", p)) != std::string::npos) {
		if ((++rounds & 0x3FF) == 0) {
			ctx_.CheckCancel();
		}
		p += 6;
		size_t eq = FindIn(x, '=', p, 33); // a prefix is at most 32 characters
		if (eq == std::string::npos) {
			continue;
		}
		size_t q = eq + 1;
		if (q >= x.size() || (x[q] != '"' && x[q] != '\'')) {
			continue;
		}
		size_t e = FindIn(x, x[q], q + 1, 200);
		if (e == std::string::npos) {
			continue;
		}
		std::string uri = x.substr(q + 1, e - q - 1);
		if ((uri.compare(0, 18, "urn:factur-x:pdfa:") == 0 || uri.compare(0, 17, "urn:zugferd:pdfa:") == 0 ||
		     uri.compare(0, 14, "urn:ferd:pdfa:") == 0) &&
		    uri.find(":CrossIndustryDocument:") != std::string::npos) {
			prefixes.push_back(Trim(x.substr(p, eq - p)));
		}
	}
	if (prefixes.empty()) {
		prefixes.push_back("fx");
	}
	auto get = [&](const char *name) {
		for (auto &pre : prefixes) {
			std::string v = XmpValue(x, pre + ":" + name, ctx_);
			if (!v.empty()) {
				return v;
			}
		}
		return std::string();
	};
	info.fx_document_type = get("DocumentType");
	info.fx_document_file_name = get("DocumentFileName");
	info.fx_version = get("Version");
	info.fx_conformance_level = get("ConformanceLevel");
}

std::string Doc::XmpOf(const Val &root) {
	const Val *m = root.Find("Metadata");
	if (!m || m->t != Val::Ref) {
		return "";
	}
	const Obj *o = Get(static_cast<uint32_t>(m->i));
	if (!o || !o->stream) {
		return "";
	}
	try {
		return Decode(*o, static_cast<uint32_t>(m->i), MAX_XMP); // bigger than 1 MiB: pdf.too_large, XMP ignored
	} catch (const EdiError &e) {
		if (e.diag.kind != DiagKind::Pdf || e.diag.rule == "pdf.encrypted") {
			throw;
		}
		return ""; // unreadable XMP is not fatal
	}
}

// -- main ---------------------------------------------------------------------------------------

PdfInfo Doc::Run(const PdfSelection &sel) {
	ctx_.CheckInput(n_);
	size_t h = FindBytes(d_, n_, 0, std::min<size_t>(n_, 1024), "%PDF-");
	if (h == NPOS) {
		Fail("pdf.malformed", "not a PDF file (no %PDF- header)", ByteLoc(0));
	}
	base_ = h;
	PdfInfo info;
	info.is_pdf = true;
	for (size_t k = h + 5; k < n_ && k < h + 13 && (IsDigit(d_[k]) || d_[k] == '.'); k++) {
		info.version += static_cast<char>(d_[k]);
	}

	if (!LoadXref()) {
		xref_.clear();
		EnsureScan();
	}
	auto resolve_root = [&]() -> const Val * {
		if (!have_root_) {
			return nullptr;
		}
		const Val &r = Deref(root_);
		return r.t == Val::Dict ? &r : nullptr;
	};
	const Val *root = resolve_root();
	if (!root && !scanned_) {
		EnsureScan();
		root = resolve_root();
	}
	if (!root && scanned_) {
		root = FindCatalogue();
	}
	if (xref_.empty() && scan_.empty()) {
		Fail("pdf.malformed", "no PDF objects found", ByteLoc(h));
	}
	if (!root) {
		return info; // a PDF without a readable catalogue: no attachments
	}

	// ---- collect filespecs: /Names /EmbeddedFiles name tree, then /AF
	struct Spec {
		const Val *dict;
		std::string treename;
	};
	std::vector<Spec> specs;
	std::unordered_set<uint32_t> seen_specs;
	auto add = [&](const Val &v, const std::string &treename) {
		if (v.t == Val::Ref && !seen_specs.insert(static_cast<uint32_t>(v.i)).second) {
			return;
		}
		const Val &dct = Deref(v);
		if (dct.t != Val::Dict) {
			return;
		}
		const Val *ef = Find(dct, "EF");
		if (!ef || ef->t != Val::Dict) {
			return; // a filespec that embeds nothing (a link, a /AF entry for a web resource) is not an attachment
		}
		specs.push_back(Spec {&dct, treename});
		ctx_.CheckAttachments(static_cast<uint32_t>(specs.size())); // fails, never truncates
	};
	const Val *names = Find(*root, "Names");
	const Val *ef_tree = names && names->t == Val::Dict ? names->Find("EmbeddedFiles") : nullptr;
	if (ef_tree) {
		struct Item {
			const Val *v;
			uint32_t depth;
		};
		std::vector<Item> stack {{ef_tree, 0}};
		std::unordered_set<uint32_t> visited;
		while (!stack.empty()) {
			Item it = stack.back();
			stack.pop_back();
			if (it.v->t == Val::Ref && !visited.insert(static_cast<uint32_t>(it.v->i)).second) {
				Fail("pdf.cycle", "cycle in the EmbeddedFiles name tree", ObjLoc(static_cast<uint32_t>(it.v->i)));
			}
			const Val &node = Deref(*it.v);
			if (node.t != Val::Dict) {
				continue;
			}
			ctx_.CheckDepth(it.depth);
			ctx_.ChargeNodes(1);
			const Val *nm = Find(node, "Names");
			if (nm && nm->t == Val::Arr) {
				for (size_t k = 0; k + 1 < nm->a.size(); k += 2) {
					const Val &key = Deref(nm->a[k]);
					add(nm->a[k + 1], key.t == Val::Str ? TextString(key.s) : std::string());
				}
			}
			const Val *kids = Find(node, "Kids");
			if (kids && kids->t == Val::Arr) {
				for (size_t k = kids->a.size(); k > 0; k--) {
					stack.push_back(Item {&kids->a[k - 1], it.depth + 1});
				}
			}
		}
	}
	const Val *af = Find(*root, "AF");
	if (af && af->t == Val::Arr) {
		for (auto &item : af->a) {
			add(item, std::string());
		}
	}

	// ---- read each attachment
	std::vector<uint32_t> stream_nums;
	for (auto &sp : specs) {
		const Val &fs = *sp.dict;
		const Val *ef = Find(fs, "EF"); // a dictionary: add() checked
		const Val *fref = ef->Find("F");
		if (!fref) {
			fref = ef->Find("UF");
		}
		if (!fref || fref->t != Val::Ref) {
			continue;
		}
		uint32_t snum = static_cast<uint32_t>(fref->i);
		const Obj *so = Get(snum);
		if (!so || !so->stream) {
			continue;
		}
		PdfAttachment att;
		const Val *nm = Find(fs, "UF");
		if (!nm || nm->t != Val::Str) {
			nm = Find(fs, "F");
		}
		att.name = ToValidUtf8(nm && nm->t == Val::Str ? TextString(nm->s) : sp.treename);
		const Val *rel = Find(fs, "AFRelationship");
		if (rel && rel->t == Val::Name) {
			att.relationship = ToValidUtf8(rel->s);
		}
		const Val *desc = Find(fs, "Desc");
		if (desc && desc->t == Val::Str) {
			att.description = ToValidUtf8(TextString(desc->s));
		}
		const Val *sub = Find(so->v, "Subtype");
		if (sub && sub->t == Val::Name) {
			att.mime = ToValidUtf8(sub->s);
		}
		info.attachments.push_back(std::move(att));
		stream_nums.push_back(snum);
	}

	// ---- decode: the selector sees metadata only, so unselected (possibly huge) streams are never inflated.
	// One attachment failing on its own (bad stream, over the remaining budget) does not lose the others.
	std::vector<size_t> order;
	for (size_t i = 0; i < info.attachments.size(); i++) {
		if (!sel.decode_if || sel.decode_if(info.attachments[i])) {
			order.push_back(i);
		}
	}
	if (sel.rank) {
		std::vector<int> rk(info.attachments.size(), 0);
		for (size_t i : order) {
			rk[i] = sel.rank(info.attachments[i]);
		}
		std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return rk[a] < rk[b]; });
	}
	for (size_t i : order) {
		PdfAttachment &att = info.attachments[i];
		const uint64_t before = ctx_.decoded();
		try {
			if (ctx_.DecodedBudgetExhausted()) {
				ThrowLimit("limit.decoded_bytes", "decompressed-content budget of the document is used up");
			}
			const Obj *so = Get(stream_nums[i]);
			if (!so || !so->stream) {
				Fail("pdf.malformed", "embedded file stream is gone", ObjLoc(stream_nums[i]));
			}
			att.content = Decode(*so, stream_nums[i]);
			att.decoded = true;
		} catch (const EdiError &e) {
			static const char *const PER_ATTACHMENT[] = {"pdf.malformed", "pdf.unsupported_filter", "pdf.too_large",
			                                             "limit.decoded_bytes"};
			bool local = false;
			for (auto r : PER_ATTACHMENT) {
				local = local || e.diag.rule == r;
			}
			if (!local) {
				throw;
			}
			ctx_.RollbackDecoded(before);
			att.content.clear();
			att.content.shrink_to_fit();
			att.decoded = false;
			std::string msg = "[" + e.diag.rule + "] " + e.diag.message;
			if (msg.size() > 200) {
				msg.resize(200);
			}
			att.decode_error = ToValidUtf8(msg);
			continue;
		}
	}

	info.hybrid_overrides = hybrid_overrides_;
	info.xmp = ToValidUtf8(XmpOf(*root));
	if (!info.xmp.empty()) {
		ParseXmpFields(info);
		info.fx_document_type = ToValidUtf8(info.fx_document_type);
		info.fx_document_file_name = ToValidUtf8(info.fx_document_file_name);
		info.fx_version = ToValidUtf8(info.fx_version);
		info.fx_conformance_level = ToValidUtf8(info.fx_conformance_level);
	}
	return info;
}

} // namespace

bool LooksLikePdf(ByteView bytes) {
	if (!bytes.data) {
		return false;
	}
	return FindBytes(bytes.data, bytes.size, 0, std::min<size_t>(bytes.size, 1024), "%PDF-") != NPOS;
}

namespace {
PdfInfo ReadPdfImpl(ByteView bytes, ParseContext &ctx, const PdfSelection &sel) {
	try {
		Doc doc(bytes, ctx);
		return doc.Run(sel);
	} catch (const EdiError &) {
		throw;
	} catch (const std::bad_alloc &) {
		Fail("pdf.malformed", "out of memory while reading the PDF", "pdf:");
	} catch (const std::exception &e) {
		Fail("pdf.malformed", std::string("internal error while reading the PDF: ") + Safe(e.what()), "pdf:");
	}
}
} // namespace

PdfInfo ReadPdf(ByteView bytes, ParseContext &ctx) {
	return ReadPdfImpl(bytes, ctx, PdfSelection());
}

PdfInfo ReadPdf(ByteView bytes, ParseContext &ctx, const std::function<bool(const PdfAttachment &meta)> &decode_if) {
	PdfSelection sel;
	sel.decode_if = decode_if;
	return ReadPdfImpl(bytes, ctx, sel);
}

PdfInfo ReadPdf(ByteView bytes, ParseContext &ctx, const PdfSelection &selection) {
	return ReadPdfImpl(bytes, ctx, selection);
}

} // namespace edi
