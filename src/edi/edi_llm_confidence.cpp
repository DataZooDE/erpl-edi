// Confidence of an LLM extraction (ADR 0010 decisions 9 and 10). The formula and its factors are in the header.
#include "edi_llm_confidence.hpp"

#include "edi_codelists.hpp"
#include "edi_decimal.hpp"
#include "edi_map_common.hpp"

#include <algorithm>
#include <cstdio>
#include <set>

namespace edi {
namespace llm {

namespace {

bool IsDigit(char c) {
	return c >= '0' && c <= '9';
}
bool IsUpper(char c) {
	return c >= 'A' && c <= 'Z';
}
char Lower(char c) {
	return IsUpper(c) ? static_cast<char>(c - 'A' + 'a') : c;
}
char Upper(char c) {
	return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
}

//! Length of the whitespace sequence at `i` (ASCII whitespace, U+00A0, U+2009, U+202F), 0 if none.
size_t SpaceAt(const std::string &s, size_t i) {
	unsigned char c = static_cast<unsigned char>(s[i]);
	if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v') {
		return 1;
	}
	if (c == 0xC2 && i + 1 < s.size() && static_cast<unsigned char>(s[i + 1]) == 0xA0) {
		return 2;
	}
	if (c == 0xE2 && i + 2 < s.size() && static_cast<unsigned char>(s[i + 1]) == 0x80) {
		unsigned char d = static_cast<unsigned char>(s[i + 2]);
		if (d == 0x89 || d == 0xAF) {
			return 3;
		}
	}
	return 0;
}

//! Lower-case ASCII, whitespace runs as one space, trimmed.
std::string Normalise(const std::string &s) {
	std::string out;
	out.reserve(s.size());
	bool space = false;
	for (size_t i = 0; i < s.size();) {
		if (auto n = SpaceAt(s, i)) {
			space = true;
			i += n;
			continue;
		}
		if (space && !out.empty()) {
			out += ' ';
		}
		space = false;
		out += Lower(s[i++]);
	}
	return out;
}

std::string WithoutSpaces(const std::string &normalised) {
	std::string out;
	for (char c : normalised) {
		if (c != ' ') {
			out += c;
		}
	}
	return out;
}

// ---- numbers on the page ------------------------------------------------------------------------------------------

//! Digits separated by any of `seps` into groups: the first 1..3 digits, every later one exactly 3; or no separator.
bool Grouped(const std::string &s, const std::string &seps, std::string &digits) {
	digits.clear();
	size_t group = 0, groups = 0;
	for (char c : s) {
		if (IsDigit(c)) {
			digits += c;
			group++;
		} else if (seps.find(c) != std::string::npos) {
			if (group == 0 || (groups == 0 && group > 3) || (groups > 0 && group != 3)) {
				return false;
			}
			groups++;
			group = 0;
		} else {
			return false;
		}
	}
	return groups == 0 ? group > 0 : group == 3;
}

//! Every reading of a printed number (no sign): with '.' or ',' as decimal mark (at most once), the other one, '\''
//! and ' ' as thousands separators; or as an integer with thousands separators. Canonical Decimal strings.
void Readings(const std::string &token, std::set<std::string> &out) {
	auto add = [&](const std::string &plain) {
		Decimal d;
		if (Decimal::Parse(plain, d)) {
			out.insert(d.ToString());
		}
	};
	std::string digits;
	for (char mark : {'.', ','}) {
		auto at = token.find(mark);
		if (at == std::string::npos || token.find(mark, at + 1) != std::string::npos) {
			continue;
		}
		std::string frac = token.substr(at + 1);
		if (frac.empty() || !std::all_of(frac.begin(), frac.end(), IsDigit)) {
			continue;
		}
		std::string seps = std::string(mark == '.' ? "," : ".") + "' ";
		if (Grouped(token.substr(0, at), seps, digits)) {
			add(digits + "." + frac);
		}
	}
	if (Grouped(token, ".,' ", digits)) {
		add(digits);
	}
}

//! The numbers of a normalised text: runs of digits and inner separators ('.', ',', '\''); a single space joins two
//! runs when the left one is 1..3 plain digits and the right one starts with exactly 3 digits ("1 234,56", "50 000").
//! Both the joined and the separate readings count.
std::set<std::string> NumbersIn(const std::string &text) {
	struct Run {
		size_t begin, end;
	};
	std::vector<Run> runs;
	for (size_t i = 0; i < text.size();) {
		if (!IsDigit(text[i])) {
			i++;
			continue;
		}
		size_t j = i;
		while (j < text.size()) {
			char c = text[j];
			if (IsDigit(c)) {
				j++;
			} else if ((c == '.' || c == ',' || c == '\'') && j + 1 < text.size() && IsDigit(text[j + 1])) {
				j++;
			} else {
				break;
			}
		}
		runs.push_back({i, j});
		i = j;
	}
	std::set<std::string> out;
	for (size_t r = 0; r < runs.size(); r++) {
		std::string token = text.substr(runs[r].begin, runs[r].end - runs[r].begin);
		Readings(token, out);
		std::string joined = token;
		bool plain = joined.size() <= 3 && std::all_of(joined.begin(), joined.end(), IsDigit);
		for (size_t k = r + 1; plain && k < runs.size() && runs[k].begin == runs[k - 1].end + 1 &&
		                       text[runs[k - 1].end] == ' ';
		     k++) {
			std::string next = text.substr(runs[k].begin, runs[k].end - runs[k].begin);
			size_t lead = 0;
			while (lead < next.size() && IsDigit(next[lead])) {
				lead++;
			}
			if (lead != 3) {
				break;
			}
			joined += " " + next;
			Readings(joined, out);
			if (next.size() != 3) {
				break; // a decimal part ends the number
			}
		}
	}
	return out;
}

// ---- dates ---------------------------------------------------------------------------------------------------------

bool ParseIso(const std::string &s, int &y, int &m, int &d) {
	if (s.size() != 10 || s[4] != '-' || s[7] != '-') {
		return false;
	}
	for (size_t i : {0, 1, 2, 3, 5, 6, 8, 9}) {
		if (!IsDigit(s[i])) {
			return false;
		}
	}
	y = std::stoi(s.substr(0, 4));
	m = std::stoi(s.substr(5, 2));
	d = std::stoi(s.substr(8, 2));
	static const int days[] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	if (m < 1 || m > 12 || d < 1 || d > days[m - 1]) {
		return false;
	}
	bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
	return !(m == 2 && d == 29 && !leap);
}

//! Month names, lower case, UTF-8 as printed: English (full and abbreviated), German, French.
const std::vector<std::vector<const char *>> &MonthNames() {
	static const std::vector<std::vector<const char *>> names = {
	    {"january", "jan", "januar", "janvier"},
	    {"february", "feb", "februar", "f\xC3\xA9vrier"},
	    {"march", "mar", "m\xC3\xA4rz", "mars"},
	    {"april", "apr", "avril"},
	    {"may", "mai"},
	    {"june", "jun", "juni", "juin"},
	    {"july", "jul", "juli", "juillet"},
	    {"august", "aug", "ao\xC3\xBBt"},
	    {"september", "sep", "sept", "septembre"},
	    {"october", "oct", "oktober", "octobre"},
	    {"november", "nov", "novembre"},
	    {"december", "dec", "dezember", "d\xC3\xA9"
	                                    "cembre"},
	};
	return names;
}

std::string Two(int n) {
	char buf[16];
	snprintf(buf, sizeof buf, "%02d", n);
	return buf;
}

//! `needle` occurs in `text` without a digit right before or after it.
bool FindBounded(const std::string &text, const std::string &needle) {
	for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) {
		bool before = at > 0 && IsDigit(text[at - 1]);
		size_t end = at + needle.size();
		bool after = end < text.size() && IsDigit(text[end]);
		if (!before && !after) {
			return true;
		}
	}
	return false;
}

// ---- fields --------------------------------------------------------------------------------------------------------

//! "lines[3].net_amount" -> "lines[].net_amount"; "seller.address.lines[2]" -> "seller.address.lines".
std::string Generic(const std::string &location) {
	std::string out;
	for (size_t i = 0; i < location.size(); i++) {
		out += location[i];
		if (location[i] == '[') {
			while (i + 1 < location.size() && location[i + 1] != ']') {
				i++;
			}
		}
	}
	if (out.size() > 2 && out.compare(out.size() - 2, 2, "[]") == 0) {
		out.resize(out.size() - 2);
	}
	return out;
}

bool Ends(const std::string &s, const char *suffix) {
	std::string t(suffix);
	return s.size() >= t.size() && s.compare(s.size() - t.size(), t.size(), t) == 0;
}

//! How a field's value is looked up on the page. Coded fields are mapped by the model from words ("VIREMENT" -> 30,
//! "PCE" -> C62, "France" -> FR): they are checked against their code list instead.
enum class How { Text, Id, Amount, Date, Coded, Mapped };

How HowFor(const std::string &generic) {
	if (generic == "type_code" || generic == "payment.means_code" || generic == "lines[].unit") {
		return How::Mapped;
	}
	if (generic == "currency" || generic == "allowances_charges[].is_charge" || Ends(generic, ".country") ||
	    Ends(generic, "category")) {
		return How::Coded;
	}
	if (Ends(generic, ".vat_id") || Ends(generic, ".tax_number") || Ends(generic, ".iban") || Ends(generic, ".bic")) {
		return How::Id;
	}
	for (auto &f : InvoiceFieldsV1()) {
		if (generic == f.path) {
			return f.kind == ValueKind::Decimal ? How::Amount : f.kind == ValueKind::Date ? How::Date : How::Text;
		}
	}
	return How::Text;
}

//! The prompt asks for these without their sign (edi_llm.cpp); the totals check reads them as magnitudes.
bool AskedUnsigned(const std::string &generic) {
	return generic == "allowances_charges[].amount" || generic == "totals.allowances" ||
	       generic == "totals.charges" || generic == "totals.prepaid";
}

bool Negative(const std::string &value) {
	Decimal d;
	return Decimal::Parse(value, d) && d < Decimal();
}

//! The number of checks a value fails (0 or 1): code lists, IBAN, BIC, VAT id. The date order is checked in Assess.
int FailedChecks(const std::string &generic, const std::string &value) {
	bool ok = true;
	if (generic == "currency") {
		ok = InCodeList(CodeList::Currency, value);
	} else if (generic == "type_code") {
		ok = InCodeList(CodeList::DocumentType, value) || InCodeList(CodeList::CreditNoteType, value);
	} else if (generic == "payment.means_code") {
		ok = InCodeList(CodeList::PaymentMeans, value);
	} else if (generic == "lines[].unit") {
		ok = InCodeList(CodeList::Unit, value);
	} else if (Ends(generic, ".country")) {
		ok = InCodeList(CodeList::Country, value);
	} else if (Ends(generic, "category")) {
		ok = InCodeList(CodeList::VatCategory, value);
	} else if (Ends(generic, ".iban")) {
		ok = IbanValid(value);
	} else if (Ends(generic, ".bic")) {
		ok = BicPlausible(value);
	} else if (Ends(generic, ".vat_id")) {
		ok = VatIdPlausible(value);
	}
	return ok ? 0 : 1;
}

Diagnostic LlmDiag(Severity severity, const char *rule, const std::string &location, const std::string &message) {
	Diagnostic d;
	d.kind = DiagKind::Llm;
	d.severity = severity;
	d.rule = rule;
	d.location = location;
	d.message = message;
	return d;
}

//! The raw-value keys of the totals relations' operands, by outcome.
struct RelationMarks {
	std::set<std::string> holds, fails;
	void Mark(Relation r, const std::vector<std::string> &keys) {
		if (r != Relation::NotChecked) {
			(r == Relation::Holds ? holds : fails).insert(keys.begin(), keys.end());
		}
	}
};

//! Runs the shared checker (1)-(3) and the per-row relation (4) on `v` and maps each outcome to the operands
//! CheckTotals actually used (a stated total, else what it sums).
RelationMarks Relations(const Invoice &v, bool other_taxes) {
	auto at = [](const char *list, size_t i, const char *field) {
		return std::string(list) + "[" + std::to_string(i + 1) + "]." + field;
	};
	RelationMarks marks;
	TotalsOutcome o;
	CheckTotals(v, TaxForTotals(v, other_taxes), [](const std::string &, const char *, Severity) {}, &o,
	            TotalsSigns::Magnitudes); // as the row's own check (edi_llm.cpp)
	// (1) the lines = the line total
	std::vector<std::string> lines;
	for (size_t i = 0; i < v.lines.size(); i++) {
		lines.push_back(at("lines", i, "net_amount"));
	}
	auto one = lines;
	one.push_back("totals.line_net");
	marks.Mark(o.lines, one);
	// (2) line total - allowances + charges + tax = total with tax
	std::vector<std::string> two;
	if (!v.totals.line_net.empty()) {
		two.push_back("totals.line_net");
	} else {
		two.insert(two.end(), lines.begin(), lines.end());
	}
	for (bool charge : {false, true}) {
		if (!(charge ? v.totals.charges : v.totals.allowances).empty()) {
			two.push_back(charge ? "totals.charges" : "totals.allowances");
			continue;
		}
		for (size_t i = 0; i < v.allowances_charges.size(); i++) {
			if (v.allowances_charges[i].is_charge == charge) {
				two.push_back(at("allowances_charges", i, "amount"));
			}
		}
	}
	if (!v.totals.tax.empty()) {
		two.push_back("totals.tax");
	} else {
		for (size_t i = 0; i < v.vat_breakdown.size(); i++) {
			two.push_back(at("vat_breakdown", i, "tax"));
		}
	}
	auto with_tax = two;
	with_tax.push_back("totals.tax_inclusive");
	marks.Mark(o.with_tax, with_tax);
	// (3) total with tax - prepaid + rounding = amount due; a computed total with tax brings (2)'s operands
	std::vector<std::string> three = {"totals.prepaid", "totals.rounding", "totals.payable"};
	if (o.with_tax_computed) {
		three.insert(three.end(), two.begin(), two.end());
	} else {
		three.push_back("totals.tax_inclusive");
	}
	marks.Mark(o.payable, three);
	// (4) per VAT row
	std::vector<Relation> rows;
	CheckVatRows(v, [](size_t, const std::string &, const char *, Severity) {}, &rows);
	for (size_t i = 0; i < rows.size(); i++) {
		marks.Mark(rows[i],
		           {at("vat_breakdown", i, "taxable"), at("vat_breakdown", i, "rate"), at("vat_breakdown", i, "tax")});
	}
	return marks;
}

//! The booking fields in the order they are named; `required` ones count as 0 when missing (F4).
struct BookingField {
	const char *path;
	bool required;
};
const BookingField kBookingFields[] = {{"number", true},         {"issue_date", true}, {"seller.name", true},
                                       {"seller.vat_id", false}, {"currency", true},   {"totals.tax", false},
                                       {"totals.payable", true}};

bool IsAlnum(char c) {
	return IsDigit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

//! `needle` occurs in `text` as a token: no letter or digit right before or after, nor a '.', ',' or '\'' that joins
//! it to a digit on the other side ("1" in "1,00", "7" in "0.7").
bool FindToken(const std::string &text, const std::string &needle) {
	auto sep = [](char c) { return c == '.' || c == ',' || c == '\''; };
	bool digit_first = IsDigit(needle.front()), digit_last = IsDigit(needle.back());
	for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) {
		size_t end = at + needle.size();
		bool before = at > 0 && (IsAlnum(text[at - 1]) ||
		                         (digit_first && at > 1 && sep(text[at - 1]) && IsDigit(text[at - 2])));
		bool after = end < text.size() && (IsAlnum(text[end]) ||
		                                   (digit_last && end + 1 < text.size() && sep(text[end]) && IsDigit(text[end + 1])));
		if (!before && !after) {
			return true;
		}
	}
	return false;
}

} // namespace

// ---- PageText ------------------------------------------------------------------------------------------------------

PageText::PageText(const std::vector<std::string> &pages) {
	std::string joined;
	for (auto &p : pages) {
		joined += p;
		joined += ' ';
	}
	text_ = Normalise(joined);
	compact_ = WithoutSpaces(text_);
	auto numbers = NumbersIn(text_);
	numbers_.assign(numbers.begin(), numbers.end()); // sorted
}

bool PageText::HasText(const std::string &value) const {
	auto needle = Normalise(value);
	if (!Available() || needle.empty()) {
		return false;
	}
	return needle.size() < kMinPlainText ? FindToken(text_, needle) : text_.find(needle) != std::string::npos;
}

bool PageText::HasId(const std::string &value) const {
	auto needle = WithoutSpaces(Normalise(value));
	if (!Available() || needle.empty()) {
		return false;
	}
	if (needle.size() < kMinPlainId) {
		return HasText(value);
	}
	return compact_.find(needle) != std::string::npos;
}

bool PageText::HasAmount(const std::string &value) const {
	Decimal d;
	if (!Available() || value.empty() || !Decimal::Parse(value, d)) {
		return false;
	}
	return std::binary_search(numbers_.begin(), numbers_.end(), d.Abs().ToString());
}

bool PageText::HasDate(const std::string &value) const {
	int y, m, d;
	if (!Available() || !ParseIso(value, y, m, d)) {
		return false;
	}
	const std::string yyyy = std::to_string(y), yy = Two(y % 100);
	const std::vector<std::string> days = {Two(d), std::to_string(d)}, months = {Two(m), std::to_string(m)};
	std::vector<std::string> needles = {value, yyyy + "/" + Two(m) + "/" + Two(d)};
	for (auto &dd : days) {
		for (auto &mm : months) {
			for (char sep : {'.', '/', '-'}) {
				needles.push_back(dd + sep + mm + sep + yyyy);
				needles.push_back(dd + sep + mm + sep + yy);
			}
			needles.push_back(mm + "/" + dd + "/" + yyyy); // US order
		}
	}
	auto words = days;
	if (d == 1) {
		words.push_back("1er");
	}
	for (auto *name : MonthNames()[m - 1]) {
		std::string month(name);
		for (auto &dd : words) {
			needles.push_back(dd + " " + month + " " + yyyy);
			needles.push_back(dd + ". " + month + " " + yyyy);
			needles.push_back(month + " " + dd + ", " + yyyy);
			needles.push_back(month + " " + dd + " " + yyyy);
		}
	}
	for (auto &n : needles) {
		if (FindBounded(text_, n)) {
			return true;
		}
	}
	return false;
}

// ---- checks --------------------------------------------------------------------------------------------------------

bool IbanValid(const std::string &iban) {
	std::string s;
	for (char c : iban) {
		if (c != ' ') {
			s += Upper(c);
		}
	}
	if (s.size() < 15 || s.size() > 34 || !IsUpper(s[0]) || !IsUpper(s[1]) || !IsDigit(s[2]) || !IsDigit(s[3])) {
		return false;
	}
	unsigned remainder = 0;
	for (char c : s.substr(4) + s.substr(0, 4)) {
		if (IsDigit(c)) {
			remainder = (remainder * 10 + static_cast<unsigned>(c - '0')) % 97;
		} else if (IsUpper(c)) {
			remainder = (remainder * 100 + static_cast<unsigned>(c - 'A') + 10) % 97;
		} else {
			return false;
		}
	}
	return remainder == 1;
}

bool BicPlausible(const std::string &bic) {
	if (bic.size() != 8 && bic.size() != 11) {
		return false;
	}
	for (size_t i = 0; i < bic.size(); i++) {
		if (!(IsUpper(bic[i]) || (i >= 6 && IsDigit(bic[i])))) {
			return false;
		}
	}
	return InCodeList(CodeList::Country, bic.substr(4, 2));
}

bool VatIdPlausible(const std::string &vat_id) {
	std::string s;
	for (char c : vat_id) {
		if (c != ' ' && c != '.' && c != '-') {
			s += Upper(c);
		}
	}
	if (s.size() < 4 || s.size() > 15 || !InCodeList(CodeList::VatPrefix, s.substr(0, 2))) {
		return false;
	}
	return std::all_of(s.begin() + 2, s.end(), [](char c) { return IsDigit(c) || IsUpper(c); });
}

// ---- Assess --------------------------------------------------------------------------------------------------------

Confidence Assess(const Extraction &x, const std::vector<std::string> &page_texts, double min_confidence,
                  const ParseContext *ctx) {
	auto poll = [ctx] {
		if (ctx) {
			ctx->CheckCancel();
		}
	};
	poll();
	Confidence out;
	PageText page(page_texts);
	poll();
	auto marks = Relations(x.invoice, x.other_taxes);
	std::set<std::string> rejected; // map.value locations: the column is NULL
	for (auto &w : x.warnings) {
		if (w.rule == "map.value") {
			rejected.insert(w.location);
		}
	}
	// issue date after due date (as converted: a rejected date is empty); ISO dates compare as text
	bool dates_wrong =
	    !x.invoice.issue_date.empty() && !x.invoice.due_date.empty() && x.invoice.due_date < x.invoice.issue_date;
	for (auto &kv : x.raw) {
		poll();
		const std::string &key = kv.first, &value = kv.second;
		auto generic = Generic(key);
		auto how = HowFor(generic);
		// 1. evidence
		double c;
		bool not_on_page = false;
		if (!page.Available()) {
			c = how != How::Coded && how != How::Mapped && marks.holds.count(key) ? kEvidenceNoTextRelationHolds
			                                                                      : kEvidenceNoText;
		} else if (how == How::Coded) {
			c = kEvidenceCoded;
		} else if (how == How::Mapped) {
			c = kEvidenceMapped;
		} else {
			bool found = how == How::Amount ? page.HasAmount(value)
			             : how == How::Date ? page.HasDate(value)
			             : how == How::Id   ? page.HasId(value)
			                                : page.HasText(value);
			c = found ? kEvidenceFound : kEvidenceNotOnPage;
			not_on_page = !found;
		}
		// 2. checks
		int failed = FailedChecks(generic, value) + ((key == "issue_date" || key == "due_date") && dates_wrong) +
		             (AskedUnsigned(generic) && Negative(value));
		for (int i = 0; i < failed; i++) {
			c *= kFailedCheckFactor;
		}
		// 3. totals
		if (marks.fails.count(key)) {
			c = std::min(c, kFailedTotalsCap);
		}
		// 4. schema
		bool is_rejected = rejected.count(key) > 0;
		if (is_rejected) {
			c = 0;
		}
		out.fields[key] = c;
		if (is_rejected) {
			continue; // map.value already warns at this location
		}
		if (not_on_page) {
			out.warnings.push_back(
			    LlmDiag(Severity::Info, "llm.not_on_page", key, "the value was not found in the PDF's text layer"));
		}
		if (c < min_confidence) {
			char buf[96];
			snprintf(buf, sizeof buf, "confidence %.2f is below llm_min_confidence %.2f", c, min_confidence);
			out.warnings.push_back(LlmDiag(Severity::Warning, "llm.low_confidence", key, buf));
		}
	}
	// a derived value (llm.derived, not the model's) is as sure as the least sure value it follows from
	for (auto &kv : x.derived) {
		double c = 1.0;
		std::string names;
		for (auto &key : kv.second) {
			auto it = out.fields.find(key);
			c = std::min(c, it == out.fields.end() ? 0.0 : it->second);
			names += (names.empty() ? "" : ", ") + key;
		}
		out.fields[kv.first] = c;
		if (c < min_confidence) {
			char buf[96];
			snprintf(buf, sizeof buf, "confidence %.2f is below llm_min_confidence %.2f", c, min_confidence);
			out.warnings.push_back(LlmDiag(Severity::Warning, "llm.low_confidence", kv.first,
			                               std::string(buf) + " (derived from " + names + ")"));
		}
	}
	double document = 1.0;
	const char *lowest = nullptr;
	for (auto &f : kBookingFields) {
		auto it = out.fields.find(f.path);
		double c;
		if (it != out.fields.end()) {
			c = it->second;
		} else if (f.required) {
			c = 0.0;
			out.warnings.push_back(LlmDiag(Severity::Info, "llm.missing", f.path,
			                               "the model returned no value for this booking field; the document "
			                               "confidence counts it as 0"));
		} else {
			continue;
		}
		if (!lowest || c < document) {
			document = c;
			lowest = f.path;
		}
	}
	out.document = document;
	if (document < min_confidence) {
		char buf[160];
		snprintf(buf, sizeof buf, "document confidence %.2f is below llm_min_confidence %.2f (lowest booking field: %s)",
		         document, min_confidence, lowest);
		out.warnings.push_back(LlmDiag(Severity::Warning, "llm.low_confidence", "", buf));
	}
	return out;
}

} // namespace llm
} // namespace edi
