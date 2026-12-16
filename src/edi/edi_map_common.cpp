// Helpers shared by the EDIFACT and X12 mappers (ADR 0008, decision 11). See edi_map_common.hpp.
#include "edi_map_common.hpp"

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
	return std::string(value);
}

std::string X12Time(std::string_view v) {
	if ((v.size() == 4 || v.size() == 6) && Digits(v)) {
		return std::string(v.substr(0, 2)) + ":" + std::string(v.substr(2, 2)) +
		       (v.size() == 6 ? ":" + std::string(v.substr(4, 2)) : std::string());
	}
	return std::string(v);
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
