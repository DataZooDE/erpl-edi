// Helpers shared by the EDIFACT and X12 mappers (ADR 0008, decision 11). See edi_map_common.hpp.
#include "edi_map_common.hpp"
#include "edi_tokenise.hpp"

#include <algorithm>

namespace edi {

bool X12Qualified(std::string_view tag) {
	static const std::set<std::string, std::less<>> tags {"AMT", "CAD", "CTP", "CUR", "DTM", "FOB", "ITD", "LM",  "LQ",
	                                                      "MEA", "N1",  "N9",  "NTE", "PER", "PID", "PKG", "PWK", "REF",
	                                                      "SAC", "TXI"};
	return tags.count(tag) != 0;
}

bool Digits(std::string_view s) {
	if (s.empty()) {
		return false;
	}
	for (char c : s) {
		if (c < '0' || c > '9') {
			return false;
		}
	}
	return true;
}

//! CCYYMMDD with a month and day that exist in some month (the SQL layer rejects 30 February).
bool PlausibleDate(std::string_view v) {
	if (v.size() < 8 || !Digits(v.substr(0, 8))) {
		return false;
	}
	int month = std::stoi(std::string(v.substr(4, 2))), day = std::stoi(std::string(v.substr(6, 2)));
	return month >= 1 && month <= 12 && day >= 1 && day <= 31;
}

//! EDIFACT 2379 date formats (ADR 0006, decision 8). Text that is not a valid date of its format stays as written; the
//! SQL layer turns it into NULL with map.value at the column.
std::string EdiDate(std::string_view value, std::string_view format) {
	std::string v(value);
	bool day_format = ((format == "102" || format.empty()) && v.size() == 8) ||
	                  ((format == "203" || format == "204") && v.size() >= 12 && Digits(v));
	if (day_format && PlausibleDate(v)) {
		return v.substr(0, 4) + "-" + v.substr(4, 2) + "-" + v.substr(6, 2);
	}
	if (format == "101" && v.size() == 6 && Digits(v)) {
		int yy = std::stoi(v.substr(0, 2));
		return std::string(yy < 70 ? "20" : "19") + v.substr(0, 2) + "-" + v.substr(2, 2) + "-" + v.substr(4, 2);
	}
	return v;
}

namespace {

//! The calendar arithmetic knows a year 0; a document date does not.
std::string CalendarDate(std::string_view digits) {
	auto iso = tok::IsoDate(digits);
	return iso.compare(0, 4, "0000") == 0 ? std::string() : iso;
}

} // namespace

std::string EdiStrictDate(std::string_view value, std::string_view format, bool composite) {
	if (!composite) {
		return value.size() == 8 || value.size() == 6 ? CalendarDate(value) : std::string();
	}
	struct Format {
		const char *code;
		size_t date, digits, zone; // length of the date, of all digits, and at most of the zone behind them
	};
	static const Format formats[] = {{"", 8, 8, 0},     {"101", 6, 6, 0},   {"102", 8, 8, 0}, {"203", 8, 12, 0},
	                                 {"204", 8, 14, 0}, {"303", 8, 12, 3}, {"304", 8, 14, 3}};
	for (auto &f : formats) {
		if (format != f.code) {
			continue;
		}
		size_t least = f.digits + (f.zone ? 1 : 0);
		if (value.size() < least || value.size() > f.digits + f.zone || !Digits(value.substr(0, f.digits))) {
			break;
		}
		return CalendarDate(value.substr(0, f.date));
	}
	return std::string();
}

std::string Join(std::initializer_list<std::string_view> parts) {
	std::string out;
	for (auto p : parts) {
		if (p.empty()) {
			continue;
		}
		if (!out.empty()) {
			out += ' ';
		}
		out += std::string(p);
	}
	return out;
}

//! Code list agency (3055) of a party id -> ISO 6523 ICD where there is one.
std::string PartyScheme(std::string_view agency) {
	if (agency == "9") {
		return "0088"; // GS1 GLN
	}
	if (agency == "16") {
		return "0060"; // D-U-N-S
	}
	return std::string(agency);
}

void Take(std::string &field, const std::string &value, EdiCtx &ctx, size_t seg, const char *name) {
	if (!TakeOnce(field, value)) {
		ctx.Warn(seg, std::string(name) + REPEATED, "map.repeated");
	}
}

void ReadParty(const EdiGroup &nad, EdiCtx &ctx, Party &p) {
	auto s = ctx.Use(nad.trigger());
	if (s.Has(1)) {
		p.ids.push_back({PartyScheme(s.Get(1, 2)), std::string(s.Get(1, 0))});
	}
	// C080 party name, else C058 name and address as free text
	p.name = Join({s.Get(3, 0), s.Get(3, 1), s.Get(3, 2), s.Get(3, 3), s.Get(3, 4)});
	if (p.name.empty()) {
		p.name = Join({s.Get(2, 0), s.Get(2, 1)});
	}
	for (size_t c = 0; c < 4; c++) {
		if (s.Has(4, c)) {
			p.address.lines.emplace_back(s.Get(4, c));
		}
	}
	p.address.city = std::string(s.Get(5));
	p.address.subdivision = std::string(s.Get(6));
	p.address.postcode = std::string(s.Get(7));
	p.address.country = std::string(s.Get(8));
	for (auto *r : nad.Children("RFF")) {
		auto rs = ctx.msg.Seg(r->trigger());
		auto q = rs.Get(0, 0);
		std::string v(rs.Get(0, 1));
		if (q == "VA") {
			ctx.Use(r->trigger());
			Take(p.vat_id, v, ctx, r->trigger(), "the VAT number");
		} else if (q == "FC") {
			ctx.Use(r->trigger());
			Take(p.tax_number, v, ctx, r->trigger(), "the tax number");
		} else if (q == "GN" || q == "XA") {
			ctx.Use(r->trigger());
			Take(p.legal_id.id, v, ctx, r->trigger(), "the registration number");
		}
	}
	for (auto *c : nad.Children("CTA")) {
		auto cs = ctx.Use(c->trigger());
		p.contact.name = Join({cs.Get(1, 1)});
		for (auto i : c->Segments(ctx.msg, "COM")) {
			auto com = ctx.Use(i);
			if (com.Get(0, 1) == "TE") {
				p.contact.phone = std::string(com.Get(0, 0));
			} else if (com.Get(0, 1) == "EM") {
				p.contact.email = std::string(com.Get(0, 0));
			}
		}
	}
}

std::string X12Date(std::string_view v) {
	return v.size() == 8 && Digits(v) ? EdiDate(v, "102") : std::string(v);
}

void ReadX12Party(const EdiGroup &n1, EdiCtx &ctx, Party &p) {
	auto s = ctx.Use(n1.trigger());
	p.name = std::string(s.Get(1));
	if (s.Has(3)) {
		auto q = s.Get(2);
		p.ids.push_back({q == "UL" ? "0088" : q == "1" || q == "9" ? "0060" : std::string(q), std::string(s.Get(3))});
	}
	for (auto i : n1.Segments(ctx.msg, "N2")) {
		auto more = Join({ctx.Use(i).Get(0), ctx.msg.Seg(i).Get(1)});
		if (more != p.name) { // senders often repeat the N1 name
			p.name = Join({p.name, more});
		}
	}
	for (auto i : n1.Segments(ctx.msg, "N3")) {
		auto a = ctx.Use(i);
		for (size_t e = 0; e < 2; e++) {
			if (a.Has(e)) {
				p.address.lines.emplace_back(a.Get(e));
			}
		}
	}
	for (auto i : n1.Segments(ctx.msg, "N4")) {
		auto a = ctx.Use(i);
		p.address.city = std::string(a.Get(0));
		p.address.subdivision = std::string(a.Get(1));
		p.address.postcode = std::string(a.Get(2));
		p.address.country = std::string(a.Get(3));
	}
	for (auto i : n1.Segments(ctx.msg, "PER")) {
		auto c = ctx.Use(i);
		p.contact.name = std::string(c.Get(1));
		for (size_t e = 2; e + 1 < c.ElementCount() + 1; e += 2) {
			auto q = c.Get(e);
			if (q == "TE") {
				p.contact.phone = std::string(c.Get(e + 1));
			} else if (q == "EM") {
				p.contact.email = std::string(c.Get(e + 1));
			}
		}
	}
	for (auto i : n1.Segments(ctx.msg, "REF")) {
		auto r = ctx.msg.Seg(i);
		if (r.Get(0) == "VX" || r.Get(0) == "TJ") { // VAT / federal tax id
			ctx.Use(i);
			(r.Get(0) == "VX" ? p.vat_id : p.tax_number) = std::string(r.Get(1));
		}
	}
}

void FillEnvelope(const EdiInterchange &ic, Envelope &envelope) {
	auto &e = ic.envelope;
	envelope.sender = {e.sender_qualifier, e.sender};
	envelope.receiver = {e.receiver_qualifier, e.receiver};
	envelope.control_reference = e.control_reference;
	envelope.prepared_at = e.prepared_date.empty() ? std::string()
	                                                : e.prepared_date + (e.prepared_time.empty() ? "" : " " + e.prepared_time);
	envelope.test = e.test;
}

void FillEnvelope(const EdiInterchange &ic, Invoice &v) {
	FillEnvelope(ic, v.envelope);
}

std::string EdiTime(std::string_view value, std::string_view format) {
	if ((format == "203" || format == "204") && value.size() >= 12 && Digits(value)) {
		auto t = value.substr(8);
		return std::string(t.substr(0, 2)) + ":" + std::string(t.substr(2, 2)) +
		       (t.size() >= 6 ? ":" + std::string(t.substr(4, 2)) : std::string());
	}
	// a format without a time (102 and the other day formats) has no time; 203/204 text that is no time stays as
	// written, so the SQL layer reports it
	return (format == "203" || format == "204") ? std::string(value) : std::string();
}

std::string X12Time(std::string_view v) {
	if ((v.size() == 4 || v.size() == 6) && Digits(v)) {
		return std::string(v.substr(0, 2)) + ":" + std::string(v.substr(2, 2)) +
		       (v.size() == 6 ? ":" + std::string(v.substr(4, 2)) : std::string());
	}
	return std::string(v);
}

bool RoleParties::Take(std::initializer_list<const char *> codes, Party &into) {
	for (auto code : codes) {
		for (auto &f : found) {
			if (f.first == code && !f.second.empty()) {
				into = std::move(f.second);
				f.second = Party();
				f.first.clear();
				return true;
			}
		}
	}
	return false;
}

const Party *RoleParties::Peek(const char *code) const {
	for (auto &f : found) {
		if (f.first == code && !f.second.empty()) {
			return &f.second;
		}
	}
	return nullptr;
}

void RoleParties::Rest(std::vector<OtherParty> &other) {
	for (auto &f : found) {
		if (!f.first.empty() && !f.second.empty()) {
			other.push_back({f.first, std::move(f.second)});
		}
	}
	found.clear();
}

std::string EdiSpecificationId(const EdiMessage &m) {
	return m.type + (m.version.empty() ? "" : ":" + m.version) + (m.association.empty() ? "" : ":" + m.association);
}

Note EdiNote(const EdiSegmentRef &f) {
	return {std::string(f.Get(0)), Join({f.Get(3, 0), f.Get(3, 1), f.Get(3, 2), f.Get(3, 3), f.Get(3, 4)})};
}

void X12MappedUnit(EdiCtx &ctx, size_t at, const std::string &code, std::string &unit, std::string &source,
                   std::unordered_set<std::string> &warned) {
	source = code;
	if (code.empty()) {
		unit.clear();
		return;
	}
	unit = Rec20ForX12Unit(code);
	if (unit.empty()) {
		unit = code;
		if (warned.insert(code).second) {
			ctx.Warn(at, "X12 unit '" + code + "' is not in the closed UN/ECE Rec 20 map: it is kept as written, and "
			             "unit_source says so");
		}
	}
}

namespace ubl {
std::string Trim(const std::string &s) {
	size_t b = 0, e = s.size();
	auto ws = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
	while (b < e && ws(s[b])) {
		b++;
	}
	while (e > b && ws(s[e - 1])) {
		e--;
	}
	return s.substr(b, e - b);
}
std::string Txt(const XmlNode *n) {
	return n ? Trim(n->text) : std::string();
}
std::string Cbc(const XmlNode *p, const char *local) {
	return p ? Txt(p->child(ns::UBL_CBC, local)) : std::string();
}
const XmlNode *Cac(const XmlNode *p, const char *local) {
	return p ? p->child(ns::UBL_CAC, local) : nullptr;
}
std::vector<const XmlNode *> CacAll(const XmlNode *p, const char *local) {
	return p ? p->children_named(ns::UBL_CAC, local) : std::vector<const XmlNode *>();
}
std::string Attr(const XmlNode *n, const char *name) {
	if (n == nullptr) {
		return std::string();
	}
	auto *a = n->attr(name);
	return a ? Trim(*a) : std::string();
}
Address AddressOf(const XmlNode *a) {
	Address out;
	for (auto *n : {"StreetName", "AdditionalStreetName"}) {
		auto v = Cbc(a, n);
		if (!v.empty()) {
			out.lines.push_back(v);
		}
	}
	for (auto *l : CacAll(a, "AddressLine")) {
		auto v = Cbc(l, "Line");
		if (!v.empty()) {
			out.lines.push_back(v);
		}
	}
	out.city = Cbc(a, "CityName");
	out.postcode = Cbc(a, "PostalZone");
	out.subdivision = Cbc(a, "CountrySubentity");
	out.country = Cbc(Cac(a, "Country"), "IdentificationCode");
	return out;
}
Address AddressOfLocation(const XmlNode *location) {
	return AddressOf(Cac(location, "Address"));
}
Party PartyOf(const XmlNode *p) {
	Party out;
	if (p == nullptr) {
		return out;
	}
	out.name = Cbc(Cac(p, "PartyName"), "Name");
	for (auto *pi : CacAll(p, "PartyIdentification")) {
		auto *id = pi->child(ns::UBL_CBC, "ID");
		if (!Txt(id).empty()) {
			out.ids.push_back({Attr(id, "schemeID"), Txt(id)});
		}
	}
	auto *ep = p->child(ns::UBL_CBC, "EndpointID");
	out.electronic_address = {Attr(ep, "schemeID"), Txt(ep)};
	auto *le = Cac(p, "PartyLegalEntity");
	if (out.name.empty()) {
		out.name = Cbc(le, "RegistrationName");
	}
	auto *cid = le ? le->child(ns::UBL_CBC, "CompanyID") : nullptr;
	out.legal_id = {Attr(cid, "schemeID"), Txt(cid)};
	out.vat_id = Cbc(Cac(p, "PartyTaxScheme"), "CompanyID");
	out.address = AddressOf(Cac(p, "PostalAddress"));
	auto *c = Cac(p, "Contact");
	out.contact = {Cbc(c, "Name"), Cbc(c, "Telephone"), Cbc(c, "ElectronicMail")};
	return out;
}
Item ItemOf(const XmlNode *item) {
	Item out;
	out.name = Cbc(item, "Name");
	out.description = Cbc(item, "Description");
	out.seller_item_id = Cbc(Cac(item, "SellersItemIdentification"), "ID");
	out.buyer_item_id = Cbc(Cac(item, "BuyersItemIdentification"), "ID");
	auto *std_id = Cac(item, "StandardItemIdentification");
	auto *sid = std_id ? std_id->child(ns::UBL_CBC, "ID") : nullptr;
	out.standard_id = {Attr(sid, "schemeID"), Txt(sid)};
	return out;
}
} // namespace ubl

void ReadQuantityParts(EdiCtx &ctx, const std::vector<size_t> &parts, std::string &value, std::string *unit) {
	auto head = ctx.Use(parts[0]);
	value = ctx.Number(parts[0], head.Get(0, 1));
	if (unit) {
		*unit = std::string(head.Get(0, 2));
	}
	// a longer text is no quantity; adding to it again and again would cost quadratic time
	constexpr size_t kMaxDigits = 40;
	Decimal sum;
	for (auto i : parts) {
		auto q = ctx.msg.Seg(i);
		Decimal n;
		auto text = q.Get(0, 1);
		if (q.Get(0, 2) != head.Get(0, 2) || text.size() > kMaxDigits ||
		    !Decimal::Parse(i == parts[0] ? value : ctx.Number(i, text), n)) {
			return;
		}
		sum = sum + n;
	}
	if (parts.size() > 1) {
		for (auto i : parts) {
			ctx.Use(i);
		}
		value = sum.ToString();
	}
}

void ReadEdifactItem(const EdiGroup &lin, EdiCtx &ctx, Item &item) {
	auto s = ctx.Use(lin.trigger());
	std::string number(s.Get(2, 0)), type(s.Get(2, 1));
	if (!number.empty()) {
		if (type == "EN" || type == "SRV") {
			item.standard_id = {"0160", number};
		} else if (type == "IN" || type == "BP") {
			item.buyer_item_id = number;
		} else {
			item.seller_item_id = number;
		}
	}
	for (auto i : lin.Segments(ctx.msg, "PIA")) {
		auto p = ctx.Use(i);
		for (size_t e = 1; e < p.ElementCount(); e++) {
			auto code = p.Get(e, 1);
			std::string id(p.Get(e, 0));
			if (id.empty()) {
				continue;
			}
			if (code == "SA") {
				item.seller_item_id = id;
			} else if (code == "BP" || code == "IN") {
				item.buyer_item_id = id;
			} else if ((code == "EN" || code == "SRV") && item.standard_id.id.empty()) {
				item.standard_id = {"0160", id};
			}
		}
	}
	for (auto i : lin.Segments(ctx.msg, "IMD")) {
		auto d = ctx.Use(i);
		auto text = Join({d.Get(2, 3), d.Get(2, 4)});
		if (item.name.empty()) {
			item.name = text;
		} else if (!text.empty()) {
			item.description = Join({item.description, text});
		}
	}
}

void ReadX12ItemPairs(const EdiSegmentRef &s, size_t first, Item &item, std::string *customer_order, std::string *lot) {
	for (size_t e = first; e + 1 < s.ElementCount() + 1; e += 2) {
		auto q = s.Get(e);
		std::string id(s.Get(e + 1));
		if (id.empty()) {
			continue;
		}
		if (q == "VP" || q == "VN" || q == "SK") {
			item.seller_item_id = id;
		} else if (q == "MG" && item.seller_item_id.empty()) { // the manufacturer's part number, when no better one
			item.seller_item_id = id;
		} else if (q == "BP" || q == "IN") {
			item.buyer_item_id = id;
		} else if (q == "UP" || q == "EN" || q == "UK" || q == "UA") {
			item.standard_id = {"0160", id};
		} else if (q == "ON" && customer_order != nullptr) {
			*customer_order = id;
		} else if (q == "LT" && lot != nullptr) {
			*lot = id;
		}
	}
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

// ---- totals (see edi_map_common.hpp) ----------------------------------------------------------------------------

bool ParseAmount(const std::string &text, Decimal &d) {
	return !text.empty() && Decimal::Parse(text, d);
}

namespace {

//! A stated amount: absent, a number, or text that is not a number. The last is never read as 0: the relationships it
//! takes part in are not checked, with map.totals_unchecked naming it.
struct Stated {
	bool present = false, ok = false;
	Decimal value;
	std::string text;
	explicit Stated(const std::string &t) : present(!t.empty()), text(t) {
		ok = present && Decimal::Parse(t, value);
	}
	bool Invalid() const {
		return present && !ok;
	}
};

} // namespace

TaxForCheck StatedOrSummedTax(const Invoice &v) {
	TaxForCheck t;
	Stated stated(v.totals.tax);
	if (stated.ok) {
		t.vat = stated.value;
		return t;
	}
	if (stated.Invalid()) {
		t.known = false;
		t.why_unknown = "the total tax '" + stated.text + "' is not an amount, so the total with tax is not checked";
		return t;
	}
	for (auto &b : v.vat_breakdown) {
		Decimal d;
		if (!ParseAmount(b.tax, d)) {
			t.known = false;
			t.why_unknown = "a VAT breakdown row has no tax amount, so the total with tax is not checked";
			return t;
		}
		t.vat = t.vat + d;
	}
	return t;
}

void CheckTotals(const Invoice &v, const TaxForCheck &tax, const TotalsReport &report, TotalsOutcome *outcome,
                 TotalsSigns signs) {
	const bool magnitudes = signs == TotalsSigns::Magnitudes;
	auto sized = [&](const Decimal &d) { return magnitudes ? d.Abs() : d; };
	TotalsOutcome ignored;
	auto &out = outcome ? *outcome : ignored;
	out = TotalsOutcome();
	auto mismatch = [&](const std::string &what) {
		report(what + "; both are kept as written", "map.totals", Severity::Warning);
	};
	auto unchecked = [&](const std::string &why) {
		report(why, "map.totals_unchecked", Severity::Info);
	};
	auto not_amount = [](const Stated &s, const std::string &what, const std::string &skipped) {
		return "the " + what + " '" + s.text + "' is not an amount, so " + skipped + " not checked";
	};
	const Stated line_net(v.totals.line_net), inclusive_s(v.totals.tax_inclusive), allowances_s(v.totals.allowances),
	    charges_s(v.totals.charges), prepaid(v.totals.prepaid), rounding(v.totals.rounding), payable(v.totals.payable);
	// (1)
	Decimal sum;
	bool have_sum = !v.lines.empty();
	for (auto &l : v.lines) {
		Decimal d;
		if (!ParseAmount(l.net_amount, d)) {
			unchecked("line " + l.id + " has no amount, so the lines are not added up against the totals");
			have_sum = false;
			break;
		}
		sum = sum + d;
	}
	if (line_net.Invalid()) {
		unchecked(not_amount(line_net, "line total", "it is"));
	} else if (have_sum && line_net.ok && sum == line_net.value) {
		out.lines = Relation::Holds;
	} else if (have_sum && line_net.ok) {
		out.lines = Relation::Fails;
		mismatch("the lines add up to " + sum.ToString(2) + ", the invoice states a line total of " +
		         line_net.value.ToString(2));
	}
	// (2); without a stated total with tax, the computed one stands in for (3)
	Decimal inclusive = inclusive_s.value;
	bool have_inclusive = inclusive_s.ok;
	if (inclusive_s.Invalid()) {
		unchecked(not_amount(inclusive_s, "total with tax", "it and the amount due are"));
	} else if (have_sum || line_net.ok) {
		Decimal base = line_net.ok ? line_net.value : sum, allowances = sized(allowances_s.value),
		        charges = sized(charges_s.value);
		const bool reversed = magnitudes && base < Decimal(); // a document printed with negative amounts
		bool known = tax.known;
		std::string why = tax.why_unknown;
		if (allowances_s.Invalid() || charges_s.Invalid()) {
			auto &bad = allowances_s.Invalid() ? allowances_s : charges_s;
			known = false;
			why = not_amount(bad, allowances_s.Invalid() ? "allowance total" : "charge total", "the total with tax is");
		}
		for (auto &a : v.allowances_charges) {
			Decimal d;
			if (!known) {
				continue;
			}
			if (a.is_charge_unknown && !(charges_s.present && allowances_s.present)) { // LLM path: no sign
				known = false;
				why = "a document allowance or charge does not say which it is, so the total with tax is not checked";
				break;
			}
			if (a.is_charge ? charges_s.present : allowances_s.present) {
				continue;
			}
			if (!ParseAmount(a.amount, d)) {
				known = false;
				why = "a document " + std::string(a.is_charge ? "charge" : "allowance") +
				      " has no amount, so the total with tax is not checked";
				break;
			}
			(a.is_charge ? charges : allowances) = (a.is_charge ? charges : allowances) + sized(d);
		}
		Decimal expected = (reversed ? base + allowances - charges : base - allowances + charges) + tax.vat + tax.other;
		if (!known) {
			if (inclusive_s.ok || payable.present) {
				unchecked(why);
			}
		} else if (!inclusive_s.ok) {
			inclusive = expected;
			have_inclusive = true;
			out.with_tax_computed = true;
		} else if (inclusive == expected) {
			out.with_tax = Relation::Holds;
		} else {
			out.with_tax = Relation::Fails;
			mismatch("the line total " + base.ToString(2) + " with allowances, charges and tax gives " +
			         expected.ToString(2) + ", the invoice states " + inclusive.ToString(2) + " as total with tax");
		}
	}
	// (3)
	if (!have_inclusive || !payable.present) {
		return;
	}
	for (auto *s : {&payable, &prepaid, &rounding}) {
		if (s->Invalid()) {
			unchecked(not_amount(*s, s == &payable ? "amount due" : s == &prepaid ? "prepaid amount" : "rounding amount",
			                     "the amount due is"));
			return;
		}
	}
	Decimal paid = sized(prepaid.value);
	Decimal expected = (magnitudes && inclusive < Decimal() ? inclusive + paid : inclusive - paid) + rounding.value;
	out.payable = payable.value == expected ? Relation::Holds : Relation::Fails;
	if (payable.value != expected) {
		mismatch(std::string(inclusive_s.ok ? "the total with tax " : "the lines with allowances, charges and tax, ") +
		         inclusive.ToString(2) + ", less prepaid and plus rounding give " + expected.ToString(2) +
		         " to pay, the invoice states " + payable.value.ToString(2));
	}
}

bool SameTotals(const Invoice &a, const Invoice &b) {
	auto same = [](const std::string &x, const std::string &y) {
		Decimal p, q;
		return x == y || (ParseAmount(x, p) && ParseAmount(y, q) && p == q);
	};
	auto all = [](const auto &x, const auto &y, auto &&equal) {
		return std::equal(x.begin(), x.end(), y.begin(), y.end(), equal);
	};
	auto &s = a.totals, &t = b.totals;
	return same(s.line_net, t.line_net) && same(s.allowances, t.allowances) && same(s.charges, t.charges) &&
	       same(s.tax, t.tax) && same(s.tax_inclusive, t.tax_inclusive) && same(s.prepaid, t.prepaid) &&
	       same(s.rounding, t.rounding) && same(s.payable, t.payable) &&
	       all(a.lines, b.lines,
	           [&](const InvoiceLine &x, const InvoiceLine &y) { return same(x.net_amount, y.net_amount); }) &&
	       all(a.vat_breakdown, b.vat_breakdown,
	           [&](const VatBreakdown &x, const VatBreakdown &y) { return same(x.tax, y.tax); }) &&
	       all(a.allowances_charges, b.allowances_charges, [&](const AllowanceCharge &x, const AllowanceCharge &y) {
		       return x.is_charge == y.is_charge && x.is_charge_unknown == y.is_charge_unknown &&
		              same(x.amount, y.amount);
	       });
}

void CheckVatRows(const Invoice &v, const VatRowReport &report, std::vector<Relation> *outcome) {
	if (outcome) {
		outcome->assign(v.vat_breakdown.size(), Relation::NotChecked);
	}
	static Decimal hundred(100), tolerance = [] {
		Decimal d;
		Decimal::Parse("0.01", d);
		return d;
	}();
	for (size_t i = 0; i < v.vat_breakdown.size(); i++) {
		auto &row = v.vat_breakdown[i];
		if (row.taxable.empty() && row.rate.empty() && row.tax.empty()) {
			continue;
		}
		const std::string name = "VAT row " + std::to_string(i + 1);
		Decimal taxable, rate, tax;
		const char *missing = !ParseAmount(row.taxable, taxable) ? "taxable amount"
		                      : !ParseAmount(row.rate, rate)     ? "rate"
		                      : !ParseAmount(row.tax, tax)       ? "tax amount"
		                                                         : nullptr;
		if (missing) {
			report(i, name + " has no " + missing + ", so its tax is not checked", "map.totals_unchecked", Severity::Info);
			continue;
		}
		Decimal expected = Decimal::Divide(taxable * rate, hundred, 2);
		bool holds = !(tolerance < (tax - expected).Abs());
		if (outcome) {
			(*outcome)[i] = holds ? Relation::Holds : Relation::Fails;
		}
		if (!holds) {
			report(i,
			       name + ": " + taxable.ToString(2) + " at " + rate.ToString() + " % gives " + expected.ToString(2) +
			           " tax, the invoice states " + tax.ToString(2) + "; both are kept as written",
			       "map.totals", Severity::Warning);
		}
	}
}

} // namespace edi
