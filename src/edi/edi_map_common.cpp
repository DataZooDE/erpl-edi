// Helpers shared by the EDIFACT and X12 mappers (ADR 0008, decision 11). See edi_map_common.hpp.
#include "edi_map_common.hpp"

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

} // namespace edi
