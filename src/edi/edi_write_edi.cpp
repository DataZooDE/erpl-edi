// EDIFACT INVOIC and X12 810 writers (ADR 0006, decisions 11-18). The writer is the inverse of the reader in
// edi_map_edi.cpp: every value goes where MapEdifactInvoic / MapX12Invoice read it from, so the self-check (read the
// interchange back, compare) holds by construction and finds the cases where it does not.
//
// The path table of decision 15 is the Ledger: each model path is written (carried, compared by the self-check),
// derived (the message implies it: a total, a default), refused (a Write error already names it) or left to the sweep,
// which reports every filled path nobody took as write.not_carried, or as an Info note for routing metadata. A value
// is therefore never dropped silently, and a new model field is not carried until a writer takes it.
#include "edi_write_edi.hpp"

#include "edi_complete.hpp"
#include "edi_decimal.hpp"
#include "edi_map.hpp"
#include "edi_segments.hpp"
#include "edi_structure.hpp"

#include <algorithm>
#include <cstdio>
#include <map>
#include <set>

namespace edi {

namespace {

std::string Idx(const std::string &path, size_t i) {
	return path + "[" + std::to_string(i + 1) + "]";
}

bool IsZeroOrEmpty(const std::string &s) {
	Decimal d;
	return s.empty() || (Decimal::Parse(s, d) && d.IsZero());
}

std::string CodePoint(uint32_t cp) {
	char buf[16];
	std::snprintf(buf, sizeof(buf), "U+%04X", cp);
	return buf;
}

//! UTF-8 to code points; false for bytes that are not UTF-8.
bool DecodeUtf8(const std::string &s, std::vector<uint32_t> &out) {
	for (size_t i = 0; i < s.size();) {
		auto c = static_cast<unsigned char>(s[i]);
		size_t n = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
		if (n == 0 || i + n > s.size()) {
			return false;
		}
		uint32_t cp = n == 1 ? c : n == 2 ? (c & 0x1F) : n == 3 ? (c & 0x0F) : (c & 0x07);
		for (size_t k = 1; k < n; k++) {
			auto d = static_cast<unsigned char>(s[i + k]);
			if ((d >> 6) != 0x2) {
				return false;
			}
			cp = (cp << 6) | (d & 0x3F);
		}
		static const uint32_t min_for[] = {0, 0, 0x80, 0x800, 0x10000};
		if (cp < min_for[n] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
			return false;
		}
		out.push_back(cp);
		i += n;
	}
	return true;
}

//! Greedy split of `v` at single spaces into pieces of at most `max` characters. The reader joins the pieces with one
//! space and does not trim them, so a run of spaces survives: the extra spaces stay at the end of a piece. False when a
//! piece would be empty or a word is longer than `max`. With `stop_at_long_word`, such a word ends the pieces instead,
//! cut to `max` (what allow_lossy keeps).
bool Pieces(const std::string &v, size_t max, std::vector<std::string> &pieces, bool stop_at_long_word) {
	pieces.clear();
	std::string cur;
	bool open = false; // cur holds the start of a piece, possibly empty
	size_t start = 0;
	while (true) {
		auto end = v.find(' ', start);
		auto word = v.substr(start, end == std::string::npos ? std::string::npos : end - start);
		if (word.size() > max) {
			if (!stop_at_long_word) {
				return false;
			}
			if (open && !cur.empty()) {
				pieces.push_back(cur);
			}
			pieces.push_back(word.substr(0, max));
			return true;
		}
		if (!open) {
			cur = word;
			open = true;
		} else if (cur.size() + 1 + word.size() <= max) {
			cur += ' ' + word;
		} else {
			if (cur.empty()) {
				return false; // a piece of nothing would not come back
			}
			pieces.push_back(cur);
			cur = word;
		}
		if (end == std::string::npos) {
			break;
		}
		start = end + 1;
	}
	if (cur.empty()) {
		return false;
	}
	pieces.push_back(cur);
	return true;
}

//! The value in at most `n` pieces that join back to it. False when it does not fit.
bool SplitText(const std::string &v, size_t max, size_t n, std::vector<std::string> &pieces) {
	if (v.size() <= max) {
		pieces = {v};
		return true;
	}
	return Pieces(v, max, pieces, false) && pieces.size() <= n;
}

//! What allow_lossy keeps of a value that does not fit: the first `n` pieces, a too long word cut to `max`.
std::vector<std::string> CutText(const std::string &v, size_t max, size_t n) {
	std::vector<std::string> pieces;
	Pieces(v, max, pieces, true);
	while (!pieces.empty() && pieces.back().empty()) {
		pieces.pop_back();
	}
	if (pieces.size() > n) {
		pieces.resize(n);
	}
	return pieces;
}

// ---- the path table ---------------------------------------------------------------------------------------------

class Ledger {
public:
	Ledger(EdiTarget target, const std::string &version, bool lossy) : target_(target), lossy_(lossy) {
		name_ = target == EdiTarget::Edifact ? "EDIFACT INVOIC " + version : "X12 810 " + version;
	}

	//! A text value in `n` components of at most `max` characters, split at single spaces.
	std::vector<std::string> Text(const std::string &path, const std::string &value, size_t max, size_t n = 1) {
		std::string enc;
		if (value.empty() || !Encode(path, value, enc)) {
			return {};
		}
		std::vector<std::string> pieces;
		if (SplitText(enc, max, n, pieces)) {
			carried.insert(path);
			return pieces;
		}
		std::string room = n == 1 ? std::to_string(max) + " characters" : std::to_string(n) + " × " + std::to_string(max) +
		                                                                       " characters, cut at single spaces";
		if (!lossy_) {
			Problem("write.not_carried", path,
			        path + " does not fit: " + name_ + " holds " + room +
			            " here; shorten it, or pass allow_lossy := true to cut it",
			        Severity::Error);
			refused.insert(path);
			return {};
		}
		Problem("write.not_carried", path, path + " does not fit (" + room + "); it was cut (allow_lossy)",
		        Severity::Warning);
		dropped.push_back(path);
		return CutText(enc, max, n);
	}
	std::string Text1(const std::string &path, const std::string &value, size_t max, size_t min = 1) {
		auto pieces = Text(path, value, max, 1);
		if (!pieces.empty() && pieces[0].size() < min) {
			Value(path, path + " '" + value + "' has " + std::to_string(pieces[0].size()) + " characters; " + name_ +
			                " needs at least " + std::to_string(min) + " here");
			carried.erase(path);
			return std::string();
		}
		return pieces.empty() ? std::string() : pieces[0];
	}

	//! A code or identifier of `min` to `max` characters: never shortened, never padded.
	std::string Code(const std::string &path, const std::string &value, size_t max, size_t min = 1) {
		std::string enc;
		if (value.empty() || !Encode(path, value, enc)) {
			return std::string();
		}
		if (enc.size() < min) {
			Value(path, path + " '" + value + "' has " + std::to_string(enc.size()) + " characters; " + name_ +
			                " needs at least " + std::to_string(min) + " here");
			return std::string();
		}
		if (enc.size() > max) {
			Value(path, path + " '" + value + "' has " + std::to_string(enc.size()) + " characters; " + name_ +
			                " holds at most " + std::to_string(max) + " here, and an identifier is never shortened");
			return std::string();
		}
		carried.insert(path);
		return enc;
	}

	//! A number with at most `digits` digits (sign and decimal point not counted, as in EDIFACT n and X12 R).
	std::string Number(const std::string &path, const std::string &value, size_t digits) {
		if (value.empty()) {
			return value;
		}
		size_t count = 0;
		for (char c : value) {
			count += c >= '0' && c <= '9';
		}
		if (count > digits) {
			Value(path, path + " " + value + " has " + std::to_string(count) + " digits; " + name_ + " holds at most " +
			                std::to_string(digits) + " here");
			return std::string();
		}
		carried.insert(path);
		numeric.insert(path);
		return value;
	}

	//! A list the message repeats at most `max` times (the directory's segment and group repeats).
	void Repeats(const std::string &path, size_t count, size_t max, const char *what) {
		if (count > max) {
			Value(path, path + " makes " + std::to_string(count) + " " + what + "; " + name_ + " allows at most " +
			                std::to_string(max) + ": split the invoice, or join entries");
		}
	}

	//! A number written in another form (X12's implied decimals): compared by value.
	void Amount(const std::string &path) {
		carried.insert(path);
		numeric.insert(path);
	}

	void Derived(const std::string &path) {
		derived.insert(path);
	}
	void Value(const std::string &path, const std::string &message, const char *rule = "write.value") {
		Problem(rule, path, message, Severity::Error);
		refused.insert(path);
	}

	//! Every filled path nobody took: routing metadata is an Info note, content write.not_carried.
	void Sweep(const Invoice &completed) {
		Invoice copy = completed;
		std::set<std::string> routing_noted;
		auto unplaced = [&](const std::string &path) {
			if (!lossy_) {
				Problem("write.not_carried", path,
				        path + " has a value that " + name_ +
				            " has no place for; leave it NULL, or pass allow_lossy := true to leave it out",
				        Severity::Error);
				return;
			}
			Problem("write.not_carried", path, path + " has no place in " + name_ + "; it was left out (allow_lossy)",
			        Severity::Warning);
			dropped.push_back(path);
		};
		VisitInvoiceStrings(copy, [&](const std::string &path, std::string &value) {
			if (value.empty() || carried.count(path) || derived.count(path) || refused.count(path) ||
			    std::find(dropped.begin(), dropped.end(), path) != dropped.end()) {
				return;
			}
			auto routing = Routing(path);
			if (!routing.empty()) {
				if (routing_noted.insert(routing).second) {
					Problem("write.not_carried", routing,
					        routing + " is routing metadata of e-invoicing networks; an EDI interchange is addressed "
					                  "by its envelope (the sender and receiver options), so it is not written",
					        Severity::Info);
				}
				return;
			}
			unplaced(path);
		});
		// the bytes of an embedded file are no text the visitor walks; neither message has a place for them
		for (size_t i = 0; i < completed.attachments.size(); i++) {
			if (!completed.attachments[i].content.empty()) {
				unplaced(Idx("attachments", i) + ".content");
			}
		}
	}

	bool HasErrors() const {
		for (auto &d : problems) {
			if (d.severity == Severity::Error) {
				return true;
			}
		}
		return false;
	}

	std::vector<Diagnostic> problems;
	std::vector<std::string> dropped;
	std::set<std::string> carried, derived, refused;
	std::set<std::string> numeric; // numbers: compared by value ("19" is "19.00"); everything else as text
	//! A list entry that reads back at another index, because an entry before it is not written (or is read
	//! elsewhere): its source path prefix and the prefix it reads back under.
	std::vector<std::pair<std::string, std::string>> moved;
	void Moved(const std::string &from, const std::string &to) {
		if (from != to) {
			moved.emplace_back(from, to);
		}
	}

private:
	static std::string Routing(const std::string &path) {
		if (path == "specification_id" || path == "business_process") {
			return path;
		}
		if (path.compare(0, 9, "envelope.") == 0) {
			return "envelope";
		}
		auto at = path.find(".electronic_address.");
		if (at != std::string::npos) {
			return path.substr(0, at + 19);
		}
		return std::string();
	}

	//! The value in the interchange's repertoire (ISO 8859-1 for EDIFACT UNOC, printable ASCII without separators for
	//! X12), or a write.value error: characters are never replaced (decision 13).
	bool Encode(const std::string &path, const std::string &value, std::string &out) {
		std::vector<uint32_t> cps;
		std::string why, remedy = "fix the text at the source";
		if (!DecodeUtf8(value, cps)) {
			why = "is not valid UTF-8";
		}
		bool high = false;
		for (auto cp : cps) {
			if (!why.empty()) {
				break;
			}
			if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp < 0xA0)) {
				why = "holds the control character " + CodePoint(cp) + (cp == '\n' || cp == '\r' ? " (a line break)" : "") +
				      ", which " + name_ + " cannot carry";
				remedy = "fix the text at the source, or in the query: regexp_replace(<text>, '\\s+', ' ', 'g') turns "
				         "line breaks and tabs into spaces";
			} else if (target_ == EdiTarget::X12 && cp > 0x7E) {
				why = "holds " + CodePoint(cp) + ", which is not ASCII; X12 carries printable ASCII only";
			} else if (target_ == EdiTarget::X12 && (cp == '*' || cp == '~' || cp == '>' || cp == '^')) {
				why = std::string("holds '") + static_cast<char>(cp) +
				      "', a separator of the X12 interchange, and X12 has no escape character";
			} else if (cp > 0xFF) {
				why = "holds " + CodePoint(cp) + ", which is not in ISO 8859-1, the character set of the interchange (UNOC)";
			} else {
				high = high || cp >= 0x80;
				out.push_back(static_cast<char>(cp));
			}
		}
		if (why.empty() && high) {
			uint64_t first = 0;
			if (CountInvalidUtf8(reinterpret_cast<const uint8_t *>(out.data()), out.size(), first) == 0) {
				why = "reads as UTF-8 once written as ISO 8859-1 ('Ã¼' for 'ü'): it was most likely decoded twice";
			}
		}
		if (why.empty()) {
			return true;
		}
		out.clear();
		Value(path, path + " " + why + "; " + remedy);
		return false;
	}

	void Problem(const char *rule, const std::string &at, const std::string &message, Severity severity) {
		Diagnostic d;
		d.kind = DiagKind::Write;
		d.severity = severity;
		d.rule = rule;
		d.location = at;
		d.message = message;
		problems.push_back(std::move(d));
	}

	EdiTarget target_;
	bool lossy_;
	std::string name_;
};

// ---- segments ---------------------------------------------------------------------------------------------------

//! Segments from values already checked by the Ledger. Trailing empty components and elements are left out;
//! EDIFACT values are released with '?'.
class EdiOut {
public:
	using Element = std::vector<std::string>;
	explicit EdiOut(EdiTarget target) : target_(target) {
	}
	void Seg(const char *tag, std::vector<Element> elements) {
		for (auto &e : elements) {
			while (!e.empty() && e.back().empty()) {
				e.pop_back();
			}
		}
		while (!elements.empty() && elements.back().empty()) {
			elements.pop_back();
		}
		out += tag;
		for (auto &e : elements) {
			out += Edifact() ? '+' : '*';
			for (size_t c = 0; c < e.size(); c++) {
				if (c > 0) {
					out += Edifact() ? ':' : '>';
				}
				for (char ch : e[c]) {
					if (Edifact() && (ch == '?' || ch == '+' || ch == ':' || ch == '\'')) {
						out += '?';
					}
					out += ch;
				}
			}
		}
		out += Edifact() ? '\'' : '~';
		count++;
	}
	//! One element per value: Seg("BIG", {date, number}) for X12, where elements have no components.
	void Flat(const char *tag, const std::vector<std::string> &values) {
		std::vector<Element> elements;
		for (auto &v : values) {
			elements.push_back({v});
		}
		Seg(tag, std::move(elements));
	}
	std::string out;
	size_t count = 0;

private:
	bool Edifact() const {
		return target_ == EdiTarget::Edifact;
	}
	EdiTarget target_;
};

std::string CompactDate(const std::string &iso) { // YYYY-MM-DD → CCYYMMDD
	std::string out;
	for (char c : iso) {
		if (c != '-') {
			out += c;
		}
	}
	return out;
}

struct UnitPair {
	const char *rec20, *x12;
};
// UN/ECE Rec 20 ↔ X12 355, both ways: the codes whose meaning is the same in both lists (decision 16). Package
// units are Rec 21 codes, which the EN 16931 unit list writes with an X: XBX box, XCS case, XCT carton.
const UnitPair UNITS[] = {
    {"C62", "EA"}, {"H87", "PC"}, {"HUR", "HR"}, {"MIN", "MJ"}, {"DAY", "DA"}, {"WEE", "WK"}, {"MON", "MO"},
    {"ANN", "YR"}, {"KGM", "KG"}, {"GRM", "GR"}, {"LTR", "LT"}, {"MTR", "MR"}, {"DZN", "DZ"}, {"PR", "PR"},
    {"SET", "ST"}, {"XBX", "BX"}, {"XCT", "CT"}, {"XCS", "CA"}, {"XPK", "PK"}, {"XRO", "RL"}, {"LBR", "LB"}, {"FOT", "FT"},
    {"INH", "IN"}, {"GLL", "GA"}, {"KWH", "KH"},
};

// ---- EDIFACT INVOIC ---------------------------------------------------------------------------------------------

//! A sub-line has no place in either message, and leaving out only the link would be wrong: the reader adds every
//! line to the line total, completion only the top-level ones. So it is refused, also under allow_lossy.
void SubLine(Ledger &l, const InvoiceLine &line, const std::string &at) {
	if (!line.parent_line_id.empty()) {
		l.Value(at + ".parent_line_id", at + " is a sub-line of '" + line.parent_line_id +
		                                    "'; EDI readers add every line to the invoice's line total, so it cannot be "
		                                    "written: fold its amount into the parent line, or leave it out");
	}
}

// ---- other parties, as the reader sorts them ---------------------------------------------------------------------

bool HasOtherParty(const Invoice &v, const std::string &role) {
	for (auto &op : v.other_parties) {
		if (op.role == role && !op.party.empty()) {
			return true;
		}
	}
	return false;
}

//! Writes other_parties so that they read back as given: first the roles the reader does not know, in order, then
//! the first party of each role in `seconds` that may stand beside its main party, in the reader's order. Any other
//! entry (a role the reader would take as a main party, a repeated role, a role without a party) is not written,
//! and the sweep names it.
template <class Write>
void WriteOtherParties(const Invoice &v, Ledger &l, const std::set<std::string> &read_roles,
                       const std::vector<std::pair<std::string, bool>> &seconds, Write write) {
	size_t out = 0;
	auto put = [&](size_t i) {
		auto at = Idx("other_parties", i);
		auto role = l.Code(at + ".role", v.other_parties[i].role, 3);
		if (!role.empty()) {
			write(role, v.other_parties[i].party, at + ".party");
			l.Moved(at, Idx("other_parties", out++));
		}
	};
	for (size_t i = 0; i < v.other_parties.size(); i++) {
		auto &op = v.other_parties[i];
		if (!op.role.empty() && !read_roles.count(op.role) && !op.party.empty()) {
			put(i);
		}
	}
	for (auto &second : seconds) {
		for (size_t i = 0; second.second && i < v.other_parties.size(); i++) {
			if (v.other_parties[i].role == second.first && !v.other_parties[i].party.empty()) {
				put(i);
				break;
			}
		}
	}
}

class EdifactWriter {
public:
	EdifactWriter(const Invoice &v, Ledger &l, EdiOut &o) : v_(v), l_(l), o_(o) {
	}

	void Tax(const std::string &cat_path, const std::string &category, const std::string &rate_path,
	         const std::string &rate) {
		if (category.empty() && rate.empty()) {
			return;
		}
		o_.Seg("TAX", {{"7"}, {"VAT"}, {}, {}, {"", "", "", l_.Number(rate_path, rate, 17)}, {l_.Code(cat_path, category, 3)}});
	}

	void Allowance(const AllowanceCharge &a, const std::string &at) {
		auto reason = l_.Text(at + ".reason", a.reason, 35, 2);
		reason.resize(2);
		// an allowance's reason code is UNTDID 5189 (C552 5189), a charge's UNTDID 7161 (C214 7161); the text is C214 7160
		auto code = l_.Code(at + ".reason_code", a.reason_code, 3);
		o_.Seg("ALC", {{a.is_charge ? "C" : "A"}, {"", a.is_charge ? "" : code}, {}, {},
		               {a.is_charge ? code : "", "", "", reason[0], reason[1]}});
		if (!a.percent.empty()) {
			o_.Seg("PCD", {{a.is_charge ? "2" : "1", l_.Number(at + ".percent", a.percent, 10)}});
		}
		if (!a.amount.empty()) {
			o_.Seg("MOA", {{"8", l_.Number(at + ".amount", a.amount, 18)}});
		}
		if (!a.base_amount.empty()) {
			o_.Seg("MOA", {{"25", l_.Number(at + ".base_amount", a.base_amount, 18)}});
		}
		Tax(at + ".vat_category", a.vat_category, at + ".vat_rate", a.vat_rate);
		l_.Derived(at + ".is_charge");
	}

	void Party(const char *role, const edi::Party &p, const std::string &at, bool accounts) {
		if (p.empty()) {
			return;
		}
		parties_++; // one NAD group
		EdiOut::Element id;
		if (!p.ids.empty() && !p.ids[0].id.empty()) { // a scheme without its id: the sweep names it
			auto agency = p.ids[0].scheme.empty() ? std::string() : EdifactAgencyFor(p.ids[0].scheme);
			if (p.ids[0].scheme.empty() || !agency.empty()) { // another scheme: the sweep names it
				id = {l_.Code(Idx(at + ".ids", 0) + ".id", p.ids[0].id, 35), "", agency};
				if (!agency.empty()) {
					l_.carried.insert(Idx(at + ".ids", 0) + ".scheme");
				}
			}
		}
		auto name = l_.Text(at + ".name", p.name, 35, 5);
		EdiOut::Element street;
		for (size_t i = 0; i < p.address.lines.size() && i < 4; i++) {
			street.push_back(l_.Text1(Idx(at + ".address.lines", i), p.address.lines[i], 35));
		}
		o_.Seg("NAD", {{role}, id, {}, name, street, {l_.Text1(at + ".address.city", p.address.city, 35)},
		               {l_.Code(at + ".address.subdivision", p.address.subdivision, 9)},
		               {l_.Code(at + ".address.postcode", p.address.postcode, 9)},
		               {l_.Code(at + ".address.country", p.address.country, 3)}});
		if (accounts) {
			auto &acc = v_.payment.accounts;
			for (size_t i = 0; i < acc.size(); i++) {
				auto a = Idx("payment.accounts", i);
				// one component for both: a reader tells them apart by their shape, as erpl_edi's does
				std::string number;
				if (!acc[i].iban.empty() && !LooksLikeIban(acc[i].iban)) {
					l_.Value(a + ".iban", a + ".iban '" + acc[i].iban + "' is not an IBAN; another account number goes "
					                      "in account_number");
				} else if (!acc[i].iban.empty()) {
					number = l_.Code(a + ".iban", acc[i].iban, 35);
				} else if (LooksLikeIban(acc[i].account_number)) {
					l_.Value(a + ".account_number", a + ".account_number '" + acc[i].account_number +
					                                    "' is an IBAN; it goes in iban");
				} else {
					number = l_.Code(a + ".account_number", acc[i].account_number, 35);
				}
				o_.Seg("FII", {{"BF"}, {number, l_.Text1(a + ".name", acc[i].name, 35)}, {l_.Code(a + ".bic", acc[i].bic, 11)}});
			}
		}
		auto rff = [&](const char *q, const std::string &path, const std::string &value) {
			if (!value.empty()) {
				o_.Seg("RFF", {{q, l_.Code(path, value, 35)}});
			}
		};
		rff("VA", at + ".vat_id", p.vat_id);
		rff("FC", at + ".tax_number", p.tax_number);
		rff("XA", at + ".legal_id.id", p.legal_id.id);
		auto &c = p.contact;
		if (!c.name.empty() || !c.phone.empty() || !c.email.empty()) {
			o_.Seg("CTA", {{"IC"}, {"", l_.Text1(at + ".contact.name", c.name, 35)}});
			if (!c.phone.empty()) {
				o_.Seg("COM", {{l_.Code(at + ".contact.phone", c.phone, 512), "TE"}});
			}
			if (!c.email.empty()) {
				o_.Seg("COM", {{l_.Code(at + ".contact.email", c.email, 512), "EM"}});
			}
		}
	}

	//! The notes as FTX segments; returns how many were written.
	size_t Notes(const std::vector<Note> &notes, const std::string &at) {
		size_t out = 0; // FTX notes read back in order, without the ones not written
		for (size_t i = 0; i < notes.size(); i++) {
			auto n = Idx(at, i);
			if (notes[i].subject_code == "AAB") {
				continue; // FTX+AAB is the payment terms (payment.terms): the sweep names such a note
			}
			auto text = l_.Text(n + ".text", notes[i].text, 70, 5);
			if (text.empty()) {
				continue;
			}
			// 4451 is mandatory: a note without a subject is general information (AAI)
			auto subject = notes[i].subject_code.empty() ? std::string("AAI") : l_.Code(n + ".subject_code", notes[i].subject_code, 3);
			o_.Seg("FTX", {{subject}, {}, {}, text});
			l_.Moved(n, Idx(at, out++));
		}
		return out;
	}

	void Line(const InvoiceLine &line, const std::string &at) {
		SubLine(l_, line, at);
		EdiOut::Element gtin;
		if (!line.item.standard_id.id.empty() && line.item.standard_id.scheme == "0160") {
			gtin = {l_.Code(at + ".item.standard_id.id", line.item.standard_id.id, 35), "EN"};
			l_.carried.insert(at + ".item.standard_id.scheme");
		}
		o_.Seg("LIN", {{l_.Code(at + ".id", line.id, 6)}, {}, gtin});
		if (!line.item.seller_item_id.empty() || !line.item.buyer_item_id.empty()) {
			std::vector<EdiOut::Element> pia {{"5"}};
			if (!line.item.seller_item_id.empty()) {
				pia.push_back({l_.Code(at + ".item.seller_item_id", line.item.seller_item_id, 35), "SA"});
			}
			if (!line.item.buyer_item_id.empty()) {
				pia.push_back({l_.Code(at + ".item.buyer_item_id", line.item.buyer_item_id, 35), "BP"});
			}
			o_.Seg("PIA", std::move(pia));
		}
		auto name = l_.Text(at + ".item.name", line.item.name, 35, 2);
		if (!name.empty()) {
			name.resize(2);
			o_.Seg("IMD", {{"F"}, {}, {"", "", "", name[0], name[1]}});
			// the reader takes the first IMD as the name and joins the others: the description follows in pairs
			auto description = l_.Text(at + ".item.description", line.item.description, 35, 2 * 99);
			for (size_t i = 0; i < description.size(); i += 2) {
				o_.Seg("IMD", {{"F"}, {}, {"", "", "", description[i], i + 1 < description.size() ? description[i + 1] : ""}});
			}
		}
		if (!line.quantity.empty() || !line.unit.empty()) {
			o_.Seg("QTY", {{"47", l_.Number(at + ".quantity", line.quantity, 15), l_.Code(at + ".unit", line.unit, 3)}});
		}
		l_.Repeats(at + ".notes", Notes(line.notes, at + ".notes"), d01b_ ? 99 : 5, "FTX segments in the line");
		if (!line.net_amount.empty()) {
			o_.Seg("MOA", {{"203", l_.Number(at + ".net_amount", line.net_amount, 18)}});
		}
		auto &p = line.price;
		auto base = l_.Number(at + ".price.base_quantity", p.base_quantity, 9);
		auto base_unit = l_.Code(at + ".price.base_unit", p.base_unit, 3);
		if (!p.net.empty()) {
			o_.Seg("PRI", {{"AAA", l_.Number(at + ".price.net", p.net, 15), "", "", base, base_unit}});
		}
		if (!p.gross.empty()) {
			o_.Seg("PRI", {{"AAB", l_.Number(at + ".price.gross", p.gross, 15), "", "", base, base_unit}});
			if (!p.net.empty()) {
				l_.Derived(at + ".price.discount"); // gross - net
			}
		}
		if (!line.purchase_order_reference.empty() || !line.purchase_order_line_reference.empty()) {
			o_.Seg("RFF", {{"ON", l_.Code(at + ".purchase_order_reference", line.purchase_order_reference, 35),
			                l_.Code(at + ".purchase_order_line_reference", line.purchase_order_line_reference, 6)}});
		}
		Tax(at + ".vat.category", line.vat.category, at + ".vat.rate", line.vat.rate);
		for (size_t i = 0; i < line.allowances_charges.size(); i++) {
			Allowance(line.allowances_charges[i], Idx(at + ".allowances_charges", i));
		}
	}

	//! Repeat limits of INVOIC D96A and D01B (UN/EDIFACT directories, as Smooks' DFDL schemas give them).
	//! Lists written in full; the others (notes, parties, references) are counted as they are written.
	void Limits(bool d01b) {
		d01b_ = d01b;
		l_.Repeats("payment.accounts", v_.payment.accounts.size(), 5, "FII segments");
		l_.Repeats("allowances_charges", v_.allowances_charges.size(), 9999, "ALC groups");
		l_.Repeats("vat_breakdown", v_.vat_breakdown.size(), 10, "TAX groups in the summary");
		l_.Repeats("lines", v_.lines.size(), 9999999, "LIN groups");
		for (size_t i = 0; i < v_.lines.size(); i++) {
			l_.Repeats(Idx("lines", i) + ".allowances_charges", v_.lines[i].allowances_charges.size(), d01b_ ? 30 : 15,
			           "ALC groups in the line");
		}
	}

	void Write(const std::string &version) {
		Limits(version == "D01B");
		o_.Seg("UNH", {{"1"}, {"INVOIC", "D", version.substr(1), "UN"}});
		o_.Seg("BGM", {{l_.Code("type_code", v_.type_code, 3)}, {l_.Code("number", v_.number, 35)}, {"9"}});
		auto dtm = [&](const char *q, const char *path, const std::string &date) {
			if (!date.empty()) {
				l_.carried.insert(path);
				o_.Seg("DTM", {{q, CompactDate(date), "102"}});
			}
		};
		dtm("137", "issue_date", v_.issue_date);
		dtm("35", "delivery.date", v_.delivery.date);
		dtm("13", "due_date", v_.due_date);
		dtm("131", "tax_point_date", v_.tax_point_date);
		if (!v_.period_start.empty() && !v_.period_end.empty()) {
			l_.carried.insert("period_start");
			l_.carried.insert("period_end");
			o_.Seg("DTM", {{"263", CompactDate(v_.period_start) + "-" + CompactDate(v_.period_end), "718"}});
		}
		if (!v_.payment.means_code.empty()) {
			o_.Seg("PAI", {{"", "", l_.Code("payment.means_code", v_.payment.means_code, 3)}});
		}
		size_t ftx = Notes(v_.notes, "notes");
		// payment terms as text: FTX+AAB (terms of payments). PAT's C110 has no room for it: D96A's 4277 is a list of
		// documentary credit draft codes, and 4276 two components of 35 at most.
		auto terms = l_.Text("payment.terms", v_.payment.terms, 70, 5);
		if (!terms.empty()) {
			o_.Seg("FTX", {{"AAB"}, {}, {}, terms});
			ftx++;
		}
		l_.Repeats("notes", ftx, d01b_ ? 99 : 10, "header FTX segments with the payment terms");
		size_t references = 0; // RFF groups
		auto rff = [&](const char *q, const char *path, const std::string &value) {
			if (!value.empty()) {
				o_.Seg("RFF", {{q, l_.Code(path, value, 35)}});
				references++;
			}
		};
		rff("ON", "purchase_order_reference", v_.purchase_order_reference);
		rff("VN", "sales_order_reference", v_.sales_order_reference);
		rff("CT", "contract_reference", v_.contract_reference);
		rff("AAK", "despatch_advice_reference", v_.despatch_advice_reference);
		for (size_t i = 0; i < v_.preceding_invoices.size(); i++) {
			auto at = Idx("preceding_invoices", i);
			auto &p = v_.preceding_invoices[i];
			o_.Seg("RFF", {{"IV", l_.Code(at + ".number", p.number, 35)}});
			references++;
			if (!p.issue_date.empty()) {
				l_.carried.insert(at + ".issue_date");
				o_.Seg("DTM", {{"171", CompactDate(p.issue_date), "102"}});
			}
		}
		// Decision 15: the reader takes SU before SE, BY before IV and DP before ST, and keeps the second of a pair
		// in other_parties. An SE, IV or ST there is written beside the main party, which then takes the first role.
		auto pair_of = [&](const char *second, const edi::Party &main) {
			return !main.empty() && HasOtherParty(v_, second);
		};
		Party(pair_of("SE", v_.seller) ? "SU" : "SE", v_.seller, "seller", true);
		Party("BY", v_.buyer, "buyer", false);
		Party("DP", v_.delivery.party, "delivery.party", false);
		Party("PE", v_.payee, "payee", false);
		// read back: the other roles in order, then the second of each pair (pick order SE, IV, ST)
		WriteOtherParties(v_, l_, {"SU", "SE", "BY", "IV", "DP", "ST", "PE"},
		             {{"SE", pair_of("SE", v_.seller)}, {"IV", pair_of("IV", v_.buyer)},
		              {"ST", pair_of("ST", v_.delivery.party)}},
		             [&](const std::string &role, const edi::Party &p, const std::string &at) {
			             Party(role.c_str(), p, at, false);
		             });
		l_.Repeats("preceding_invoices", references, 99, "RFF groups with the order, contract and despatch references");
		l_.Repeats("other_parties", parties_, 99, "NAD groups with seller, buyer, delivery and payee");
		o_.Seg("CUX", {{"2", l_.Code("currency", v_.currency, 3), "4"}});
		for (size_t i = 0; i < v_.allowances_charges.size(); i++) {
			Allowance(v_.allowances_charges[i], Idx("allowances_charges", i));
		}
		for (size_t i = 0; i < v_.lines.size(); i++) {
			Line(v_.lines[i], Idx("lines", i));
		}
		o_.Seg("UNS", {{"S"}});
		auto &t = v_.totals;
		auto moa = [&](const char *q, const char *path, const std::string &value, bool when_zero) {
			if (value.empty()) {
				return;
			}
			if (!when_zero && IsZeroOrEmpty(value)) {
				l_.Derived(path);
				return;
			}
			o_.Seg("MOA", {{q, l_.Number(path, value, 18)}});
		};
		moa("79", "totals.line_net", t.line_net, true);
		moa("260", "totals.allowances", t.allowances, false);
		moa("259", "totals.charges", t.charges, false);
		moa("125", "totals.tax_exclusive", t.tax_exclusive, true);
		moa("124", "totals.tax", t.tax, true);
		moa("77", "totals.tax_inclusive", t.tax_inclusive, true);
		moa("113", "totals.prepaid", t.prepaid, false);
		moa("165", "totals.rounding", t.rounding, false);
		moa("9", "totals.payable", t.payable, true);
		for (size_t i = 0; i < v_.vat_breakdown.size(); i++) {
			auto at = Idx("vat_breakdown", i);
			auto &b = v_.vat_breakdown[i];
			Tax(at + ".category", b.category, at + ".rate", b.rate);
			if (!b.tax.empty()) {
				o_.Seg("MOA", {{"124", l_.Number(at + ".tax", b.tax, 18)}});
			}
			if (!b.taxable.empty()) {
				o_.Seg("MOA", {{"125", l_.Number(at + ".taxable", b.taxable, 18)}});
			}
		}
		o_.Seg("UNT", {{std::to_string(o_.count + 1)}, {"1"}});
	}

private:
	const Invoice &v_;
	Ledger &l_;
	size_t parties_ = 0; // NAD groups written
	bool d01b_ = false;
	EdiOut &o_;
};

// ---- X12 810 ----------------------------------------------------------------------------------------------------

//! An amount as X12 N2: digits with two implied decimals ("2702.50" → "270250").
std::string N2(const std::string &amount) {
	Decimal d;
	if (!Decimal::Parse(amount, d)) {
		return std::string();
	}
	auto text = d.Round(2).ToString(2);
	std::string out;
	for (char c : text) {
		if (c != '.') {
			out += c;
		}
	}
	bool negative = !out.empty() && out[0] == '-';
	auto digits = out.substr(negative ? 1 : 0);
	auto nz = digits.find_first_not_of('0');
	digits = nz == std::string::npos ? "0" : digits.substr(nz);
	return (negative ? "-" : "") + digits;
}

class X12Writer {
public:
	X12Writer(const Invoice &v, Ledger &l, EdiOut &o) : v_(v), l_(l), o_(o) {
	}

	void Party(const char *role, const edi::Party &p, const std::string &at) {
		if (p.empty()) {
			return;
		}
		parties_++; // one N1 loop
		auto name = l_.Text(at + ".name", p.name, 60, 3);
		name.resize(3);
		std::string qualifier, id;
		if (!p.ids.empty() && !p.ids[0].id.empty()) { // a scheme without its id: the sweep names it
			qualifier = X12IdQualifierFor(p.ids[0].scheme);
			if (!qualifier.empty()) {
				id = l_.Code(Idx(at + ".ids", 0) + ".id", p.ids[0].id, 80, 2); // N104 AN 2/80
				l_.carried.insert(Idx(at + ".ids", 0) + ".scheme");
			}
		}
		o_.Flat("N1", {role, name[0], id.empty() ? "" : qualifier, id});
		if (!name[1].empty()) {
			o_.Flat("N2", {name[1], name[2]});
		}
		auto &lines = p.address.lines;
		for (size_t i = 0; i < lines.size() && i < 4; i += 2) {
			o_.Flat("N3", {l_.Text1(Idx(at + ".address.lines", i), lines[i], 55),
			               i + 1 < lines.size() ? l_.Text1(Idx(at + ".address.lines", i + 1), lines[i + 1], 55) : ""});
		}
		auto &a = p.address;
		if (!a.city.empty() || !a.subdivision.empty() || !a.postcode.empty() || !a.country.empty()) {
			// N402 ID 2/2, N403 ID 3/15, N404 ID 2/3
			o_.Flat("N4", {l_.Text1(at + ".address.city", a.city, 30, 2), l_.Code(at + ".address.subdivision", a.subdivision, 2, 2),
			               l_.Code(at + ".address.postcode", a.postcode, 15, 3),
			               l_.Code(at + ".address.country", a.country, 3, 2)});
		}
		if (!p.vat_id.empty()) {
			o_.Flat("REF", {"VX", l_.Code(at + ".vat_id", p.vat_id, 30)});
		}
		if (!p.tax_number.empty()) {
			o_.Flat("REF", {"TJ", l_.Code(at + ".tax_number", p.tax_number, 30)});
		}
		auto &c = p.contact;
		if (!c.name.empty() || !c.phone.empty() || !c.email.empty()) {
			std::vector<std::string> per {"IC", l_.Text1(at + ".contact.name", c.name, 60)};
			if (!c.phone.empty()) {
				per.push_back("TE");
				per.push_back(l_.Code(at + ".contact.phone", c.phone, 80));
			}
			if (!c.email.empty()) {
				per.push_back("EM");
				per.push_back(l_.Code(at + ".contact.email", c.email, 80));
			}
			o_.Flat("PER", per);
		}
	}

	void Sac(const AllowanceCharge &a, const std::string &at) {
		std::string code = "ZZZZ"; // mutually defined: the reader reads it as no code
		if (a.reason_code.size() == 4) {
			code = l_.Code(at + ".reason_code", a.reason_code, 4);
		}
		std::vector<std::string> sac(15);
		sac[0] = a.is_charge ? "C" : "A";
		sac[1] = code;
		if (!a.amount.empty()) {
			sac[4] = N2(a.amount);
			l_.Number(at + ".amount", sac[4], 15);
		}
		sac[14] = l_.Text1(at + ".reason", a.reason, 80);
		l_.Derived(at + ".is_charge");
		o_.Flat("SAC", sac);
	}

	void Line(const InvoiceLine &line, const std::string &at) {
		SubLine(l_, line, at);
		auto unit = X12UnitFor(line.unit);
		if (!line.unit.empty() && unit.empty()) {
			l_.Value(at + ".unit",
			         "unit '" + line.unit + "' has no X12 unit code in the closed Rec 20 ↔ X12 355 map; use one of its "
			         "units (C62 or H87 for pieces, HUR, KGM, LTR, MTR, ...) or write EDIFACT",
			         "write.code");
		} else if (!unit.empty()) {
			l_.carried.insert(at + ".unit");
		} else if (!line.quantity.empty() || !line.price.net.empty()) {
			l_.Value(at + ".unit", "an X12 line has quantity, unit and price together (IT102-IT104); give the unit, e.g. "
			                       "C62 for pieces");
		}
		std::string basis;
		auto &base = line.price.base_quantity;
		Decimal b;
		if (!base.empty() && Decimal::Parse(base, b)) {
			if (b == Decimal(1)) {
				l_.Derived(at + ".price.base_quantity");
			} else if (b == Decimal(100) || b == Decimal(1000)) {
				basis = b == Decimal(100) ? "HP" : "TP";
				l_.Amount(at + ".price.base_quantity");
			} else {
				l_.Value(at + ".price.base_quantity", "a price per " + base + " units has no X12 price basis (IT105 knows "
				                                       "per unit, per hundred HP and per thousand TP); give the price per unit");
			}
		}
		if (!line.price.base_unit.empty()) {
			if (line.price.base_unit == line.unit) {
				l_.Derived(at + ".price.base_unit");
			} else {
				l_.Value(at + ".price.base_unit", "the price's unit differs from the line's unit; X12 prices per the line's unit");
			}
		}
		std::vector<std::string> it1 {l_.Code(at + ".id", line.id, 20), l_.Number(at + ".quantity", line.quantity, 10), unit,
		                              l_.Number(at + ".price.net", line.price.net, 17), basis};
		if (!line.item.seller_item_id.empty()) {
			it1.push_back("VP");
			it1.push_back(l_.Code(at + ".item.seller_item_id", line.item.seller_item_id, 48));
		}
		if (!line.item.buyer_item_id.empty()) {
			it1.push_back("BP");
			it1.push_back(l_.Code(at + ".item.buyer_item_id", line.item.buyer_item_id, 48));
		}
		auto &gtin = line.item.standard_id;
		if (!gtin.id.empty() && gtin.scheme == "0160") {
			auto q = gtin.id.size() == 12 ? "UP" : gtin.id.size() == 13 ? "EN" : gtin.id.size() == 14 ? "UK" : "";
			if (*q == '\0') {
				l_.Value(at + ".item.standard_id.id", "a GTIN of " + std::to_string(gtin.id.size()) +
				                                          " digits has no X12 qualifier (UP 12, EN 13, UK 14)");
			} else {
				it1.push_back(q);
				it1.push_back(l_.Code(at + ".item.standard_id.id", gtin.id, 48));
				l_.carried.insert(at + ".item.standard_id.scheme");
			}
		}
		o_.Flat("IT1", it1);
		Decimal net, rate;
		if (!line.vat.rate.empty() && Decimal::Parse(line.net_amount, net) && Decimal::Parse(line.vat.rate, rate)) {
			// the line's VAT, for information: the totals come from the summary TXI, which readers prefer
			auto tax = Decimal::Divide(net * rate, Decimal(100), 4).Round(2).ToString(2);
			o_.Flat("TXI", {"VA", tax, l_.Number(at + ".vat.rate", line.vat.rate, 10)});
		}
		CheckAmount(line, at, basis);
		auto name = l_.Text1(at + ".item.name", line.item.name, 80);
		if (!name.empty()) {
			o_.Flat("PID", {"F", "", "", "", name});
			for (auto &piece : l_.Text(at + ".item.description", line.item.description, 80, 99)) {
				o_.Flat("PID", {"F", "", "", "", piece});
			}
		}
		for (size_t i = 0; i < line.allowances_charges.size(); i++) {
			Sac(line.allowances_charges[i], Idx(at + ".allowances_charges", i));
		}
	}

	//! An 810 line has no amount of its own: the reader computes quantity × price per basis ± SAC, to the cent.
	void CheckAmount(const InvoiceLine &line, const std::string &at, const std::string &basis) {
		Decimal q, p, amount;
		if (line.net_amount.empty() || !Decimal::Parse(line.quantity, q) || !Decimal::Parse(line.price.net, p) ||
		    !Decimal::Parse(line.net_amount, amount)) {
			return;
		}
		Decimal factor(1);
		if (basis == "HP" || basis == "TP") {
			factor = Decimal::Divide(Decimal(1), Decimal(basis == "HP" ? 100 : 1000), 3);
		}
		auto computed = (q * p * factor).Round(2);
		for (auto &a : line.allowances_charges) {
			Decimal d;
			if (Decimal::Parse(a.amount, d)) {
				computed = a.is_charge ? computed + d : computed - d;
			}
		}
		if (computed != amount) {
			l_.Value(at + ".net_amount", "the line amount " + line.net_amount + " is not quantity × price ± allowances and charges (" +
			                                 computed.ToString(2) + "), which is all an X12 line can say; give the price "
			                                 "that makes it so, or write EDIFACT");
			return;
		}
		l_.Amount(at + ".net_amount");
	}

	//! Repeat limits of the 810 (004010 and 005010 alike), as the oracle's IN810 definition gives them.
	//! Lists written in full; notes and parties are counted as they are written.
	void Limits() {
		l_.Repeats("vat_breakdown", v_.vat_breakdown.size(), 10, "TXI segments in the summary");
		l_.Repeats("allowances_charges", v_.allowances_charges.size(), 25, "SAC loops in the summary");
		l_.Repeats("lines", v_.lines.size(), 200000, "IT1 loops");
		for (size_t i = 0; i < v_.lines.size(); i++) {
			l_.Repeats(Idx("lines", i) + ".allowances_charges", v_.lines[i].allowances_charges.size(), 25,
			           "SAC loops in the line");
		}
	}

	void Write() {
		Limits();
		o_.Flat("ST", {"810", "0001"});
		std::string transaction;
		if (v_.type_code == "381") {
			transaction = "CR";
			l_.carried.insert("type_code");
		} else if (v_.type_code == "380") {
			l_.Derived("type_code");
		} else if (!v_.type_code.empty()) {
			l_.Value("type_code", "type_code '" + v_.type_code + "' has no X12 810 transaction type: 380 is an invoice, "
			                      "381 a credit memo (BIG07 CR)");
		}
		if (!v_.issue_date.empty()) {
			l_.carried.insert("issue_date");
		}
		o_.Flat("BIG", {CompactDate(v_.issue_date), l_.Code("number", v_.number, 22), "",
		                l_.Code("purchase_order_reference", v_.purchase_order_reference, 22), "", "", transaction});
		size_t notes = 0;
		for (size_t i = 0; i < v_.notes.size(); i++) {
			auto text = l_.Text1(Idx("notes", i) + ".text", v_.notes[i].text, 80);
			if (!text.empty()) {
				o_.Flat("NTE", {"", text});
				l_.Moved(Idx("notes", i), Idx("notes", notes++));
			}
		}
		l_.Repeats("notes", notes, 100, "NTE segments");
		o_.Flat("CUR", {"SE", l_.Code("currency", v_.currency, 3)});
		if (!v_.sales_order_reference.empty()) {
			o_.Flat("REF", {"VN", l_.Code("sales_order_reference", v_.sales_order_reference, 30)});
		}
		if (!v_.contract_reference.empty()) {
			o_.Flat("REF", {"CT", l_.Code("contract_reference", v_.contract_reference, 30)});
		}
		Party("SE", v_.seller, "seller");
		Party("BY", v_.buyer, "buyer");
		Party("ST", v_.delivery.party, "delivery.party");
		Party("RI", v_.payee, "payee");
		// the reader takes the first of SE, SU; RI, RE; BY, SO, BT and keeps the others, in that order, after the
		// roles it does not know (decision 15)
		WriteOtherParties(v_, l_, {"SE", "SU", "RI", "RE", "BY", "SO", "BT", "ST"},
		             {{"SU", !v_.seller.empty()}, {"RE", !v_.payee.empty()}, {"SO", !v_.buyer.empty()},
		              {"BT", !v_.buyer.empty()}},
		             [&](const std::string &role, const edi::Party &p, const std::string &at) {
			             Party(role.c_str(), p, at);
		             });
		l_.Repeats("other_parties", parties_, 200, "N1 loops with seller, buyer, ship-to and remit-to");
		if (!v_.due_date.empty() || !v_.payment.terms.empty()) {
			if (!v_.due_date.empty()) {
				l_.carried.insert("due_date");
			}
			std::vector<std::string> itd(12);
			itd[5] = CompactDate(v_.due_date);
			itd[11] = l_.Text1("payment.terms", v_.payment.terms, 80);
			o_.Flat("ITD", itd);
		}
		if (!v_.delivery.date.empty()) {
			l_.carried.insert("delivery.date");
			o_.Flat("DTM", {"011", CompactDate(v_.delivery.date)});
		}
		for (size_t i = 0; i < v_.lines.size(); i++) {
			Line(v_.lines[i], Idx("lines", i));
		}
		auto &t = v_.totals;
		o_.Flat("TDS", {N2(t.tax_inclusive)});
		l_.Number("totals.tax_inclusive", N2(t.tax_inclusive), 15);
		if (IsZeroOrEmpty(t.prepaid) && IsZeroOrEmpty(t.rounding)) {
			l_.Amount("totals.payable"); // the reader reads TDS01 as the amount due
			l_.Derived("totals.prepaid");
			l_.Derived("totals.rounding");
		} else { // never lossy: the partner would read the whole total as due (user decision 2026-12-16)
			for (auto path : {"totals.prepaid", "totals.rounding"}) {
				auto &amount = std::string(path) == "totals.prepaid" ? t.prepaid : t.rounding;
				if (!IsZeroOrEmpty(amount)) {
					l_.Value(path, std::string(path) + " is " + amount + ", and the X12 810 has no place for it: TDS01 "
					                                                    "is read as the amount due. Invoice the remaining "
					                                                    "amount, or write EDIFACT (MOA+113, MOA+165)");
				}
			}
		}
		for (auto path : {"totals.line_net", "totals.tax_exclusive", "totals.allowances", "totals.charges"}) {
			l_.Derived(path); // the lines and SAC say them
		}
		for (size_t i = 0; i < v_.vat_breakdown.size(); i++) {
			auto at = Idx("vat_breakdown", i);
			auto &b = v_.vat_breakdown[i];
			o_.Flat("TXI", {"VA", l_.Number(at + ".tax", b.tax, 15), l_.Number(at + ".rate", b.rate, 10)});
			l_.Derived(at + ".taxable");
		}
		if (v_.vat_breakdown.empty()) {
			l_.Derived("totals.tax"); // no VAT: 0, and no TXI
		} else {
			l_.Amount("totals.tax");
		}
		for (size_t i = 0; i < v_.allowances_charges.size(); i++) {
			Sac(v_.allowances_charges[i], Idx("allowances_charges", i));
		}
		o_.Flat("CTT", {std::to_string(v_.lines.size())});
		o_.Flat("SE", {std::to_string(o_.count + 1), "0001"});
	}

private:
	const Invoice &v_;
	Ledger &l_;
	size_t parties_ = 0; // N1 loops written
	EdiOut &o_;
};

std::string Version(EdiTarget t, const EdiWriteEnvelope &env) {
	return env.version.empty() ? DefaultEdiVersion(t) : env.version;
}

bool SafeEnvelopeText(EdiTarget t, const std::string &s) {
	for (unsigned char c : s) {
		if (c < 0x20 || c > 0x7E) {
			return false;
		}
		if (t == EdiTarget::Edifact ? (c == '+' || c == ':' || c == '\'' || c == '?')
		                            : (c == '*' || c == '~' || c == '>' || c == '^')) {
			return false;
		}
	}
	return true;
}

std::string X12Control(const std::string &control) { // 1..999999999 without leading zeros
	auto nz = control.find_first_not_of('0');
	return nz == std::string::npos ? std::string("0") : control.substr(nz);
}

std::string Pad(const std::string &s, size_t width) {
	return s.size() >= width ? s : s + std::string(width - s.size(), ' ');
}

} // namespace

const char *DefaultEdiVersion(EdiTarget target) {
	return target == EdiTarget::Edifact ? "D96A" : "004010";
}

const char *EdiVersions(EdiTarget target) {
	return target == EdiTarget::Edifact ? "'D96A' or 'D01B'" : "'004010' or '005010'";
}

bool IsControlNumber(EdiTarget target, const std::string &control) {
	if (target == EdiTarget::Edifact) {
		if (control.empty() || control.size() > 14) {
			return false;
		}
		for (unsigned char c : control) {
			if (c <= 0x20 || c > 0x7E || c == '+' || c == ':' || c == '\'' || c == '?') {
				return false;
			}
		}
		return true;
	}
	if (control.empty() || control.size() > 9 || control.find_first_not_of("0123456789") != std::string::npos) {
		return false;
	}
	return X12Control(control) != "0";
}

std::vector<std::string> CheckEnvelope(EdiTarget target, const EdiWriteEnvelope &env) {
	std::vector<std::string> problems;
	const bool x12 = target == EdiTarget::X12;
	auto id = [&](const char *option, const std::string &value) {
		size_t min = x12 ? 2 : 1, max = x12 ? 15 : 35;
		if (value.empty() && std::string(option).rfind("group_", 0) == 0) {
			return; // the interchange's ids
		}
		if (value.empty()) {
			problems.push_back(std::string("option '") + option + "' is required: the interchange " +
			                   (std::string(option) == "sender" ? "sender" : "recipient") + " id (" +
			                   (x12 ? "ISA06/08, GS02/03" : "UNB S002/S003") + ")");
		} else if (value.size() < min || value.size() > max || !SafeEnvelopeText(target, value)) {
			problems.push_back(std::string("option '") + option + "' '" + value + "' must have " + std::to_string(min) +
			                   " to " + std::to_string(max) + " printable ASCII characters without the separators " +
			                   (x12 ? "* ~ > ^" : "+ : ' ?"));
		}
	};
	auto scheme = [&](const char *option, const std::string &value) {
		if (x12 && value.size() != 2) {
			problems.push_back(std::string("option '") + option + "' is required for x12: the two-character ISA id " +
			                   "qualifier, e.g. 'ZZ' (mutually defined), '01' (DUNS), '12' (phone)");
		} else if (!x12 && (value.size() > 4 || !SafeEnvelopeText(target, value))) {
			problems.push_back(std::string("option '") + option + "' '" + value +
			                   "' is a partner id code qualifier of at most 4 characters, e.g. '14' (GLN)");
		}
		if (x12 && value.size() == 2 && !SafeEnvelopeText(target, value)) {
			problems.push_back(std::string("option '") + option + "' '" + value + "' holds an X12 separator");
		}
		std::string upper = value;
		for (auto &c : upper) {
			c = static_cast<char>(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
		}
		if (upper != value) { // a code of the partner's list: translators compare it as written
			problems.push_back(std::string("option '") + option + "' '" + value + "' is a code: write it in upper case, '" +
			                   upper + "'");
		}
	};
	id("sender", env.sender);
	id("receiver", env.receiver);
	scheme("sender_scheme", env.sender_scheme);
	scheme("receiver_scheme", env.receiver_scheme);
	if (x12) {
		id("group_sender", env.group_sender);
		id("group_receiver", env.group_receiver);
	} else if (!env.group_sender.empty() || !env.group_receiver.empty()) {
		problems.push_back("options 'group_sender' and 'group_receiver' are for x12 (GS02, GS03); an EDIFACT "
		                   "interchange here has no functional group");
	}
	if (!env.control.empty() && !IsControlNumber(target, env.control)) {
		problems.push_back(x12 ? "the control number '" + env.control + "' must be a whole number from 1 to 999999999"
		                       : "the interchange reference '" + env.control +
		                             "' must have 1 to 14 printable characters without spaces and + : ' ?");
	}
	auto version = Version(target, env);
	bool known = x12 ? (version == "004010" || version == "005010") : (version == "D96A" || version == "D01B");
	if (!known) {
		problems.push_back("option 'version' '" + version + "' is not offered; it is " + EdiVersions(target));
	}
	auto digits = [](const std::string &s, size_t n) {
		return s.size() == n && s.find_first_not_of("0123456789") == std::string::npos;
	};
	if (!digits(env.date, 8) || !digits(env.time, 4)) {
		problems.push_back("the preparation time must be a date CCYYMMDD and a time HHMM (from option 'prepared_at')");
	}
	return problems;
}

EdiWritten WriteEdifact(const Invoice &inv, const EdiWriteEnvelope &env, bool allow_lossy) {
	auto version = Version(EdiTarget::Edifact, env);
	Ledger ledger(EdiTarget::Edifact, version, allow_lossy);
	EdiOut message(EdiTarget::Edifact);
	EdifactWriter(inv, ledger, message).Write(version);
	ledger.Sweep(inv);
	EdiWritten w;
	w.problems = std::move(ledger.problems);
	w.dropped = std::move(ledger.dropped);
	w.carried = std::move(ledger.carried);
	w.moved = std::move(ledger.moved);
	w.derived = std::move(ledger.derived);
	w.numeric = std::move(ledger.numeric);
	for (auto &d : w.problems) {
		if (d.severity == Severity::Error) {
			return w;
		}
	}
	EdiOut envelope(EdiTarget::Edifact);
	auto party = [](const std::string &id, const std::string &scheme) { return EdiOut::Element {id, scheme}; };
	std::vector<EdiOut::Element> unb {{"UNOC", "3"}, party(env.sender, env.sender_scheme),
	                                  party(env.receiver, env.receiver_scheme),
	                                  {env.date.substr(2), env.time}, {env.control}};
	if (env.acknowledgement) { // 0031: acknowledgement (CONTRL) requested
		unb.resize(9);
		unb[8] = {"1"};
	}
	if (env.test) {
		unb.resize(11);
		unb[10] = {"1"};
	}
	envelope.Seg("UNB", unb);
	w.payload = "UNA:+.? '" + envelope.out + message.out;
	EdiOut end(EdiTarget::Edifact);
	end.Seg("UNZ", {{"1"}, {env.control}});
	w.payload += end.out;
	return w;
}

EdiWritten WriteX12(const Invoice &inv, const EdiWriteEnvelope &env, bool allow_lossy) {
	auto version = Version(EdiTarget::X12, env);
	Ledger ledger(EdiTarget::X12, version, allow_lossy);
	EdiOut message(EdiTarget::X12);
	X12Writer(inv, ledger, message).Write();
	ledger.Sweep(inv);
	EdiWritten w;
	w.problems = std::move(ledger.problems);
	w.dropped = std::move(ledger.dropped);
	w.carried = std::move(ledger.carried);
	w.moved = std::move(ledger.moved);
	w.derived = std::move(ledger.derived);
	w.numeric = std::move(ledger.numeric);
	for (auto &d : w.problems) {
		if (d.severity == Severity::Error) {
			return w;
		}
	}
	auto control = X12Control(env.control);
	auto isa13 = control.size() < 9 ? std::string(9 - control.size(), '0') + control : control; // ISA13 is 9 digits
	const bool v5 = version == "005010";
	std::string isa = "ISA*00*" + Pad("", 10) + "*00*" + Pad("", 10) + "*" + env.sender_scheme + "*" + Pad(env.sender, 15) +
	                  "*" + env.receiver_scheme + "*" + Pad(env.receiver, 15) + "*" + env.date.substr(2) + "*" + env.time +
	                  "*" + (v5 ? "^" : "U") + "*" + (v5 ? "00501" : "00401") + "*" +
	                  isa13 + "*" + (env.acknowledgement ? "1" : "0") + "*" + (env.test ? "T" : "P") + "*>~";
	EdiOut gs(EdiTarget::X12);
	gs.Flat("GS", {"IN", env.group_sender.empty() ? env.sender : env.group_sender,
	               env.group_receiver.empty() ? env.receiver : env.group_receiver, env.date, env.time, control, "X",
	               version});
	EdiOut end(EdiTarget::X12);
	end.Flat("GE", {"1", control});
	end.Flat("IEA", {"1", isa13});
	w.payload = isa + gs.out + message.out + end.out;
	return w;
}

std::vector<Diagnostic> SelfCheckEdi(EdiTarget target, const Invoice &completed, const EdiWritten &written) {
	std::vector<Diagnostic> problems;
	auto internal = [&](const std::string &at, const std::string &what) {
		Diagnostic d;
		d.kind = DiagKind::Write;
		d.severity = Severity::Error;
		d.rule = "write.internal";
		d.location = at;
		d.message = "the written interchange does not read back as written: " + what +
		            "; this is a bug in erpl_edi, please report it";
		problems.push_back(std::move(d));
	};
	const bool x12 = target == EdiTarget::X12;
	ParseContext ctx;
	ByteView bytes(reinterpret_cast<const uint8_t *>(written.payload.data()), written.payload.size());
	std::vector<EdiInterchange> ics;
	try {
		ics = x12 ? ParseX12(bytes, ctx) : ParseEdifact(bytes, ctx);
	} catch (EdiError &e) {
		internal("", e.diag.message);
		return problems;
	}
	if (ics.size() != 1 || ics[0].messages.size() != 1) {
		internal("", "it is not one interchange with one message");
		return problems;
	}
	auto &ic = ics[0];
	auto &m = ic.messages[0];
	if (m.failed) {
		internal("", m.error.message);
		return problems;
	}
	std::vector<Diagnostic> found = ic.warnings;
	found.insert(found.end(), m.warnings.begin(), m.warnings.end());
	CheckEdiStructure(m, found);
	auto read = x12 ? MapX12Invoice(ic, m, found) : MapEdifactInvoic(ic, m, found);
	for (auto &d : found) {
		if (d.severity != Severity::Info) {
			internal(d.location, d.message + " [" + d.rule + "]");
		}
	}
	auto readback = [&](const std::string &path) { // the index an entry reads back under (EdiWritten::moved)
		for (auto &m : written.moved) {
			if (path.compare(0, m.first.size(), m.first) == 0 &&
			    (path.size() == m.first.size() || path[m.first.size()] == '.')) {
				return m.second + path.substr(m.first.size());
			}
		}
		return path;
	};
	std::map<std::string, std::string> expected, got, recomputed;
	Invoice a = completed, b = read, c = read;
	VisitInvoiceStrings(a, [&](const std::string &path, std::string &value) { expected[path] = value; });
	VisitInvoiceStrings(b, [&](const std::string &path, std::string &value) { got[path] = value; });
	// a derived value is one the reader's invoice, completed as the writer's was, has again (sums, the discount).
	// What allow_lossy left out went into the writer's sums too, so it goes back first.
	std::map<std::string, std::string> restore;
	for (auto &path : written.dropped) {
		restore[readback(path)] = expected[path];
	}
	VisitInvoiceStrings(c, [&](const std::string &path, std::string &value) {
		auto it = restore.find(path);
		if (it != restore.end()) {
			value = it->second;
		}
	});
	WriteRequest request;
	request.format = x12 ? WriteFormat::X12 : WriteFormat::Edifact;
	for (auto &d : CompleteInvoice(c, request)) {
		if (d.severity == Severity::Error) {
			internal(d.location, "completed again, it fails: " + d.message);
		}
	}
	VisitInvoiceStrings(c, [&](const std::string &path, std::string &value) { recomputed[path] = value; });
	auto compare = [&](const std::string &path, bool derived) {
		auto &want = expected[path];
		auto &have = (derived ? recomputed : got)[readback(path)];
		if (derived && have.empty()) {
			return; // left empty after completion too (a price per 1, the type 380): nothing to compare
		}
		Decimal x, y;
		bool same = want == have || ((derived || written.numeric.count(path)) && Decimal::Parse(want, x) &&
		                             Decimal::Parse(have, y) && x == y);
		if (!same) {
			internal(path, path + " is '" + want + "' but reads back as '" + have + "'");
		}
	};
	for (auto &path : written.carried) {
		compare(path, false);
	}
	for (auto &path : written.derived) {
		if (!written.carried.count(path)) {
			compare(path, true);
		}
	}
	return problems;
}

std::string X12UnitFor(const std::string &rec20) {
	for (auto &u : UNITS) {
		if (rec20 == u.rec20) {
			return u.x12;
		}
	}
	return std::string();
}

std::string Rec20ForX12Unit(const std::string &x12) {
	for (auto &u : UNITS) {
		if (x12 == u.x12) {
			return u.rec20;
		}
	}
	return std::string();
}

std::string EdifactAgencyFor(const std::string &icd) {
	return icd == "0088" ? "9" : icd == "0060" ? "16" : std::string();
}

std::string X12IdQualifierFor(const std::string &icd) {
	return icd == "0088" ? "UL" : icd == "0060" ? "1" : std::string();
}

} // namespace edi
