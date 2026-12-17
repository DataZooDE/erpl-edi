// The FA(3) projection (ADR 0009 decisions 1-8): a completed invoice in FA(3) terms. See edi_project_ksef.hpp.
//
// Every model path the projection writes or derives from goes into `carried`; at the end every other filled path is
// either routing metadata (an Info note), named in `drop` (Info write.dropped), or write.not_carried (an error unless
// allow_lossy). Values are checked where FA(3) is narrower than the model (lengths, NIP check digit, enumerations), so
// that a problem of the row is named as such and never surfaces as a schema error.

#include "edi_project_ksef.hpp"

#include "edi_complete.hpp"
#include "edi_decimal.hpp"
#include "edi_map.hpp"

#include <algorithm>
#include <cstdio>
#include <map>

namespace edi {

namespace {

const KsefBucketNames BUCKET_NAMES[KSEF_BUCKETS] = {
    {"P_13_1", "P_14_1", "P_14_1W"}, {"P_13_2", "P_14_2", "P_14_2W"}, {"P_13_3", "P_14_3", "P_14_3W"},
    {"P_13_4", "P_14_4", "P_14_4W"}, {"P_13_5", "P_14_5", nullptr},    {"P_13_6_1", nullptr, nullptr},
    {"P_13_6_2", nullptr, nullptr},  {"P_13_6_3", nullptr, nullptr},   {"P_13_7", nullptr, nullptr},
    {"P_13_8", nullptr, nullptr},    {"P_13_9", nullptr, nullptr},     {"P_13_10", nullptr, nullptr},
    {"P_13_11", nullptr, nullptr},
};
constexpr int B_OSS = 4, B_KR = 5, B_WDT = 6, B_EX = 7, B_ZW = 8, B_NP1 = 9, B_NP2 = 10, B_OO = 11, B_MARGIN = 12;

const char *const BUCKET_TABLE =
    "S 23/22 -> 23, S 8/7 -> 8, S 5 -> 5, S 4/3 -> 4, S with lines[].ksef.oss -> P_13_5 (P_12_XII), Z 0 -> 0 KR, "
    "K goods -> 0 WDT, K services -> np II, G 0 -> 0 EX, E -> zw (or the margin scheme with VATEX-EU-D/F/I/J), "
    "O -> np I, AE: buyer in PL -> oo, in another EU state -> np II, outside the EU -> np I";

const char *const EU[] = {"AT", "BE", "BG", "CY", "CZ", "DK", "EE", "FI", "FR", "DE", "EL", "HR", "HU", "IE",
                          "IT", "LV", "LT", "LU", "MT", "NL", "PL", "PT", "RO", "SK", "SI", "ES", "SE", "XI"};

bool InEu(const std::string &country) {
	auto c = country == "GR" ? std::string("EL") : country;
	return std::any_of(std::begin(EU), std::end(EU), [&](const char *e) { return c == e; });
}

Decimal Dec(const std::string &s) {
	Decimal d;
	if (!s.empty()) {
		Decimal::Parse(s, d);
	}
	return d;
}

Decimal Hundred() {
	return Decimal(100);
}

std::string Money(const Decimal &d) {
	return d.Round(2).ToString(2);
}

//! The sign of a decimal text flipped, as written otherwise; "" and zero stay.
std::string NegText(const std::string &s) {
	if (s.empty() || Dec(s).IsZero()) {
		return s;
	}
	return s[0] == '-' ? s.substr(1) : "-" + s;
}

std::string Signed(const std::string &s, bool negate) {
	return negate ? NegText(s) : s;
}

size_t Utf8Length(const std::string &s) {
	size_t n = 0;
	for (unsigned char c : s) {
		n += (c & 0xC0) != 0x80;
	}
	return n;
}

bool Digits(const std::string &s) {
	return !s.empty() && s.find_first_not_of("0123456789") == std::string::npos;
}

std::string PercentEncode(const std::string &s) {
	static const char *HEX = "0123456789ABCDEF";
	std::string out;
	for (unsigned char c : s) {
		if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' ||
		    c == '~') {
			out += char(c);
		} else {
			out += '%';
			out += HEX[c >> 4];
			out += HEX[c & 15];
		}
	}
	return out;
}

//! YYYY-MM-DD with a real month and day.
bool CalendarDate(const std::string &s) {
	if (s.size() != 10 || s[4] != '-' || s[7] != '-' || !Digits(s.substr(0, 4)) || !Digits(s.substr(5, 2)) ||
	    !Digits(s.substr(8, 2))) {
		return false;
	}
	int y = std::stoi(s.substr(0, 4)), m = std::stoi(s.substr(5, 2)), d = std::stoi(s.substr(8, 2));
	static const int DAYS[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	if (m < 1 || m > 12 || d < 1) {
		return false;
	}
	bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
	return d <= DAYS[m - 1] + (m == 2 && leap ? 1 : 0);
}

//! An xsd:dateTime in UTC as FA(3) writes it: YYYY-MM-DDTHH:MM:SS[.f…]Z, every part in range.
bool UtcDateTime(const std::string &x) {
	if (x.size() < 20 || x[10] != 'T' || x[13] != ':' || x[16] != ':' || x.back() != 'Z' || !CalendarDate(x.substr(0, 10))) {
		return false;
	}
	auto hh = x.substr(11, 2), mm = x.substr(14, 2), ss = x.substr(17, 2);
	if (!Digits(hh) || !Digits(mm) || !Digits(ss) || std::stoi(hh) > 23 || std::stoi(mm) > 59 || std::stoi(ss) > 59) {
		return false;
	}
	auto rest = x.substr(19, x.size() - 20); // between the seconds and Z
	return rest.empty() || (rest[0] == '.' && rest.size() >= 2 && rest.size() <= 10 && Digits(rest.substr(1)));
}

std::string Idx(const std::string &path, size_t i) {
	return path + "[" + std::to_string(i + 1) + "]";
}

//! A TNumerKSeF: <10 digits NIP>-<YYYYMMDD>-<6 hex>-[-]<6 hex>-<2 hex>, loosely (the schema has the exact pattern).
bool KsefNumberShape(const std::string &s) {
	if (s.size() < 35 || s.size() > 36) {
		return false;
	}
	for (char c : s) {
		if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || c == '-')) {
			return false;
		}
	}
	return s[10] == '-' && s[19] == '-';
}

std::string BuyerCountryOf(const Invoice &v) {
	auto &c = v.buyer.address.country;
	if (!c.empty()) {
		return c;
	}
	auto &vat = v.buyer.vat_id;
	if (vat.size() > 2 && vat[0] >= 'A' && vat[0] <= 'Z' && vat[1] >= 'A' && vat[1] <= 'Z') {
		return vat.substr(0, 2) == "EL" ? "GR" : vat.substr(0, 2);
	}
	return "";
}

bool MarginOf(const Invoice &v, const std::string &category) {
	if (category != "E") {
		return false;
	}
	if (!v.ksef.annotations.margin_scheme.empty()) {
		return true;
	}
	for (auto &b : v.vat_breakdown) {
		auto &c = b.exemption_code;
		if (b.category == "E" && (c == "VATEX-EU-D" || c == "VATEX-EU-F" || c == "VATEX-EU-I" || c == "VATEX-EU-J")) {
			return true;
		}
	}
	return false;
}

//! The bucket of a category and rate with the line facts (decision 4): -1 for no FA(3) rate, -2 for K without its
//! supply, -3 for AE without the buyer's country.
int BucketOf(const Invoice &v, const std::string &category, const std::string &rate, const std::string &oss,
             const std::string &supply) {
	auto r = Dec(rate);
	auto is = [&](int x) { return r == Decimal(x); };
	if (category == "S") {
		if (oss == "true") {
			return B_OSS;
		}
		if (is(23) || is(22)) {
			return 0;
		}
		if (is(8) || is(7)) {
			return 1;
		}
		if (is(5)) {
			return 2;
		}
		if (is(4) || is(3)) {
			return 3;
		}
		return -1;
	}
	if (category == "Z") {
		return B_KR;
	}
	if (category == "K") {
		return supply == "goods" ? B_WDT : supply == "services" ? B_NP2 : -2;
	}
	if (category == "G") {
		return B_EX;
	}
	if (category == "E") {
		return MarginOf(v, category) ? B_MARGIN : B_ZW;
	}
	if (category == "O") {
		return B_NP1;
	}
	if (category == "AE") {
		auto country = BuyerCountryOf(v);
		return country.empty() ? -3 : country == "PL" ? B_OO : InEu(country) ? B_NP2 : B_NP1;
	}
	return -1;
}

class Projector {
public:
	Projector(const Invoice &inv, const KsefOptions &opt, bool lossy, std::vector<Diagnostic> &problems)
	    : v_(inv), opt_(opt), lossy_(lossy), problems_(problems) {
	}

	KsefProjection Run() {
		Kind();
		Header();
		Parties();
		Lines();
		Converted();
		Notes();
		Buckets();
		TaxInPln();
		Annotations();
		Correction();
		Settlement();
		Payment();
		References();
		Footer();
		Sweep();
		return std::move(out_);
	}

private:
	const Invoice &v_;
	const KsefOptions &opt_;
	const bool lossy_;
	std::vector<Diagnostic> &problems_;
	KsefProjection out_;
	bool negate_ = false; // 381: every amount negated (decision 3)
	bool kor_ = false, roz_ = false, zal_ = false;
	// buckets: per bucket, per (category, rate) group, the model amount of lines and converted lines
	std::map<std::string, std::map<int, Decimal>> share_;
	std::vector<int> line_bucket_;

	// ---- problems and bookkeeping -------------------------------------------------------------------------------
	void Problem(const char *rule, const std::string &at, const std::string &message, Severity severity = Severity::Error) {
		Diagnostic d;
		d.kind = DiagKind::Write;
		d.severity = severity;
		d.rule = rule;
		d.location = at;
		d.message = message;
		problems_.push_back(std::move(d));
	}
	//! Whether a problem with this rule was already reported at `at` (one report per field).
	bool Said(const char *rule, const std::string &at) const {
		return std::any_of(problems_.begin(), problems_.end(),
		                   [&](const Diagnostic &d) { return d.rule == rule && d.location == at; });
	}
	void Take(const std::string &path) {
		out_.carried.insert(path);
	}
	//! A text written into an element that holds at most `max` characters.
	std::string Text(const std::string &path, const std::string &value, size_t max, const char *element) {
		Take(path);
		if (Utf8Length(value) > max) {
			Problem("write.value", path,
			        path + " has " + std::to_string(Utf8Length(value)) + " characters; FA(3) " + element + " holds " +
			            std::to_string(max));
		}
		return value;
	}
	//! A date FA(3) holds from `min` to 2050-01-01 (TDataT from 2006-01-01, TData from 2016-07-01).
	void Date(const std::string &path, const std::string &value, const char *min, const char *element) {
		if (value.empty()) {
			return;
		}
		if (!CalendarDate(value) || value < min || value > "2050-01-01") {
			Problem("write.value", path,
			        "'" + BoundedSnippet(value) + "' is not a date FA(3) takes for " + element + " (" + min +
			            " to 2050-01-01)");
		}
	}
	//! A number given as is (a ksef field, not completed): its shortest text, at least `min_places` decimals; more than
	//! `places` decimals do not fit the FA(3) type (TKwotowy 2, TIlosci 6, TKwotowy2 8): write.value. A DECIMAL column
	//! arrives with its scale (1500.0000000000), which is the same number.
	std::string Num(const std::string &path, const std::string &value, uint32_t places, uint32_t min_places,
	                const char *element) {
		Take(path);
		if (value.empty()) {
			return value;
		}
		Decimal d;
		if (!Decimal::Parse(value, d)) {
			Problem("write.value", path, "'" + BoundedSnippet(value) + "' is not a number (" + element + ")");
			return value;
		}
		if (d.Places() > places) {
			Problem("write.value", path,
			        path + " has " + std::to_string(d.Places()) + " decimals; FA(3) " + element + " holds " +
			            std::to_string(places));
		}
		return d.ToString(min_places);
	}
	static std::string Key(const std::string &category, const std::string &rate) {
		auto r = category == "O" || rate.empty() ? std::string() : Dec(rate).ToString();
		return category + "|" + r;
	}

	// ---- kind and signs (decision 3) ----------------------------------------------------------------------------
	void Kind() {
		const auto &t = v_.type_code;
		Take("type_code");
		std::string derived = t == "380" || t == "389" ? "VAT" : t == "386" ? "ZAL" : t == "381" || t == "384" ? "KOR" : "";
		if (derived.empty()) {
			Problem("write.code", "type_code",
			        "document type " + t + " has no FA(3) RodzajFaktury: 380 and 389 are VAT, 386 ZAL, 381 and 384 KOR "
			        "(ksef.kind ROZ or UPR with 380, KOR_ZAL or KOR_ROZ with 381 or 384)");
		}
		auto kind = v_.ksef.kind.empty() ? derived : v_.ksef.kind;
		if (!v_.ksef.kind.empty()) {
			Take("ksef.kind");
			static const std::map<std::string, std::vector<std::string>> ALLOWED {
			    {"VAT", {"380", "389"}}, {"ZAL", {"386"}},        {"KOR", {"381", "384"}},     {"ROZ", {"380"}},
			    {"UPR", {"380"}},        {"KOR_ZAL", {"381", "384"}}, {"KOR_ROZ", {"381", "384"}}};
			auto it = ALLOWED.find(kind);
			if (it == ALLOWED.end()) {
				Problem("write.code", "ksef.kind",
				        "ksef.kind '" + kind + "' is not an FA(3) RodzajFaktury: VAT, KOR, ZAL, ROZ, UPR, KOR_ZAL, KOR_ROZ");
			} else if (!t.empty() && std::find(it->second.begin(), it->second.end(), t) == it->second.end()) {
				std::string list;
				for (auto &c : it->second) {
					list += (list.empty() ? "" : " or ") + c;
				}
				Problem("write.code", "ksef.kind",
				        "ksef.kind " + kind + " needs type_code " + list + ", not " + t + " (decision 3)");
			}
		}
		out_.kind = kind;
		negate_ = t == "381";
		// decision 3 as decided after the crew's F1: a 384 is written as given, whatever its sign; a 381 states
		// positive amounts (EN 16931) and is negated on write. A 381 adding up below zero would be written as an
		// increase.
		if (t == "381" && Dec(v_.totals.tax_inclusive).IsNegative()) {
			Problem("write.value", "type_code",
			        "a 381 credit note states its amounts as positive (FA(3) gets them negated), but this one adds up to " +
			            v_.totals.tax_inclusive +
			            ": write a correction with negative amounts as 384, or give the 381 positive amounts");
		}
		kor_ = kind == "KOR" || kind == "KOR_ZAL" || kind == "KOR_ROZ";
		roz_ = kind == "ROZ";
		zal_ = kind == "ZAL";
	}

	// ---- header -------------------------------------------------------------------------------------------------
	void Header() {
		auto &k = v_.ksef;
		std::string at = k.generated_at.empty() ? opt_.generated_at : k.generated_at;
		if (!k.generated_at.empty()) {
			Take("ksef.generated_at");
		}
		if (at.empty()) {
			Problem("write.missing", "ksef.generated_at",
			        "FA(3) needs the time the file was made (DataWytworzeniaFa): give ksef.generated_at, or the option "
			        "prepared_at");
		} else {
			auto x = at;
			if (x.size() > 10 && x[10] == ' ') {
				x[10] = 'T';
			}
			if (!x.empty() && x.back() != 'Z') {
				x += 'Z';
			}
			if (!UtcDateTime(x) || x.substr(0, 10) < "2021-10-01" || x.substr(0, 10) > "2050-01-01") {
				Problem("write.value", "ksef.generated_at",
				        "'" + BoundedSnippet(at) + "' is not a time FA(3) takes: UTC as YYYY-MM-DD HH:MM:SS[.f] without an "
				        "offset, from 2021-10-01 to 2050-01-01");
			}
			out_.generated_at = x;
		}
		auto info = k.system_info.empty() ? opt_.system_info : k.system_info;
		if (!k.system_info.empty()) {
			Take("ksef.system_info");
		}
		out_.system_info = Text("ksef.system_info", info.empty() ? std::string("erpl_edi") : info, 256, "SystemInfo");
		if (k.system_info.empty()) {
			out_.carried.erase("ksef.system_info");
		}
		Take("currency");
		out_.currency = v_.currency;
		Take("issue_date");
		out_.p1_date = v_.issue_date;
		Date("issue_date", v_.issue_date, "2006-01-01", "P_1");
		out_.p1m = Text("ksef.issue_place", k.issue_place, 256, "P_1M");
		out_.p2_number = Text("number", v_.number, 256, "P_2");
		if (!v_.delivery.date.empty()) {
			Take("delivery.date");
			out_.p6 = v_.delivery.date;
			Date("delivery.date", v_.delivery.date, "2006-01-01", "P_6");
		} else if (!v_.period_start.empty() || !v_.period_end.empty()) {
			if (v_.period_start.empty() || v_.period_end.empty()) {
				Problem("write.missing", v_.period_start.empty() ? "period_start" : "period_end",
				        "FA(3) OkresFa has both the first and the last day of the period");
			}
			Take("period_start");
			Take("period_end");
			out_.p6_od = v_.period_start;
			out_.p6_do = v_.period_end;
			Date("period_start", v_.period_start, "2006-01-01", "P_6_Od");
			Date("period_end", v_.period_end, "2006-01-01", "P_6_Do");
		}
		auto flag = [&](const std::string &value, const char *path, std::string &into) {
			if (value == "true") {
				into = "1";
			}
			if (!value.empty()) {
				Take(path);
			}
		};
		flag(k.fiscal_receipt, "ksef.fiscal_receipt", out_.fp);
		flag(k.related_parties, "ksef.related_parties", out_.tp);
		flag(k.excise_refund, "ksef.excise_refund", out_.zwrot_akcyzy);
	}

	// ---- parties (decisions 2, 7) -------------------------------------------------------------------------------
	KsefAddressOut AddressOf(const Party &p, const std::string &at) {
		KsefAddressOut a;
		auto &ad = p.address;
		std::string tail = ad.postcode;
		if (!ad.city.empty()) {
			tail += (tail.empty() ? "" : " ") + ad.city;
		}
		if (!ad.subdivision.empty()) {
			tail += (tail.empty() ? "" : ", ") + ad.subdivision;
		}
		std::vector<std::string> lines = ad.lines;
		if (!lines.empty() && !tail.empty() && lines.back() == tail) {
			lines.pop_back(); // read back from FA(3): AdresL2 is the last line and gave postcode and city
		} else if (tail.empty() && lines.size() >= 2) {
			tail = lines.back();
			lines.pop_back();
		}
		std::string l1;
		for (auto &l : lines) {
			l1 += (l1.empty() ? "" : ", ") + l;
		}
		if (l1.empty()) {
			l1.swap(tail);
		}
		for (size_t i = 0; i < ad.lines.size(); i++) {
			Take(Idx(at + ".address.lines", i));
			out_.excused.insert(Idx(at + ".address.lines", i));
		}
		for (auto *f : {"city", "postcode", "subdivision", "country"}) {
			Take(at + ".address." + f);
			if (std::string(f) != "country") {
				out_.excused.insert(at + ".address." + f); // AdresL2 "postcode city" is split again only in Poland
			}
		}
		a.country = ad.country;
		a.l1 = l1;
		a.l2 = tail;
		if ((!l1.empty() || !tail.empty()) && ad.country.empty()) {
			Problem("write.missing", at + ".address.country", "an FA(3) address needs its country (KodKraju)");
		}
		for (auto *part : {&a.l1, &a.l2}) {
			if (Utf8Length(*part) > 512) {
				Problem("write.value", at + ".address.lines",
				        "an FA(3) address line (AdresL1, AdresL2) holds 512 characters; this one has " +
				            std::to_string(Utf8Length(*part)));
			}
		}
		return a;
	}

	void Contact(const Party &p, const std::string &at, KsefPartyOut &o) {
		o.email = Text(at + ".contact.email", p.contact.email, 255, "Email");
		// TAdresEmail: (.)+@(.)+, at least 3 characters
		auto atpos = o.email.find('@');
		if (!o.email.empty() && (atpos == std::string::npos || atpos == 0 || atpos + 1 == o.email.size() ||
		                         o.email.find_first_of("\r\n") != std::string::npos)) {
			Problem("write.value", at + ".contact.email",
			        "'" + BoundedSnippet(o.email) + "' is not an e-mail address FA(3) takes (text@text)");
		}
		Take(at + ".contact.phone");
		o.phone = p.contact.phone;
		if (Utf8Length(o.phone) > 16) {
			Problem("write.value", at + ".contact.phone", "an FA(3) phone number (Telefon) holds 16 characters");
		}
	}

	//! NIP of Podmiot1 / PodmiotUpowazniony (decision 7): from vat_id without PL, else from tax_number.
	std::string Nip(const Party &p, const std::string &at) {
		Take(at + ".vat_id");
		Take(at + ".tax_number");
		std::string nip;
		std::string from = at + ".vat_id";
		if (p.vat_id.size() > 2 && p.vat_id.compare(0, 2, "PL") == 0) {
			nip = p.vat_id.substr(2);
		} else if (!p.vat_id.empty()) {
			Problem("write.value", at + ".vat_id",
			        "FA(3) names this party by its Polish NIP; '" + BoundedSnippet(p.vat_id) +
			            "' is not a PL VAT number (write PL1234567890, or the NIP as tax_number)");
			return "";
		}
		if (!p.tax_number.empty()) {
			if (nip.empty()) {
				nip = p.tax_number;
				from = at + ".tax_number";
			} else if (p.tax_number != nip) {
				Problem("write.value", at + ".tax_number",
				        "tax_number " + BoundedSnippet(p.tax_number) + " is not the NIP of vat_id " + BoundedSnippet(p.vat_id));
			}
		}
		if (nip.empty()) {
			Problem("write.missing", at + ".vat_id", "FA(3) needs this party's NIP: vat_id PL1234567890, or tax_number");
		} else if (!ValidNip(nip)) {
			Problem("write.value", from, "'" + BoundedSnippet(nip) + "' is not a NIP: ten digits with the check digit "
			                             "(weights 6 5 7 2 3 4 5 6 7), as KSeF checks it");
		}
		return nip;
	}

	//! DaneIdentyfikacyjne of Podmiot2 / Podmiot3 (decision 7).
	KsefIdOut Identity(const Party &p, const std::string &at, bool idwew_allowed) {
		KsefIdOut id;
		id.name = Text(at + ".name", p.name, 512, "Nazwa");
		Take(at + ".vat_id");
		auto &vat = p.vat_id;
		auto prefix = vat.size() > 2 ? vat.substr(0, 2) : std::string();
		auto country = p.address.country;
		if (prefix == "PL") {
			id.nip = vat.substr(2);
			if (!ValidNip(id.nip)) {
				Problem("write.value", at + ".vat_id", "'" + BoundedSnippet(vat) + "' is not a Polish VAT number: PL and "
				                                       "ten digits with the NIP check digit");
			}
			if (!p.tax_number.empty()) {
				Take(at + ".tax_number");
				if (p.tax_number != id.nip) {
					Problem("write.value", at + ".tax_number",
					        "tax_number " + BoundedSnippet(p.tax_number) + " is not the NIP of vat_id " + BoundedSnippet(vat));
				}
			}
		} else if (!vat.empty() && InEu(prefix)) {
			id.kod_ue = prefix == "GR" ? "EL" : prefix;
			id.nr_vat_ue = vat.substr(2);
			bool ok = !id.nr_vat_ue.empty() && id.nr_vat_ue.size() <= 12 &&
			          id.nr_vat_ue.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ+*") == std::string::npos;
			if (!ok) {
				Problem("write.value", at + ".vat_id",
				        "'" + BoundedSnippet(vat) + "' is not an EU VAT number FA(3) takes: the country, then at most 12 "
				        "capital letters, digits, + or *");
			}
		} else if (!vat.empty()) { // outside the EU: the number with its country; it reads back as tax_number
			id.kod_kraju = country.empty() ? prefix : country;
			id.nr_id = vat;
			out_.excused.insert(at + ".vat_id");
		} else if (!p.tax_number.empty()) {
			Take(at + ".tax_number");
			if ((country.empty() || country == "PL") && ValidNip(p.tax_number)) {
				id.nip = p.tax_number;
			} else {
				id.kod_kraju = country;
				id.nr_id = p.tax_number;
			}
		} else {
			for (size_t i = 0; idwew_allowed && i < p.ids.size(); i++) {
				if (p.ids[i].scheme == "IDWew" && id.idwew.empty()) {
					Take(Idx(at + ".ids", i) + ".scheme");
					Take(Idx(at + ".ids", i) + ".id");
					id.idwew = p.ids[i].id;
				}
			}
			id.brak_id = id.idwew.empty();
		}
		if (!id.nr_id.empty() && Utf8Length(id.nr_id) > 50) {
			Problem("write.value", at + ".tax_number", "an FA(3) foreign tax number (NrID) holds 50 characters");
		}
		return id;
	}

	void Parties() {
		auto &k = v_.ksef;
		// Podmiot1
		auto &s = v_.seller;
		out_.p1.id.nip = Nip(s, "seller");
		out_.p1.id.name = Text("seller.name", s.name, 512, "Nazwa");
		out_.p1.address = AddressOf(s, "seller");
		if (!out_.p1.address.present()) {
			Problem("write.missing", "seller.address", "FA(3) needs the seller's address (Podmiot1/Adres): lines and country");
		}
		Contact(s, "seller", out_.p1);
		out_.p1.eori = Text("ksef.seller_eori", k.seller_eori, 256, "NrEORI");
		Take("ksef.seller_status");
		out_.p1.status = k.seller_status;
		if (!k.seller_status.empty() && !(k.seller_status.size() == 1 && k.seller_status[0] >= '1' && k.seller_status[0] <= '4')) {
			Problem("write.code", "ksef.seller_status",
			        "StatusInfoPodatnika is 1 liquidation, 2 restructuring, 3 bankruptcy, 4 inheritance");
		}
		// Podmiot2
		auto &b = v_.buyer;
		out_.p2.id = Identity(b, "buyer", false);
		out_.p2.address = AddressOf(b, "buyer");
		Contact(b, "buyer", out_.p2);
		out_.p2.eori = Text("ksef.buyer_eori", k.buyer_eori, 256, "NrEORI");
		out_.p2.customer_number = Text("ksef.buyer_customer_number", k.buyer_customer_number, 256, "NrKlienta");
		out_.p2.buyer_id = Text("ksef.buyer_id", k.buyer_id, 256, "IDNabywcy");
		// Podmiot3 and PodmiotUpowazniony
		for (size_t i = 0; i < v_.other_parties.size(); i++) {
			auto &o = v_.other_parties[i];
			auto at = Idx("other_parties", i);
			std::string rola, rola_pu;
			bool inna = false;
			auto &code = o.ksef.role_code;
			if (Digits(code) && code.size() <= 2 && std::stoi(code) >= 1 && std::stoi(code) <= 11) {
				rola = code;
			} else if (code.size() == 4 && code.compare(0, 3, "PU-") == 0) {
				rola_pu = code.substr(3);
			} else if (o.role == "II") {
				rola = "5";
			} else if (o.role == "PR") {
				rola = "6";
			} else if (o.role == "KSEF-OTHER") {
				inna = true;
			} else if (o.role.compare(0, 8, "KSEF-PU-") == 0) {
				rola_pu = o.role.substr(8);
			} else if (o.role.compare(0, 5, "KSEF-") == 0 && Digits(o.role.substr(5))) {
				rola = o.role.substr(5);
			} else {
				continue; // a role FA(3) has not: not carried (the sweep names it)
			}
			Take(at + ".role");
			Take(at + ".ksef.role_code");
			if (!rola_pu.empty()) {
				if (rola_pu != "1" && rola_pu != "2") {
					Problem("write.code", at + ".role", "PodmiotUpowazniony/RolaPU is 1 or 2 here (3 is tax_representative)");
				}
				if (out_.has_pu) {
					Problem("write.value", at, "FA(3) has one PodmiotUpowazniony; this invoice names two");
				}
				out_.has_pu = true;
				out_.pu = Upowazniony(o.party, at + ".party", rola_pu);
				continue;
			}
			KsefPartyOut p;
			p.id = Identity(o.party, at + ".party", true);
			p.address = AddressOf(o.party, at + ".party");
			Contact(o.party, at + ".party", p);
			p.rola = rola;
			if (inna) {
				p.opis_roli = Text(at + ".ksef.role_text", o.ksef.role_text, 256, "OpisRoli");
				if (p.opis_roli.empty()) {
					Problem("write.missing", at + ".ksef.role_text",
					        "a party in another role (RolaInna) needs the role in words (OpisRoli)");
				}
			} else if (!o.ksef.role_text.empty()) {
				Take(at + ".ksef.role_text"); // only for RolaInna; with a Rola it is its name
			}
			Take(at + ".ksef.share");
			p.udzial = o.ksef.share;
			if (!p.udzial.empty() && (Dec(p.udzial).IsNegative() || Hundred() < Dec(p.udzial) || Dec(p.udzial).Places() > 6)) {
				Problem("write.value", at + ".ksef.share", "a share (Udzial) is a percentage from 0 to 100, at most 6 decimals");
			}
			p.customer_number = Text(at + ".ksef.customer_number", o.ksef.customer_number, 256, "NrKlienta");
			p.buyer_id = Text(at + ".ksef.buyer_id", o.ksef.buyer_id, 256, "IDNabywcy");
			out_.p3.push_back(std::move(p));
		}
		if (out_.p3.size() > 100) {
			Problem("write.value", "other_parties", "FA(3) holds 100 further parties (Podmiot3); this invoice has " +
			                                            std::to_string(out_.p3.size()));
		}
		if (!v_.tax_representative.empty()) {
			if (out_.has_pu) {
				Problem("write.value", "tax_representative",
				        "FA(3) has one PodmiotUpowazniony; the tax representative and another party both need it");
			}
			out_.has_pu = true;
			out_.pu = Upowazniony(v_.tax_representative, "tax_representative", "3");
		}
	}

	KsefPartyOut Upowazniony(const Party &p, const std::string &at, const std::string &rola) {
		KsefPartyOut o;
		o.id.nip = Nip(p, at);
		o.id.name = Text(at + ".name", p.name, 512, "Nazwa");
		o.address = AddressOf(p, at);
		if (!o.address.present()) {
			Problem("write.missing", at + ".address", "FA(3) needs the address of an authorised party (PodmiotUpowazniony)");
		}
		Contact(p, at, o);
		o.rola_pu = rola;
		return o;
	}

	// ---- buckets (decision 4) -----------------------------------------------------------------------------------
	std::string BuyerCountry() {
		return BuyerCountryOf(v_);
	}

	//! The bucket of a category and rate with the line facts; -1 after a problem at `at`.
	int Classify(const std::string &category, const std::string &rate, const std::string &oss, const std::string &supply,
	             const std::string &at) {
		int b = BucketOf(v_, category, rate, oss, supply);
		if (b == -2) {
			Problem("write.missing", at,
			        "an intra-community supply (K) is goods (0 WDT) or services (np II) in FA(3): set lines[].ksef.supply");
			return -1;
		}
		if (b == -3) {
			Problem("write.missing", "buyer.address.country",
			        "reverse charge (AE) is oo for a buyer in Poland, np II in another EU state and np I outside the EU: "
			        "FA(3) needs the buyer's country");
			return -1;
		}
		if (b == -1) {
			Problem("write.code", at,
			        "VAT category " + category + (rate.empty() ? "" : " at " + rate + " %") +
			            " has no FA(3) rate (P_12); the buckets are: " + BUCKET_TABLE);
		}
		return b;
	}

	static const char *P12(int b, const std::string &rate) {
		static const char *const FIXED[] = {nullptr, nullptr, nullptr, nullptr, nullptr, "0 KR", "0 WDT",
		                                    "0 EX", "zw",     "np I",  "np II", "oo",    nullptr};
		(void)rate;
		return FIXED[b];
	}

	void Lines() {
		const size_t n = v_.lines.size();
		out_.real_lines = n;
		for (size_t i = 0; i < n; i++) {
			auto &l = v_.lines[i];
			auto at = Idx("lines", i);
			KsefLineOut o;
			o.nr = std::to_string(i + 1);
			Take(at + ".id");
			if (!l.id.empty() && l.id != o.nr) {
				o.uu_id = Text(at + ".id", l.id, 50, "UU_ID");
			}
			if (!l.period_start.empty() && l.period_start == l.period_end) {
				Take(at + ".period_start");
				Take(at + ".period_end");
				o.p6a = l.period_start;
				Date(at + ".period_start", l.period_start, "2006-01-01", "P_6A");
			}
			o.p7 = Text(at + ".item.name", l.item.name, 512, "P_7");
			o.indeks = Text(at + ".item.seller_item_id", l.item.seller_item_id, 50, "Indeks");
			if (l.item.standard_id.scheme == "0160") {
				Take(at + ".item.standard_id.scheme");
				o.gtin = Text(at + ".item.standard_id.id", l.item.standard_id.id, 20, "GTIN");
			}
			for (size_t k = 0; k < l.item.classifications.size(); k++) {
				auto &c = l.item.classifications[k];
				std::string *into = c.scheme == "PKWiU" ? &o.pkwiu : c.scheme == "CN" ? &o.cn : c.scheme == "PKOB" ? &o.pkob : nullptr;
				if (!into || !into->empty() || !c.version.empty()) {
					continue; // another scheme, a second one or a version: not carried
				}
				auto cat = Idx(at + ".item.classifications", k);
				Take(cat + ".scheme");
				*into = Text(cat + ".id", c.id, 50, c.scheme.c_str());
			}
			o.p8a = Text(at + ".unit", l.unit, 256, "P_8A");
			const bool before = l.ksef.before_correction == "true";
			Take(at + ".ksef.before_correction");
			o.stan_przed = before ? "1" : "";
			Take(at + ".quantity");
			o.p8b = Signed(Signed(l.quantity, negate_), before);
			if (Dec(l.quantity).Places() > 6) {
				Problem("write.value", at + ".quantity", "FA(3) P_8B holds 6 decimal places");
			}
			Take(at + ".price.net");
			Take(at + ".price.base_quantity");
			if (!l.price.base_unit.empty() && l.price.base_unit == l.unit) {
				Take(at + ".price.base_unit");
			}
			if (!l.price.net.empty()) {
				auto base = l.price.base_quantity.empty() ? Decimal(1) : Dec(l.price.base_quantity);
				auto exact = Decimal::Divide(Dec(l.price.net), base, 12), eight = Decimal::Divide(Dec(l.price.net), base, 8);
				if (exact != eight) {
					Problem("write.value", at + ".price.base_quantity",
					        "FA(3) has the price of one unit (P_9A, 8 decimal places): " + l.price.net + " / " +
					            l.price.base_quantity + " has more");
				}
				o.p9a = base == Decimal(1) ? Dec(l.price.net).ToString(2) : eight.ToString(2);
				if (base != Decimal(1)) {
					out_.excused.insert(at + ".price.net");
					out_.excused.insert(at + ".price.base_quantity");
				}
			}
			// line allowances: their sum in P_10, one marker each (decision 5); a line charge has no place
			Decimal p10;
			bool any = false;
			for (size_t k = 0; k < l.allowances_charges.size(); k++) {
				auto &a = l.allowances_charges[k];
				if (a.is_charge) {
					continue;
				}
				auto ac = Idx(at + ".allowances_charges", k);
				for (auto *f : {"amount", "reason", "reason_code", "base_amount", "percent", "vat_category", "vat_rate"}) {
					Take(ac + "." + f);
				}
				p10 = p10 + Dec(a.amount);
				any = true;
				out_.notes.push_back({o.nr, "erpl-edi:v1:BG-27",
				                      "amount=" + PercentEncode(a.amount) + ";reason=" + PercentEncode(a.reason) +
				                          ";code=" + PercentEncode(a.reason_code) + ";base=" + PercentEncode(a.base_amount) +
				                          ";percent=" + PercentEncode(a.percent)});
			}
			if (any) {
				o.p10 = Signed(Money(p10), negate_);
			}
			Take(at + ".net_amount");
			o.p11 = Signed(Signed(l.net_amount, negate_), before);
			auto &k = l.ksef;
			o.p9b = Num(at + ".ksef.gross_price", k.gross_price, 8, 2, "P_9B");
			o.p11a = Signed(Num(at + ".ksef.gross_amount", k.gross_amount, 2, 2, "P_11A"), negate_);
			o.p11vat = Signed(Num(at + ".ksef.vat_amount", k.vat_amount, 2, 2, "P_11Vat"), negate_);
			o.akcyza = Signed(Num(at + ".ksef.excise_amount", k.excise_amount, 2, 2, "KwotaAkcyzy"), negate_);
			Take(at + ".ksef.annex15");
			o.zal15 = k.annex15 == "true" ? "1" : "";
			Take(at + ".ksef.gtu");
			o.gtu = k.gtu;
			if (!k.gtu.empty() && !(k.gtu.size() == 6 && k.gtu.compare(0, 4, "GTU_") == 0 && Digits(k.gtu.substr(4)) &&
			                        std::stoi(k.gtu.substr(4)) >= 1 && std::stoi(k.gtu.substr(4)) <= 13)) {
				Problem("write.code", at + ".ksef.gtu", "GTU is GTU_01 to GTU_13");
			}
			Take(at + ".ksef.procedure");
			o.procedura = k.procedure;
			static const char *const PROC[] = {"WSTO_EE", "IED", "TT_D", "I_42", "I_63", "B_SPV", "B_SPV_DOSTAWA", "B_MPV_PROWIZJA"};
			if (!k.procedure.empty() &&
			    std::none_of(std::begin(PROC), std::end(PROC), [&](const char *p) { return k.procedure == p; })) {
				Problem("write.code", at + ".ksef.procedure",
				        "Procedura is one of WSTO_EE, IED, TT_D, I_42, I_63, B_SPV, B_SPV_DOSTAWA, B_MPV_PROWIZJA");
			}
			o.kurs = Num(at + ".ksef.exchange_rate", k.exchange_rate, 6, 0, "KursWaluty");
			if (o.kurs.empty() && !zal_ && v_.currency != "PLN" && !v_.ksef.exchange_rate.empty()) {
				o.kurs = Num("ksef.exchange_rate", v_.ksef.exchange_rate, 6, 0, "KursWaluty");
			}
			// bucket
			Take(at + ".vat.category");
			Take(at + ".vat.rate");
			Take(at + ".ksef.oss");
			Take(at + ".ksef.supply");
			int b = Classify(l.vat.category, l.vat.rate, k.oss, k.supply, at + ".vat");
			line_bucket_.push_back(b);
			if (b >= 0) {
				if (b == B_OSS) {
					o.p12_xii = Dec(l.vat.rate).ToString();
				} else if (b < B_OSS) {
					o.p12 = Dec(l.vat.rate).ToString();
				} else if (b != B_MARGIN) {
					o.p12 = P12(b, l.vat.rate);
				}
				share_[Key(l.vat.category, l.vat.rate)][b] = share_[Key(l.vat.category, l.vat.rate)][b] + Dec(l.net_amount);
			}
			out_.lines.push_back(std::move(o));
		}
	}

	//! Document allowances and charges as lines after the last real line (decision 5).
	void Converted() {
		const size_t n = v_.lines.size();
		for (size_t k = 0; k < v_.allowances_charges.size(); k++) {
			auto &a = v_.allowances_charges[k];
			auto at = Idx("allowances_charges", k);
			for (auto *f : {"amount", "reason", "reason_code", "base_amount", "percent", "vat_category", "vat_rate"}) {
				Take(at + "." + f);
			}
			KsefLineOut o;
			o.nr = std::to_string(n + k + 1);
			o.p7 = a.reason.empty() ? std::string(a.is_charge ? "Obci\xC4\x85\xC5\xBC" "enie" : "Rabat") : a.reason;
			if (Utf8Length(o.p7) > 512) {
				Problem("write.value", at + ".reason", "FA(3) P_7 holds 512 characters");
			}
			o.p8b = Signed(a.is_charge ? "1" : "-1", negate_);
			o.p9a = Dec(a.amount).ToString(2);
			o.p11 = Signed(a.is_charge ? a.amount : NegText(a.amount), negate_);
			// supply and oss from the lines of the same category and rate, when they all agree
			std::set<std::pair<std::string, std::string>> facts;
			for (auto &l : v_.lines) {
				if (l.vat.category == a.vat_category && Dec(l.vat.rate) == Dec(a.vat_rate)) {
					facts.insert({l.ksef.oss, l.ksef.supply});
				}
			}
			std::string oss, supply;
			if (facts.size() == 1) {
				oss = facts.begin()->first;
				supply = facts.begin()->second;
			} else if (facts.size() > 1 && (a.vat_category == "S" || a.vat_category == "K")) {
				Problem("write.missing", at + ".vat_category",
				        "the lines of VAT " + a.vat_category + " " + a.vat_rate +
				            " differ in lines[].ksef.oss or supply, so the FA(3) bucket of this allowance or charge "
				            "cannot be told; split it by bucket");
			}
			int b = Classify(a.vat_category, a.vat_rate, oss, supply, at + ".vat_category");
			if (b >= 0) {
				if (b == B_OSS) {
					o.p12_xii = Dec(a.vat_rate).ToString();
				} else if (b < B_OSS) {
					o.p12 = Dec(a.vat_rate).ToString();
				} else if (b != B_MARGIN) {
					o.p12 = P12(b, a.vat_rate);
				}
				auto key = Key(a.vat_category, a.vat_rate);
				share_[key][b] = share_[key][b] + (a.is_charge ? Dec(a.amount) : -Dec(a.amount));
			}
			out_.notes.push_back({o.nr, a.is_charge ? "erpl-edi:v1:BG-21" : "erpl-edi:v1:BG-20",
			                      "reason=" + PercentEncode(a.reason) + ";code=" + PercentEncode(a.reason_code) +
			                          ";base=" + PercentEncode(a.base_amount) + ";percent=" + PercentEncode(a.percent)});
			Problem("write.converted", Idx("allowances_charges", k),
			        std::string("FA(3) has no document-level ") + (a.is_charge ? "charge" : "allowance") +
			            "; it is written as line " + o.nr + " (P_8B " + o.p8b + ", P_9A " + a.amount +
			            ") with a marker that reads back as the " + (a.is_charge ? "charge" : "allowance"),
			    Severity::Info);
			out_.lines.push_back(std::move(o));
		}
		if (out_.lines.size() > 10000) {
			Problem("write.value", "lines",
			        "FA(3) holds 10 000 lines (FaWiersz); with the document allowances and charges as lines this invoice "
			        "has " + std::to_string(out_.lines.size()));
		}
	}

	void Notes() {
		std::vector<KsefNoteOut> notes;
		for (size_t i = 0; i < v_.notes.size(); i++) {
			auto at = Idx("notes", i);
			auto &n = v_.notes[i];
			Take(at + ".subject_code");
			notes.push_back({"", Text(at + ".subject_code", n.subject_code.empty() ? std::string("Uwagi") : n.subject_code, 256,
			                          "DodatkowyOpis/Klucz"),
			                 Text(at + ".text", n.text, 256, "DodatkowyOpis/Wartosc")});
		}
		for (size_t i = 0; i < v_.lines.size(); i++) {
			for (size_t k = 0; k < v_.lines[i].notes.size(); k++) {
				auto at = Idx(Idx("lines", i) + ".notes", k);
				auto &n = v_.lines[i].notes[k];
				notes.push_back({std::to_string(i + 1),
				                 Text(at + ".subject_code", n.subject_code.empty() ? std::string("Uwagi") : n.subject_code,
				                      256, "DodatkowyOpis/Klucz"),
				                 Text(at + ".text", n.text, 256, "DodatkowyOpis/Wartosc")});
			}
		}
		// the document notes first, then the line notes and markers in line order
		std::stable_sort(out_.notes.begin(), out_.notes.end(),
		                 [](const KsefNoteOut &a, const KsefNoteOut &b) { return std::stoul(a.nr) < std::stoul(b.nr); });
		std::vector<KsefNoteOut> line_notes;
		for (auto &n : notes) {
			(n.nr.empty() ? out_.notes : line_notes).push_back(n);
		}
		// merge: document notes, then by line: the model's line notes before the markers of that line
		std::vector<KsefNoteOut> merged;
		for (auto &n : notes) {
			if (n.nr.empty()) {
				merged.push_back(n);
			}
		}
		for (size_t line = 1; line <= out_.lines.size(); line++) {
			auto nr = std::to_string(line);
			for (auto &n : line_notes) {
				if (n.nr == nr) {
					merged.push_back(n);
				}
			}
			for (auto &n : out_.notes) {
				if (n.nr == nr) {
					merged.push_back(n);
				}
			}
		}
		out_.notes = std::move(merged);
		if (out_.notes.size() > 10000) {
			Problem("write.value", "notes", "FA(3) holds 10 000 DodatkowyOpis entries; notes and markers make " +
			                                    std::to_string(out_.notes.size()));
		}
	}

	void Buckets() {
		for (size_t i = 0; i < v_.vat_breakdown.size(); i++) {
			auto &row = v_.vat_breakdown[i];
			auto at = Idx("vat_breakdown", i);
			auto key = Key(row.category, row.rate);
			Take(at + ".exemption_reason");
			Take(at + ".exemption_code");
			auto it = share_.find(key);
			if (it == share_.end() || it->second.empty()) { // an advance invoice without lines: the row's own bucket
				int b = Classify(row.category, row.rate, "", "", at);
				if (b >= 0) {
					Add(b, Dec(row.taxable), Dec(row.tax));
				}
				continue;
			}
			if (it->second.size() == 1) {
				Add(it->second.begin()->first, Dec(row.taxable), Dec(row.tax));
				continue;
			}
			// one (category, rate) over several buckets (OSS and domestic): taxed per bucket, within 0.01 per extra one
			Decimal sum;
			std::vector<std::pair<int, Decimal>> parts;
			for (auto &part : it->second) {
				auto tax = Decimal::Divide(part.second * Dec(row.rate), Hundred(), 2);
				parts.push_back({part.first, tax});
				sum = sum + tax;
				Add(part.first, part.second, tax);
			}
			Decimal tolerance;
			Decimal::Parse(std::to_string(it->second.size() - 1), tolerance);
			tolerance = Decimal::Divide(tolerance, Hundred(), 2);
			if (tolerance < (sum - Dec(row.tax)).Abs()) {
				Problem("write.total", at,
				        "VAT " + row.category + " " + row.rate + " % falls into several FA(3) buckets; taxed per bucket it "
				        "is " + Money(sum) + ", not " + Money(Dec(row.tax)));
			}
		}
		if (!roz_) {
			for (int b = 0; b < KSEF_BUCKETS; b++) {
				auto &e = out_.expected_buckets[b];
				e.used = out_.buckets[b].used;
				if (e.used) {
					e.taxable = Signed(Money(Dec(out_.buckets[b].taxable)), negate_);
					e.tax = BUCKET_NAMES[b].tax ? Signed(Money(Dec(out_.buckets[b].tax)), negate_) : "";
				}
			}
		}
		if (roz_) {
			Remaining();
		}
		for (int b = 0; b < KSEF_BUCKETS; b++) {
			auto &o = out_.buckets[b];
			if (!o.used) {
				continue;
			}
			o.taxable = Signed(Money(Dec(o.taxable)), negate_);
			o.tax = BUCKET_NAMES[b].tax ? Signed(Money(Dec(o.tax)), negate_) : "";
		}
		Take("totals.tax_inclusive");
		Take("totals.prepaid");
		auto p15 = Dec(v_.totals.tax_inclusive);
		if (roz_) {
			p15 = p15 - Dec(v_.totals.prepaid);
		}
		out_.p15 = Signed(Money(p15), negate_);
	}

	void Add(int b, const Decimal &taxable, const Decimal &tax) {
		auto &o = out_.buckets[b];
		o.used = true;
		o.taxable = (Dec(o.taxable) + taxable).ToString();
		o.tax = (Dec(o.tax) + tax).ToString();
	}

	//! ROZ: the buckets hold what is still to pay (decision 3): ksef.remaining, or the full value less ksef.advance.vat.
	void Remaining() {
		auto &k = v_.ksef;
		if (k.advance.invoices.empty()) {
			Problem("write.missing", "ksef.advance.invoices",
			        "a final invoice (ROZ) names the advance invoices it settles (FakturaZaliczkowa)");
		}
		const std::vector<KsefVatAmount> *list = nullptr;
		bool subtract = false;
		if (!k.remaining.empty()) {
			list = &k.remaining;
			for (int b = 0; b < KSEF_BUCKETS; b++) {
				out_.buckets[b] = KsefBucketOut();
			}
		} else if (!k.advance.vat.empty()) {
			list = &k.advance.vat;
			subtract = true;
		} else {
			Problem("write.missing", "ksef.advance.vat",
			        "a final invoice (ROZ) shows what is still to pay per VAT rate: give the VAT of the advance invoices "
			        "(ksef.advance.vat) or the remaining amounts (ksef.remaining)");
			return;
		}
		auto at = subtract ? std::string("ksef.advance.vat") : std::string("ksef.remaining");
		Decimal sum;
		for (size_t i = 0; i < list->size(); i++) {
			auto &e = (*list)[i];
			auto p = Idx(at, i);
			for (auto *f : {"category", "rate", "taxable", "tax"}) {
				Take(p + "." + f);
			}
			auto key = Key(e.category, e.rate);
			int b = share_.count(key) && share_[key].size() == 1 ? share_[key].begin()->first
			                                                      : Classify(e.category, e.rate, "", "", p);
			if (b < 0) {
				continue;
			}
			if (subtract) {
				Add(b, -Dec(e.taxable), -Dec(e.tax));
			} else {
				Add(b, Dec(e.taxable), Dec(e.tax));
			}
		}
		for (auto &o : out_.buckets) {
			if (o.used) {
				sum = sum + Dec(o.taxable) + Dec(o.tax);
			}
		}
		auto remainder = Dec(v_.totals.tax_inclusive) - Dec(v_.totals.prepaid);
		if (sum != remainder) {
			Problem("write.total", "totals.prepaid",
			        "a final invoice's buckets add up to " + Money(sum) + " still to pay, but total with VAT less prepaid is " +
			            Money(remainder));
		}
	}

	//! P_14_xW: the VAT in PLN of an invoice in another currency (decision 4).
	void TaxInPln() {
		if (v_.currency == "PLN" || v_.currency.empty()) {
			return;
		}
		Take("tax_currency");
		Take("totals.tax_in_tax_currency");
		Take("ksef.exchange_rate");
		std::vector<int> taxed;
		for (int b = 0; b < 4; b++) {
			if (out_.buckets[b].used && !Dec(out_.buckets[b].tax).IsZero()) {
				taxed.push_back(b);
			}
		}
		if (taxed.empty()) {
			return;
		}
		auto &k = v_.ksef;
		if (!k.vat_pln.empty()) {
			Decimal parts[4];
			bool seen[4] = {false, false, false, false};
			for (size_t i = 0; i < k.vat_pln.size(); i++) {
				auto &e = k.vat_pln[i];
				auto p = Idx("ksef.vat_pln", i);
				for (auto *f : {"category", "rate", "tax"}) {
					Take(p + "." + f);
				}
				auto key = Key(e.category, e.rate);
				int b = share_.count(key) && share_[key].size() == 1 ? share_[key].begin()->first
				                                                      : Classify(e.category, e.rate, "", "", p);
				if (b >= 0 && b < 4) {
					parts[b] = parts[b] + Dec(e.tax);
					seen[b] = true;
				}
			}
			for (int b = 0; b < 4; b++) {
				if (seen[b] && out_.buckets[b].used && std::find(taxed.begin(), taxed.end(), b) == taxed.end()) {
					out_.buckets[b].tax_pln = Signed(Money(parts[b]), negate_);
				}
			}
			for (int b : taxed) {
				if (!seen[b]) {
					Problem("write.missing", "ksef.vat_pln",
					        std::string("ksef.vat_pln has no entry for bucket ") + BUCKET_NAMES[b].taxable +
					            "; FA(3) needs its VAT in PLN (" + BUCKET_NAMES[b].tax_pln + ")");
				}
				out_.buckets[b].tax_pln = Signed(Money(parts[b]), negate_);
			}
			return;
		}
		if (k.exchange_rate.empty()) {
			Problem("write.missing", "ksef.exchange_rate",
			        "an invoice in " + v_.currency + " states its VAT in PLN as well (P_14_xW): give ksef.exchange_rate, or "
			        "the amounts in ksef.vat_pln");
			return;
		}
		auto rate = Dec(k.exchange_rate);
		Decimal tax_sum;
		std::vector<Decimal> exact;
		for (int b : taxed) {
			auto t = Dec(out_.buckets[b].tax).Abs(); // signs are applied: work on the magnitude
			exact.push_back(t * rate);
			tax_sum = tax_sum + t;
		}
		auto target = v_.totals.tax_in_tax_currency.empty() ? (tax_sum * rate).Round(2) : Dec(v_.totals.tax_in_tax_currency).Abs();
		// largest remainder: each part floored to the cent, the missing cents to the largest remainders
		std::vector<Decimal> floor(exact.size());
		Decimal floor_sum;
		Decimal cent;
		Decimal::Parse("0.01", cent);
		for (size_t i = 0; i < exact.size(); i++) {
			auto r = exact[i].Round(2);
			floor[i] = exact[i] < r ? r - cent : r;
			floor_sum = floor_sum + floor[i];
		}
		auto missing = target - floor_sum;
		std::vector<size_t> order(exact.size());
		for (size_t i = 0; i < order.size(); i++) {
			order[i] = i;
		}
		std::stable_sort(order.begin(), order.end(),
		                 [&](size_t a, size_t b) { return (exact[b] - floor[b]) < (exact[a] - floor[a]); });
		for (size_t i = 0; i < order.size() && cent < missing + cent && !missing.IsNegative() && !missing.IsZero(); i++) {
			floor[order[i]] = floor[order[i]] + cent;
			missing = missing - cent;
		}
		if (!missing.IsZero()) {
			Problem("write.total", "totals.tax_in_tax_currency",
			        "the VAT in PLN (" + Money(target) + ") does not split over the buckets at rate " + k.exchange_rate +
			            " (" + Money(floor_sum) + " when floored); check the rate or the amount");
		}
		for (size_t i = 0; i < taxed.size(); i++) {
			bool neg = Dec(out_.buckets[taxed[i]].tax).IsNegative();
			out_.buckets[taxed[i]].tax_pln = Signed(Money(floor[i]), neg);
		}
	}

	// ---- annotations (decision 6) -------------------------------------------------------------------------------
	//! One TWybor1_2 flag: a derived 1, else the row, else the option, else 2 with Info write.defaulted.
	std::string Flag(const char *path, const std::string &row, const std::string &option, bool derived, const std::string &fact,
	                 const char *element) {
		Take(path);
		if (derived) {
			if (row == "false") {
				Problem("write.value", path, std::string(path) + " is false, but " + fact + " makes it " + element + " 1");
			}
			return "1";
		}
		if (!row.empty()) {
			return row == "true" ? "1" : "2";
		}
		if (!option.empty()) {
			return option == "true" ? "1" : "2";
		}
		Defaulted(path, std::string(element) + " 2 (no)");
		return "2";
	}

	void Defaulted(const std::string &path, const std::string &written) {
		Problem("write.defaulted", path,
		        written + ": nothing in the row or the options says otherwise; check it for the invoice (this is not tax "
		                  "advice)",
		        Severity::Info);
	}

	void Annotations() {
		auto &a = v_.ksef.annotations;
		auto &adn = out_.adn;
		bool used[KSEF_BUCKETS];
		for (int b = 0; b < KSEF_BUCKETS; b++) {
			used[b] = out_.buckets[b].used;
		}
		adn.p16 = Flag("ksef.annotations.cash_accounting", a.cash_accounting, opt_.cash_accounting, false, "", "P_16");
		adn.p17 = Flag("ksef.annotations.self_billing", a.self_billing, opt_.self_billing, v_.type_code == "389",
		               "type_code 389 (self-billed)", "P_17");
		adn.p18 = Flag("ksef.annotations.reverse_charge", a.reverse_charge, "", used[B_NP2] || used[B_OO],
		               "a reverse-charge bucket (np II or oo)", "P_18");
		// split payment: annex-15 goods and services in an invoice whose gross exceeds 15 000 PLN
		bool annex15 = std::any_of(v_.lines.begin(), v_.lines.end(), [](const InvoiceLine &l) { return l.ksef.annex15 == "true"; });
		bool split = false;
		if (annex15 && kor_) {
			// on a correction the duty follows the corrected invoice, which this invoice's P_15 does not show (a question
			// for the tax adviser, ADR 0009 Risks): the row or the option says it
			if (a.split_payment.empty() && opt_.split_payment.empty()) {
				Problem("write.missing", "ksef.annotations.split_payment",
				        "a correction with annex-15 goods or services: whether split payment (P_18A) applies follows the "
				        "corrected invoice, which the correction's own amount does not show; set "
				        "ksef.annotations.split_payment or the option split_payment");
			}
		} else if (annex15) {
			auto gross = Dec(v_.totals.tax_inclusive).Abs();
			if (v_.currency != "PLN") {
				if (v_.ksef.exchange_rate.empty() && !Said("write.missing", "ksef.exchange_rate")) {
					Problem("write.missing", "ksef.exchange_rate",
					        "annex-15 goods or services oblige split payment above 15 000 PLN gross: an invoice in " +
					            v_.currency + " needs ksef.exchange_rate to tell");
				}
				gross = gross * Dec(v_.ksef.exchange_rate);
			}
			split = Decimal(15000) < gross;
		}
		adn.p18a = Flag("ksef.annotations.split_payment", a.split_payment, opt_.split_payment, split,
		                "annex-15 goods over 15 000 PLN gross", "P_18A");
		// Zwolnienie
		Take("ksef.annotations.exemption_basis_act");
		Take("ksef.annotations.exemption_basis_directive");
		Take("ksef.annotations.exemption_basis_other");
		if (used[B_ZW]) {
			adn.p19 = true;
			std::string reason;
			for (auto &b : v_.vat_breakdown) {
				if (b.category == "E" && !b.exemption_reason.empty() && reason.empty()) {
					reason = b.exemption_reason;
				}
			}
			if (!a.exemption_basis_act.empty()) {
				adn.p19a = a.exemption_basis_act;
			} else if (!a.exemption_basis_directive.empty()) {
				adn.p19b = a.exemption_basis_directive;
			} else if (!a.exemption_basis_other.empty()) {
				adn.p19c = a.exemption_basis_other;
			} else if (!reason.empty()) {
				adn.p19a = reason;
			} else {
				Problem("write.missing", "ksef.annotations.exemption_basis_act",
				        "exempt lines (zw) need the legal basis of the exemption (P_19A the Polish act, P_19B the directive, "
				        "P_19C another basis), or vat_breakdown[].exemption_reason");
			}
			for (auto *s : {&adn.p19a, &adn.p19b, &adn.p19c}) {
				if (Utf8Length(*s) > 256) {
					Problem("write.value", "ksef.annotations.exemption_basis_act", "an exemption basis holds 256 characters");
				}
			}
		} else {
			if (!a.exemption_basis_act.empty() || !a.exemption_basis_directive.empty() || !a.exemption_basis_other.empty()) {
				Problem("write.value", "ksef.annotations.exemption_basis_act",
				        "an exemption basis is given, but no line is exempt (E); it is not written", Severity::Warning);
			}
			Defaulted("ksef.annotations.exemption_basis_act", "Zwolnienie/P_19N 1 (no exemption)");
		}
		// NoweSrodkiTransportu: the details have no column; "true" is not carried
		Take("ksef.annotations.new_transport");
		if (a.new_transport == "true") {
			out_.carried.erase("ksef.annotations.new_transport");
		} else if (a.new_transport.empty()) {
			Defaulted("ksef.annotations.new_transport", "NoweSrodkiTransportu/P_22N 1 (no new means of transport)");
		}
		adn.p23 = Flag("ksef.annotations.triangular", a.triangular, opt_.triangular, false, "", "P_23");
		// PMarzy
		Take("ksef.annotations.margin_scheme");
		if (used[B_MARGIN]) {
			std::string kind = a.margin_scheme;
			if (kind.empty()) {
				for (auto &b : v_.vat_breakdown) {
					kind = b.exemption_code == "VATEX-EU-D"   ? "travel"
					       : b.exemption_code == "VATEX-EU-F" ? "second_hand"
					       : b.exemption_code == "VATEX-EU-I" ? "art"
					       : b.exemption_code == "VATEX-EU-J" ? "antiques"
					                                          : kind;
				}
			}
			adn.pmarzy = kind == "travel" ? "2" : kind == "second_hand" ? "3_1" : kind == "art" ? "3_2" : kind == "antiques" ? "3_3" : "";
			if (adn.pmarzy.empty()) {
				Problem("write.code", "ksef.annotations.margin_scheme",
				        "the margin scheme is travel, second_hand, art or antiques (VATEX-EU-D, -F, -I, -J)");
			}
		} else {
			if (!a.margin_scheme.empty()) {
				Problem("write.value", "ksef.annotations.margin_scheme",
				        "a margin scheme is given, but no line is in it (E with VATEX-EU-D/F/I/J); it is not written",
				        Severity::Warning);
			}
			Defaulted("ksef.annotations.margin_scheme", "PMarzy/P_PMarzyN 1 (no margin scheme)");
		}
		// Podmiot2 JST and GV: the row, then no
		auto jst_gv = [&](const std::string &row, const char *path, const char *element) {
			Take(path);
			if (!row.empty()) {
				return std::string(row == "true" ? "1" : "2");
			}
			Defaulted(path, std::string(element) + " 2 (no)");
			return std::string("2");
		};
		out_.p2.jst = jst_gv(v_.ksef.buyer_jst, "ksef.buyer_jst", "Podmiot2/JST");
		out_.p2.gv = jst_gv(v_.ksef.buyer_vat_group, "ksef.buyer_vat_group", "Podmiot2/GV");
	}

	// ---- corrections and advances (decision 3) -------------------------------------------------------------------
	void Correction() {
		auto &k = v_.ksef;
		auto &c = k.correction;
		Take("ksef.correction.reason");
		Take("ksef.correction.type");
		Take("ksef.correction.period");
		if (kor_) {
			out_.przyczyna = Text("ksef.correction.reason", c.reason, 256, "PrzyczynaKorekty");
			out_.typ_korekty = c.type;
			if (!c.type.empty() && c.type != "1" && c.type != "2" && c.type != "3") {
				Problem("write.code", "ksef.correction.type",
				        "TypKorekty is 1 (as of the corrected invoice), 2 (as of the correction) or 3 (another date)");
			}
			out_.okres_korygowanej = Text("ksef.correction.period", c.period, 256, "OkresFaKorygowanej");
			if (v_.preceding_invoices.empty()) {
				Problem("write.missing", "preceding_invoices",
				        "a correction (KOR) names the invoice it corrects (DaneFaKorygowanej): give preceding_invoices with "
				        "number and issue_date");
			}
			for (size_t i = 0; i < v_.preceding_invoices.size(); i++) {
				auto &p = v_.preceding_invoices[i];
				auto at = Idx("preceding_invoices", i);
				Text(at + ".number", p.number, 256, "NrFaKorygowanej");
				Take(at + ".issue_date");
				Take(at + ".ksef_number");
				if (p.issue_date.empty()) {
					Problem("write.missing", at + ".issue_date", "FA(3) needs the date of the corrected invoice");
				}
				Date(at + ".issue_date", p.issue_date, "2006-01-01", "DataWystFaKorygowanej");
				if (!p.ksef_number.empty() && !KsefNumberShape(p.ksef_number)) {
					Problem("write.value", at + ".ksef_number",
					        "'" + BoundedSnippet(p.ksef_number) + "' is not a KSeF number (NIP-YYYYMMDD-XXXXXX-XXXXXX-XX)");
				}
				out_.corrected.push_back(p);
			}
		} else if (!c.reason.empty() || !c.type.empty() || !c.period.empty()) {
			for (auto *f : {"reason", "type", "period"}) {
				out_.carried.erase(std::string("ksef.correction.") + f);
			}
		}
		if (zal_) {
			out_.kurs_z = Num("ksef.exchange_rate", k.exchange_rate, 6, 0, "KursWalutyZ");
			for (size_t i = 0; i < k.advance.partial.size(); i++) {
				auto at = Idx("ksef.advance.partial", i);
				Take(at + ".date");
				auto z = k.advance.partial[i];
				Date(at + ".date", z.date, "2006-01-01", "P_6Z");
				z.amount = Signed(Num(at + ".amount", z.amount, 2, 2, "P_15Z"), negate_);
				z.exchange_rate = Num(at + ".exchange_rate", z.exchange_rate, 6, 0, "KursWalutyZW");
				out_.partial_advance.push_back(z);
			}
			if (out_.partial_advance.size() > 31) {
				Problem("write.value", "ksef.advance.partial", "FA(3) holds 31 partial advances (ZaliczkaCzesciowa)");
			}
		}
		for (size_t i = 0; i < k.advance.invoices.size(); i++) {
			auto at = Idx("ksef.advance.invoices", i);
			auto &r = k.advance.invoices[i];
			Take(at + ".ksef_number");
			if (r.ksef_number.empty()) { // FakturaZaliczkowa has the KSeF number or, without one, the number
				Take(at + ".number");
			}
			if (!r.ksef_number.empty() && !KsefNumberShape(r.ksef_number)) {
				Problem("write.value", at + ".ksef_number",
				        "'" + BoundedSnippet(r.ksef_number) + "' is not a KSeF number (NIP-YYYYMMDD-XXXXXX-XXXXXX-XX)");
			}
			if (r.ksef_number.empty() && r.number.empty()) {
				Problem("write.missing", at + ".number", "an advance invoice needs its KSeF number or its number");
			}
			out_.advance_invoices.push_back(r);
		}
	}

	// ---- settlement and payment ---------------------------------------------------------------------------------
	void Settlement() {
		auto &k = v_.ksef.settlement;
		Take("totals.payable");
		auto entries = [&](const std::vector<KsefAmountReason> &list, const char *at, std::vector<KsefAmountReason> &into) {
			for (size_t i = 0; i < list.size(); i++) {
				auto p = Idx(at, i);
				Take(p + ".amount");
				into.push_back({Signed(list[i].amount, negate_), Text(p + ".reason", list[i].reason, 256, "Powod")});
				if (list[i].reason.empty()) {
					Problem("write.missing", p + ".reason", "a charge or deduction in Rozliczenie needs its reason (Powod)");
				}
			}
		};
		entries(k.charges, "ksef.settlement.charges", out_.obciazenia);
		auto prepaid = Dec(v_.totals.prepaid);
		if (!roz_ && !prepaid.IsZero()) {
			out_.odliczenia.push_back({Signed(Money(prepaid), negate_), "Zap\xC5\x82" "acono wcze\xC5\x9Bniej (BT-113)"});
		}
		entries(k.deductions, "ksef.settlement.deductions", out_.odliczenia);
		if (out_.obciazenia.size() > 100 || out_.odliczenia.size() > 100) {
			Problem("write.value", "ksef.settlement", "FA(3) holds 100 charges and 100 deductions in Rozliczenie");
		}
		if (out_.obciazenia.empty() && out_.odliczenia.empty()) {
			return;
		}
		out_.rozliczenie = true;
		auto sum = [](const std::vector<KsefAmountReason> &list) {
			Decimal s;
			for (auto &e : list) {
				s = s + Dec(e.amount);
			}
			return Money(s);
		};
		if (!out_.obciazenia.empty()) {
			out_.suma_obciazen = sum(out_.obciazenia);
		}
		if (!out_.odliczenia.empty()) {
			out_.suma_odliczen = sum(out_.odliczenia);
		}
		auto payable = Dec(Signed(v_.totals.payable, negate_));
		if (payable.IsNegative()) {
			out_.do_rozliczenia = Money(-payable);
		} else {
			out_.do_zaplaty = Money(payable);
		}
	}

	//! FormaPlatnosci from UNCL 4461 (decision 8).
	KsefMeansOut Means(const std::string &code, const std::string &text) {
		static const std::pair<const char *, const char *> TABLE[] = {
		    {"10", "1"}, {"48", "2"}, {"54", "2"}, {"55", "2"}, {"20", "4"}, {"30", "6"}, {"31", "6"}, {"42", "6"}, {"58", "6"}, {"68", "7"}};
		KsefMeansOut m;
		for (auto &t : TABLE) {
			if (code == t.first) {
				m.forma = t.second;
				return m;
			}
		}
		if (code.empty() && (text == "Bon" || text == "Kredyt")) {
			m.forma = text == "Bon" ? "3" : "5";
			return m;
		}
		m.opis = code.empty() ? text : text.empty() ? code : code + " " + text;
		return m;
	}

	KsefAccountOut Account(const PaymentAccount &a, const std::string &at) {
		KsefAccountOut o;
		Take(at + ".iban");
		Take(at + ".account_number");
		Take(at + ".bic");
		o.nr_rb = a.iban.empty() ? a.account_number : a.iban;
		if (o.nr_rb.size() < 10 || o.nr_rb.size() > 34) {
			Problem("write.value", at + (a.iban.empty() ? ".account_number" : ".iban"),
			        "an FA(3) account number (NrRB) has 10 to 34 characters");
		}
		o.swift = a.bic;
		bool swift_ok = (a.bic.size() == 8 || a.bic.size() == 11) &&
		                a.bic.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") == std::string::npos &&
		                a.bic.substr(0, 6).find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ") == std::string::npos;
		if (!a.bic.empty() && !swift_ok) {
			Problem("write.value", at + ".bic", "'" + BoundedSnippet(a.bic) + "' is not a BIC (8 or 11 capital letters and digits)");
		}
		o.bank = Text(at + ".name", a.name, 256, "NazwaBanku");
		return o;
	}

	void Payment() {
		auto &p = v_.payment;
		auto &k = v_.ksef.payment;
		Take("ksef.payment.paid");
		Take("ksef.payment.paid_date");
		// paid with partial payments: paid in full in two or more parts (ZnacznikZaplatyCzesciowej 2), no Zaplacono
		const bool in_parts = k.paid == "true" && !k.partial.empty() && k.paid_date.empty();
		if (k.paid == "true" && !in_parts) {
			out_.zaplacono_date = k.paid_date;
			if (k.paid_date.empty()) {
				Problem("write.missing", "ksef.payment.paid_date", "a paid invoice (Zaplacono) needs the date of payment");
			}
			Date("ksef.payment.paid_date", k.paid_date, "2016-07-01", "DataZaplaty");
		}
		for (size_t i = 0; i < k.partial.size(); i++) {
			auto at = Idx("ksef.payment.partial", i);
			for (auto *f : {"date", "means"}) {
				Take(at + "." + f);
			}
			auto z = k.partial[i];
			z.amount = Num(at + ".amount", z.amount, 2, 2, "KwotaZaplatyCzesciowej");
			if (z.date.empty()) {
				Problem("write.missing", at + ".date", "a partial payment needs its date");
			}
			Date(at + ".date", z.date, "2016-07-01", "DataZaplatyCzesciowej");
			out_.excused.insert(at + ".means");
			auto code = Digits(z.means) && z.means.size() <= 3 ? z.means : std::string();
			out_.partial_payments.push_back({z.amount, z.date, Means(code, code.empty() ? z.means : std::string())});
		}
		if (!out_.zaplacono_date.empty() && !out_.partial_payments.empty()) {
			Problem("write.value", "ksef.payment.partial",
			        "FA(3) has either paid on a date (Zaplacono, DataZaplaty) or partial payments, not both; paid in full in "
			        "parts is ksef.payment.paid true with the parts and no paid_date");
		}
		if (!out_.partial_payments.empty()) {
			// ZnacznikZaplatyCzesciowej: 1 paid in part; 2 paid in full in two or more parts (the XSD's annotation)
			out_.partial_flag = in_parts ? "2" : "1";
			if (in_parts && out_.partial_payments.size() < 2) {
				Problem("write.value", "ksef.payment.partial",
				        "paid in full in one payment is Zaplacono with its date (ksef.payment.paid_date), not a partial "
				        "payment: FA(3) marks paid in full in parts (ZnacznikZaplatyCzesciowej 2) for two or more parts");
			}
		}
		Take("due_date");
		out_.termin = v_.due_date;
		Date("due_date", v_.due_date, "2016-07-01", "Termin");
		if (!p.terms.empty()) {
			// TerminOpis: "<count> <unit> <starting event>", as the reader puts it
			auto a = p.terms.find(' '), b = a == std::string::npos ? a : p.terms.find(' ', a + 1);
			if (b != std::string::npos && Digits(p.terms.substr(0, a)) && a <= 9 && b > a + 1 && b + 1 < p.terms.size() &&
			    p.terms.find(';') == std::string::npos && Utf8Length(p.terms.substr(a + 1, b - a - 1)) <= 50) {
				Take("payment.terms");
				out_.termin_ilosc = p.terms.substr(0, a);
				out_.termin_jednostka = p.terms.substr(a + 1, b - a - 1);
				out_.termin_zdarzenie = p.terms.substr(b + 1);
			}
			if (out_.termin_ilosc.empty()) {
				// free text: a document note with a marker that reads back as payment.terms, after the model's own
				// document notes
				auto text = Text("payment.terms", p.terms, 256, "DodatkowyOpis/Wartosc (payment.terms as a note)");
				auto pos = std::find_if(out_.notes.begin(), out_.notes.end(), [](const KsefNoteOut &n) { return !n.nr.empty(); });
				out_.notes.insert(pos, {"", "erpl-edi:v1:BT-20", text});
			}
		}
		Take("payment.means_code");
		out_.means = Means(p.means_code, p.means_text);
		out_.excused.insert("payment.means_code"); // 58 is written 6 and reads back 30 (decision 8)
		Take("payment.means_text");
		out_.excused.insert("payment.means_text");
		if (!p.means_text.empty() && !out_.means.forma.empty() && out_.means.forma != "3" && out_.means.forma != "5") {
			Problem("write.not_carried", "payment.means_text",
			        "FormaPlatnosci " + out_.means.forma + " has no text; the means text '" + BoundedSnippet(p.means_text) +
			            "' is not written",
			        Severity::Info);
		}
		if (Utf8Length(out_.means.opis) > 256) {
			Problem("write.value", "payment.means_text", "an FA(3) payment description (OpisPlatnosci) holds 256 characters");
		}
		for (size_t i = 0; i < p.accounts.size(); i++) {
			out_.accounts.push_back(Account(p.accounts[i], Idx("payment.accounts", i)));
		}
		for (size_t i = 0; i < k.factor_accounts.size(); i++) {
			out_.factor_accounts.push_back(Account(k.factor_accounts[i], Idx("ksef.payment.factor_accounts", i)));
		}
		if (out_.accounts.size() > 100 || out_.factor_accounts.size() > 20) {
			Problem("write.value", "payment.accounts", "FA(3) holds 100 accounts and 20 factor accounts");
		}
		Take("ksef.payment.discount_terms");
		Take("ksef.payment.discount_amount");
		if (!k.discount_terms.empty() || !k.discount_amount.empty()) {
			if (k.discount_terms.empty() || k.discount_amount.empty()) {
				Problem("write.missing", k.discount_terms.empty() ? "ksef.payment.discount_terms" : "ksef.payment.discount_amount",
				        "a cash discount (Skonto) has both its terms and its amount");
			}
			out_.skonto_warunki = Text("ksef.payment.discount_terms", k.discount_terms, 256, "WarunkiSkonta");
			out_.skonto_wysokosc = Text("ksef.payment.discount_amount", k.discount_amount, 256, "WysokoscSkonta");
		}
		out_.link = Text("ksef.payment.link", k.link, 512, "LinkDoPlatnosci");
		out_.ipksef = Text("ksef.payment.ipksef", k.ipksef, 13, "IPKSeF");
	}

	void References() {
		if (!v_.despatch_advice_reference.empty()) {
			out_.wz.push_back(Text("despatch_advice_reference", v_.despatch_advice_reference, 256, "WZ"));
		}
		out_.umowa = Text("contract_reference", v_.contract_reference, 256, "NrUmowy");
		out_.zamowienie = Text("purchase_order_reference", v_.purchase_order_reference, 256, "NrZamowienia");
	}

	void Footer() {
		auto &info = v_.seller.legal_info;
		if (info.empty()) {
			return;
		}
		Take("seller.legal_info");
		size_t start = 0;
		while (start <= info.size() && out_.stopka.size() < 3) {
			auto end = out_.stopka.size() == 2 ? std::string::npos : info.find('\n', start);
			out_.stopka.push_back(info.substr(start, end == std::string::npos ? std::string::npos : end - start));
			if (end == std::string::npos) {
				break;
			}
			start = end + 1;
		}
		for (auto &s : out_.stopka) {
			if (Utf8Length(s) > 3500) {
				Problem("write.value", "seller.legal_info", "an FA(3) footer entry (StopkaFaktury) holds 3500 characters");
			}
		}
	}

	// ---- everything not carried (decision 1's table, edi_write_ksef.cpp) -------------------------------------------
	//! `path` cut after the part `pattern` names: "[]" in the pattern is "[n]" in the path, and a pattern naming a list
	//! takes its entry ("lines[2].allowances_charges[1]" for "lines[].allowances_charges").
	static std::string Instantiate(const std::string &path, const std::string &pattern) {
		size_t i = 0, j = 0;
		while (j < pattern.size() && i < path.size()) {
			if (pattern[j] == '[' && path[i] == '[') {
				i = path.find(']', i) + 1;
				j += 2;
			} else {
				i++;
				j++;
			}
		}
		if (i < path.size() && path[i] == '[') {
			i = path.find(']', i) + 1;
		}
		return path.substr(0, i);
	}

	void Sweep() {
		Invoice copy = v_;
		std::set<std::string> said;
		auto unplaced = [&](const std::string &path) {
			auto *rule = KsefDropRuleFor(KsefPattern(path));
			std::string pattern = rule ? rule->pattern : std::string();
			auto location = rule ? Instantiate(path, pattern) : path;
			if (!said.insert(location).second) {
				return;
			}
			if (rule && std::find(opt_.drop.begin(), opt_.drop.end(), pattern) != opt_.drop.end()) {
				Problem("write.dropped", location, location + " has no place in FA(3); left out as drop asks", Severity::Info);
				out_.dropped.push_back(location);
				return;
			}
			if (lossy_) {
				Problem("write.not_carried", location, location + " has no place in FA(3); it was left out (allow_lossy)",
				        Severity::Warning);
				out_.dropped.push_back(location);
				return;
			}
			Problem("write.not_carried", location,
			        location + " has a value that FA(3) has no place for; leave it NULL" +
			            (rule ? ", name it in drop ['" + pattern + "'] to leave it out," : std::string(",")) +
			            " or pass allow_lossy := true");
		};
		// a drop entry naming what is written (crew F2): it is not left out, so say so
		std::set<std::string> usage_said;
		auto written_but_dropped = [&](const std::string &path) {
			auto p = KsefPattern(path);
			for (auto &d : opt_.drop) {
				if (p.compare(0, d.size(), d) == 0 && (p.size() == d.size() || p[d.size()] == '.' || p[d.size()] == '[')) {
					auto location = Instantiate(path, d);
					if (usage_said.insert(location).second) {
						Problem("write.usage", location,
						        location + " is written to FA(3), so drop ['" + d +
						            "'] cannot leave it out; remove it from the row instead");
					}
				}
			}
		};
		std::set<std::string> routing_noted;
		VisitInvoiceStrings(copy, [&](const std::string &path, std::string &value) {
			if (value.empty()) {
				return;
			}
			if (out_.carried.count(path)) {
				written_but_dropped(path);
				return;
			}
			auto *rule = KsefRuleFor(KsefPattern(path));
			if (rule && rule->cls == KsefPathClass::Derived) {
				return;
			}
			auto routing = rule && rule->cls == KsefPathClass::Routing ? std::string(rule->pattern) : std::string();
			if (!routing.empty()) {
				if (routing_noted.insert(routing).second) {
					Problem("write.not_carried", routing,
					        routing + " is routing metadata of e-invoicing networks; KSeF does not have it, so it is not "
					                  "written",
					        Severity::Info);
				}
				return;
			}
			unplaced(path);
		});
		for (size_t i = 0; i < v_.attachments.size(); i++) {
			if (!v_.attachments[i].content.empty()) {
				unplaced(Idx("attachments", i) + ".content");
			}
		}
		if (v_.envelope.test) {
			if (routing_noted.insert("envelope").second) {
				Problem("write.not_carried", "envelope", "envelope is routing metadata; KSeF does not have it", Severity::Info);
			}
		}
	}
};

} // namespace

const KsefBucketNames &KsefBucket(int b) {
	return BUCKET_NAMES[b];
}

std::string KsefPattern(const std::string &path) {
	std::string out;
	for (size_t i = 0; i < path.size(); i++) {
		out += path[i];
		if (path[i] == '[') {
			auto close = path.find(']', i);
			if (close == std::string::npos) {
				break;
			}
			out += ']';
			i = close;
		}
	}
	return out;
}

int KsefLineBucket(const Invoice &inv, const InvoiceLine &line) {
	return BucketOf(inv, line.vat.category, line.vat.rate, line.ksef.oss, line.ksef.supply);
}

KsefProjection ProjectKsef(const Invoice &completed, const KsefOptions &options, bool allow_lossy,
                           std::vector<Diagnostic> &problems) {
	return Projector(completed, options, allow_lossy, problems).Run();
}

} // namespace edi
