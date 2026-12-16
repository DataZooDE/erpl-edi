// EDIFACT INVOIC and X12 810 -> the invoice model (ADR 0006, decision 8 and the mapping appendix). Values are found by
// segment group and qualifier, never by directory version. What is present and not used is reported once per tag and
// qualifier (map.not_carried); stated totals are never corrected (map.totals says when the lines disagree).
#include "edi_decimal.hpp"
#include "edi_groups.hpp"
#include "edi_map.hpp"
#include "edi_write_edi.hpp"

#include <algorithm>
#include <map>
#include <set>

namespace edi {

namespace {

bool PlausibleDate(std::string_view v);

//! X12 segments whose first element is a code. Elsewhere it is data (N2, N3: names and addresses), which must not
//! become part of a warning's key.
bool X12Qualified(std::string_view tag) {
	static const std::set<std::string, std::less<>> tags {"AMT", "CAD", "CTP", "CUR", "DTM", "FOB", "ITD", "LM",  "LQ",
	                                                      "MEA", "N1",  "N9",  "NTE", "PER", "PID", "PKG", "PWK", "REF",
	                                                      "SAC", "TXI"};
	return tags.count(tag) != 0;
}

//! Shared state of one message: warnings, the segments read, the decimal mark.
class EdiCtx {
public:
	EdiCtx(const EdiMessage &m, char mark, bool x12, std::vector<Diagnostic> &warnings)
	    : msg(m), mark_(mark), x12_(x12), warnings_(warnings) {
	}
	const EdiMessage &msg;

	EdiSegmentRef Use(size_t i) {
		used_.insert(i);
		return msg.Seg(i);
	}
	//! "DTM+137", or only the tag where the first value is not a code.
	std::string Key(size_t i) const {
		auto s = msg.Seg(i);
		std::string tag(s.tag()), q(s.Qualifier());
		return q.empty() || (x12_ && !X12Qualified(tag)) ? tag : tag + "+" + q;
	}
	//! Counted from 0, like edi_segments().segment_index, so that the two can be joined.
	std::string Location(size_t i) const {
		return "segment " + std::to_string(i) + " " + Key(i);
	}
	void Warn(size_t i, const std::string &message, const char *rule = "map.value", Severity severity = Severity::Warning,
	          DiagKind kind = DiagKind::Mapping) {
		Diagnostic d;
		d.kind = kind;
		d.severity = severity;
		d.rule = rule;
		d.location = Location(i);
		d.message = message;
		bool money = d.rule == "map.totals" || d.rule == "map.totals_unchecked";
		if (money) { // at most a few per invoice: never crowded out by the cap
			warnings_.push_back(std::move(d));
		} else {
			AddEdiDiagnostic(warnings_, std::move(d));
		}
	}
	//! A number as written in segment `i`; text that is not a number stays as written (the SQL layer reports it at its
	//! column). X12 numbers have no decimal comma. EDIFACT allows both marks in data (ISO 9735), but a mark other than
	//! the declared one can be a thousands separator ("1,234"), so reading it is said.
	std::string Number(size_t i, std::string_view text) {
		std::string out;
		if (text.empty() || (x12_ && text.find(',') != std::string_view::npos) || !EdiNumber(text, mark_, out)) {
			return std::string(text);
		}
		char other = mark_ == '.' ? ',' : '.';
		if (!x12_ && text.find(other) != std::string_view::npos) {
			Warn(i, "'" + std::string(text) + "' is read as " + out + ": its decimal mark is not the declared '" +
			            std::string(1, mark_) + "'; check that it is not a thousands separator");
		}
		return out;
	}
	//! A DTM the invoice has no column for can still hold an impossible date (staedi D93A: DTM+4:19999715). The
	//! reader says so, because it is the sender's mistake and nobody would look for it in raw.
	void ReportBadDates() {
		for (size_t i = 0; i < msg.SegmentCount(); i++) {
			auto s = msg.Seg(i);
			if (used_.count(i) || s.tag() != "DTM") {
				continue;
			}
			auto format = s.Get(0, 2), value = s.Get(0, 1);
			bool day_format = format == "102" || format == "203" || format == "204";
			if (day_format && !value.empty() && !PlausibleDate(value)) {
				used_.insert(i);
				Warn(i, "'" + std::string(value) + "' is not a date in format " + std::string(format) +
				            " (CCYYMMDD); the segment is in raw and in edi_segments()");
			}
		}
	}
	//! Every segment present and not read, as one warning per tag and qualifier.
	void ReportNotCarried() {
		static const std::set<std::string> structural {"UNH", "UNT", "UNS", "CNT", "ST", "SE", "CTT"};
		std::map<std::string, std::pair<size_t, size_t>> seen; // key -> (first index, count)
		for (size_t i = 0; i < msg.SegmentCount(); i++) {
			if (used_.count(i) || structural.count(std::string(msg.Seg(i).tag()))) {
				continue;
			}
			auto it = seen.emplace(Key(i), std::make_pair(i, size_t(0))).first;
			it->second.second++;
		}
		for (auto &k : seen) {
			auto n = k.second.second;
			Warn(k.second.first,
			     k.first + (n > 1 ? " (" + std::to_string(n) + "×)" : std::string()) +
			         " has no place in the invoice columns; it is in raw and in edi_segments()",
			     "map.not_carried");
		}
	}

private:
	char mark_;
	bool x12_;
	std::vector<Diagnostic> &warnings_;
	std::set<size_t> used_;
};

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

// ---- EDIFACT INVOIC ---------------------------------------------------------------------------------------------

//! MOA by qualifier. An amount counts as read only when a column takes it, so a code nobody reads is reported as not
//! carried; a second, different value for a code is map.repeated (the first is kept).
class Amounts {
public:
	explicit Amounts(EdiCtx &ctx) : ctx_(ctx) {
	}
	void Read(const EdiGroup &g) {
		for (auto *m : g.Children("MOA")) {
			Add(m->trigger());
		}
		for (auto i : g.Segments(ctx_.msg, "MOA")) {
			Add(i);
		}
	}
	//! The first present of `codes` (precedence order); the others stay unread.
	std::string First(std::initializer_list<const char *> codes) {
		for (auto c : codes) {
			auto it = by_code_.find(c);
			if (it != by_code_.end() && !it->second.first.empty()) {
				ctx_.Use(it->second.second);
				return it->second.first;
			}
		}
		return std::string();
	}

private:
	void Add(size_t i) {
		auto s = ctx_.msg.Seg(i);
		std::string code(s.Get(0, 0));
		auto value = ctx_.Number(i, s.Get(0, 1));
		auto it = by_code_.find(code);
		if (it == by_code_.end()) {
			by_code_.emplace(code, std::make_pair(value, i));
			return;
		}
		ctx_.Use(i); // read: either the same value again or reported here
		if (value != it->second.first) {
			ctx_.Warn(i, "MOA+" + code + REPEATED, "map.repeated");
		}
	}
	EdiCtx &ctx_;
	std::map<std::string, std::pair<std::string, size_t>> by_code_;
};

//! FII where the invoice says where to pay: RB (receiving bank) and BF (beneficiary's bank). Other qualifiers, such as
//! the payer's own bank, are not a payment target and stay unread (map.not_carried).
void ReadAccounts(const EdiGroup &g, EdiCtx &ctx, std::vector<PaymentAccount> &into) {
	for (auto f : g.Segments(ctx.msg, "FII")) {
		auto q = ctx.msg.Seg(f).Get(0);
		if (q != "RB" && q != "BF") {
			continue;
		}
		auto fs = ctx.Use(f);
		PaymentAccount a;
		std::string account(fs.Get(1, 0));
		(LooksLikeIban(account) ? a.iban : a.account_number) = account;
		a.name = std::string(fs.Get(1, 1));
		a.bic = std::string(fs.Get(2, 0));
		into.push_back(a);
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

void ReadTax(size_t i, std::string &category, std::string &rate, EdiCtx &ctx) {
	auto tax = ctx.Use(i);
	category = std::string(tax.Get(5));
	rate = ctx.Number(i, tax.Get(4, 3));
}

void ReadAllowance(const EdiGroup &alc, EdiCtx &ctx, AllowanceCharge &a) {
	auto s = ctx.Use(alc.trigger());
	a.is_charge = s.Get(0) == "C";
	a.reason_code = std::string(s.Has(4, 0) ? s.Get(4, 0) : s.Get(1, 1));
	a.reason = Join({s.Get(4, 3), s.Get(4, 4)});
	Amounts m(ctx);
	m.Read(alc);
	a.amount = m.First({"8", "23", "204", "131"});
	a.base_amount = m.First({"25"});
	for (auto *p : alc.Children("PCD")) {
		a.percent = ctx.Number(p->trigger(), ctx.Use(p->trigger()).Get(0, 1));
	}
	for (auto *t : alc.Children("TAX")) {
		ReadTax(t->trigger(), a.vat_category, a.vat_rate, ctx);
	}
}

//! Two PRI bases are the same when their quantities are equal as numbers (no quantity means 1) and their units agree
//! where both are given.
bool SameBasis(const std::string &q1, const std::string &u1, const std::string &q2, const std::string &u2) {
	Decimal a, b;
	if (!Decimal::Parse(q1.empty() ? std::string("1") : q1, a) || !Decimal::Parse(q2.empty() ? std::string("1") : q2, b)) {
		return q1 == q2 && (u1.empty() || u2.empty() || u1 == u2);
	}
	return a == b && (u1.empty() || u2.empty() || u1 == u2);
}

void ReadLine(const EdiGroup &lin, EdiCtx &ctx, InvoiceLine &l) {
	auto s = ctx.Use(lin.trigger());
	l.id = std::string(s.Get(0));
	std::string number(s.Get(2, 0)), type(s.Get(2, 1));
	if (!number.empty()) {
		if (type == "EN" || type == "SRV") {
			l.item.standard_id = {"0160", number}; // GTIN
		} else if (type == "IN" || type == "BP") {
			l.item.buyer_item_id = number;
		} else {
			l.item.seller_item_id = number;
		}
	}
	for (auto i : lin.Segments(ctx.msg, "PIA")) {
		auto p = ctx.Use(i);
		for (size_t e = 1; e < p.ElementCount(); e++) {
			auto code = p.Get(e, 1);
			std::string id(p.Get(e, 0));
			if (code == "SA") {
				l.item.seller_item_id = id;
			} else if (code == "BP" || code == "IN") {
				l.item.buyer_item_id = id;
			}
		}
	}
	for (auto i : lin.Segments(ctx.msg, "IMD")) {
		auto d = ctx.Use(i);
		auto text = Join({d.Get(2, 3), d.Get(2, 4)});
		if (l.item.name.empty()) {
			l.item.name = text;
		} else if (!text.empty()) {
			l.item.description = Join({l.item.description, text});
		}
	}
	for (auto i : lin.Segments(ctx.msg, "QTY")) {
		auto q = ctx.msg.Seg(i);
		if (q.Get(0, 0) == "47") { // invoiced quantity
			ctx.Use(i);
			Take(l.quantity, ctx.Number(i, q.Get(0, 1)), ctx, i, "the invoiced quantity");
			Take(l.unit, std::string(q.Get(0, 2)), ctx, i, "the quantity unit");
		}
	}
	// the net price is AAA, else INV; its base quantity comes from the same segment, never from another PRI
	const EdiGroup *aaa = nullptr, *inv = nullptr, *aab = nullptr;
	for (auto *p : lin.Children("PRI")) {
		auto q = ctx.msg.Seg(p->trigger()).Get(0, 0);
		auto &slot = q == "AAA" ? aaa : q == "INV" ? inv : q == "AAB" ? aab : aaa;
		if ((q == "AAA" || q == "INV" || q == "AAB") && slot == nullptr) {
			slot = p;
		}
	}
	const EdiGroup *net = aaa != nullptr ? aaa : inv;
	std::string net_base, net_unit;
	if (net != nullptr) {
		auto ps = ctx.Use(net->trigger());
		l.price.net = ctx.Number(net->trigger(), ps.Get(0, 1));
		net_base = ctx.Number(net->trigger(), ps.Get(0, 4));
		net_unit = std::string(ps.Get(0, 5));
		l.price.base_quantity = net_base;
		l.price.base_unit = net_unit;
	}
	if (aab != nullptr) { // EN 16931 has one base quantity for both prices: a gross price on another basis is not mixed in
		auto ps = ctx.Use(aab->trigger());
		auto base = ctx.Number(aab->trigger(), ps.Get(0, 4));
		auto unit = std::string(ps.Get(0, 5));
		if (net == nullptr || SameBasis(base, unit, net_base, net_unit)) {
			l.price.gross = ctx.Number(aab->trigger(), ps.Get(0, 1));
			if (net == nullptr) {
				l.price.base_quantity = base;
				l.price.base_unit = std::string(ps.Get(0, 5));
			}
		} else {
			auto per = [](const std::string &q, const std::string &u) {
				return (q.empty() ? std::string("1") : q) + (u.empty() ? std::string() : " " + u);
			};
			ctx.Warn(aab->trigger(), "PRI+AAB is per " + per(base, unit) + ", the net price per " +
			                             per(net_base, net_unit) +
			                             "; EN 16931 has one base quantity, so the gross price is left empty");
		}
	}
	Amounts m(ctx);
	m.Read(lin);
	l.net_amount = m.First({"203", "66"});
	for (auto *t : lin.Children("TAX")) {
		ReadTax(t->trigger(), l.vat.category, l.vat.rate, ctx);
	}
	for (auto *a : lin.Children("ALC")) {
		AllowanceCharge ac;
		ReadAllowance(*a, ctx, ac);
		l.allowances_charges.push_back(std::move(ac));
	}
	for (auto *r : lin.Children("RFF")) {
		auto rs = ctx.msg.Seg(r->trigger());
		if (rs.Get(0, 0) == "ON" || rs.Get(0, 0) == "CO") { // as in the header: both are the buyer's order
			ctx.Use(r->trigger());
			l.purchase_order_reference = std::string(rs.Get(0, 1));
			l.purchase_order_line_reference = std::string(rs.Get(0, 2));
		}
	}
	for (auto i : lin.Segments(ctx.msg, "FTX")) {
		auto f = ctx.Use(i);
		l.notes.push_back({std::string(f.Get(0)), Join({f.Get(3, 0), f.Get(3, 1), f.Get(3, 2), f.Get(3, 3), f.Get(3, 4)})});
	}
}

bool ParseAmount(const std::string &text, Decimal &d) {
	return !text.empty() && Decimal::Parse(text, d);
}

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

//! What CheckTotals compares, beyond the invoice's own columns: the tax when no total states it (the sum of the VAT
//! breakdown rows, or of X12 TXI*VA), and taxes other than VAT that the totals include (X12 TXI*ST).
struct TaxForCheck {
	Decimal vat, other;
	bool known = true;       // false: a tax amount is missing or not a number, so the tax relationships are not checked
	std::string why_unknown; // for map.totals_unchecked
};

//! The VAT the totals include: the stated total tax, else the sum of the breakdown rows (each must have an amount).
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

//! The stated totals against the lines and against each other. Three relationships, each checked on its own when its
//! operands are known: (1) the lines = the line total; (2) line total - allowances + charges + VAT + other taxes = the
//! total with tax; (3) total with tax - prepaid + rounding = the amount due. Stated values are never corrected. A check
//! that cannot be made says why (info map.totals_unchecked), so no warning means checked and fine.
void CheckTotals(const Invoice &v, EdiCtx &ctx, size_t at, const TaxForCheck &tax) {
	auto mismatch = [&](const std::string &what) {
		ctx.Warn(at, what + "; both are kept as written", "map.totals");
	};
	auto unchecked = [&](const std::string &why) {
		ctx.Warn(at, why, "map.totals_unchecked", Severity::Info);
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
	} else if (have_sum && line_net.ok && sum != line_net.value) {
		mismatch("the lines add up to " + sum.ToString(2) + ", the invoice states a line total of " +
		         line_net.value.ToString(2));
	}
	// (2); without a stated total with tax, the computed one stands in for (3)
	Decimal inclusive = inclusive_s.value;
	bool have_inclusive = inclusive_s.ok;
	if (inclusive_s.Invalid()) {
		unchecked(not_amount(inclusive_s, "total with tax", "it and the amount due are"));
	} else if (have_sum || line_net.ok) {
		Decimal base = line_net.ok ? line_net.value : sum, allowances = allowances_s.value, charges = charges_s.value;
		bool known = tax.known;
		std::string why = tax.why_unknown;
		if (allowances_s.Invalid() || charges_s.Invalid()) {
			auto &bad = allowances_s.Invalid() ? allowances_s : charges_s;
			known = false;
			why = not_amount(bad, allowances_s.Invalid() ? "allowance total" : "charge total", "the total with tax is");
		}
		for (auto &a : v.allowances_charges) {
			Decimal d;
			if (!known || (a.is_charge ? charges_s.present : allowances_s.present)) {
				continue;
			}
			if (!ParseAmount(a.amount, d)) {
				known = false;
				why = "a document " + std::string(a.is_charge ? "charge" : "allowance") +
				      " has no amount, so the total with tax is not checked";
				break;
			}
			(a.is_charge ? charges : allowances) = (a.is_charge ? charges : allowances) + d;
		}
		Decimal expected = base - allowances + charges + tax.vat + tax.other;
		if (!known) {
			if (inclusive_s.ok || payable.present) {
				unchecked(why);
			}
		} else if (!inclusive_s.ok) {
			inclusive = expected;
			have_inclusive = true;
		} else if (inclusive != expected) {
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
	Decimal expected = inclusive - prepaid.value + rounding.value;
	if (payable.value != expected) {
		mismatch(std::string(inclusive_s.ok ? "the total with tax " : "the lines with allowances, charges and tax, ") +
		         inclusive.ToString(2) + ", less prepaid and plus rounding give " + expected.ToString(2) +
		         " to pay, the invoice states " + payable.value.ToString(2));
	}
}

void FillEnvelope(const EdiInterchange &ic, Invoice &v) {
	auto &e = ic.envelope;
	v.envelope.sender = {e.sender_qualifier, e.sender};
	v.envelope.receiver = {e.receiver_qualifier, e.receiver};
	v.envelope.control_reference = e.control_reference;
	v.envelope.prepared_at = e.prepared_date.empty() ? std::string()
	                                                 : e.prepared_date + (e.prepared_time.empty() ? "" : " " + e.prepared_time);
	v.envelope.test = e.test;
}

} // namespace

Invoice MapEdifactInvoic(const EdiInterchange &ic, const EdiMessage &m, std::vector<Diagnostic> &warnings) {
	EdiCtx ctx(m, ic.separators.decimal_mark, false, warnings);
	Invoice v;
	FillEnvelope(ic, v);
	auto tree = BuildGroups(m, InvoicGroups());

	for (auto i : tree.Segments(m, "BGM")) {
		auto s = ctx.Use(i);
		Take(v.type_code, std::string(s.Get(0, 0)), ctx, i, "the document type");
		Take(v.number, std::string(s.Get(1, 0)), ctx, i, "the invoice number");
	}
	std::string issue_3;
	for (auto i : tree.Segments(m, "DTM")) {
		auto s = m.Seg(i);
		auto q = s.Get(0, 0);
		auto date = EdiDate(s.Get(0, 1), s.Get(0, 2));
		if (q == "137") {
			ctx.Use(i);
			Take(v.issue_date, date, ctx, i, "the invoice date");
		} else if (q == "3") {
			ctx.Use(i);
			Take(issue_3, date, ctx, i, "the invoice date (DTM+3)");
		} else if (q == "35") {
			ctx.Use(i);
			Take(v.delivery.date, date, ctx, i, "the delivery date");
		} else if (q == "13") {
			ctx.Use(i);
			Take(v.due_date, date, ctx, i, "the due date");
		} else if (q == "131") {
			ctx.Use(i);
			Take(v.tax_point_date, date, ctx, i, "the tax point date");
		} else if (q == "263" && s.Get(0, 2) == "718") {
			ctx.Use(i);
			std::string range(s.Get(0, 1));
			if (range.size() == 17 && range[8] == '-') {
				v.period_start = EdiDate(range.substr(0, 8), "102");
				v.period_end = EdiDate(range.substr(9), "102");
			} else {
				v.period_start = range;
			}
		}
	}
	if (v.issue_date.empty()) {
		v.issue_date = issue_3; // DTM+3 (invoice date) where there is no 137 (document date)
	}
	for (auto i : tree.Segments(m, "PAI")) {
		Take(v.payment.means_code, std::string(ctx.Use(i).Get(0, 2)), ctx, i, "the payment means");
	}
	for (auto i : tree.Segments(m, "FTX")) {
		auto f = ctx.Use(i);
		auto text = Join({f.Get(3, 0), f.Get(3, 1), f.Get(3, 2), f.Get(3, 3), f.Get(3, 4)});
		if (f.Get(0) == "AAB") { // terms of payments: free text has no place in PAT before D01B (4277 is a code list)
			v.payment.terms = Join({v.payment.terms, text});
			continue;
		}
		v.notes.push_back({std::string(f.Get(0)), text});
	}
	for (auto *r : tree.Children("RFF")) {
		auto s = m.Seg(r->trigger());
		auto q = s.Get(0, 0);
		std::string value(s.Get(0, 1));
		if (q == "ON" || q == "CO") { // order number (buyer's), customer order number: both BT-13
			ctx.Use(r->trigger());
			Take(v.purchase_order_reference, value, ctx, r->trigger(), "the order reference");
		} else if (q == "VN") {
			ctx.Use(r->trigger());
			Take(v.sales_order_reference, value, ctx, r->trigger(), "the sales order reference");
		} else if (q == "CT") {
			ctx.Use(r->trigger());
			Take(v.contract_reference, value, ctx, r->trigger(), "the contract reference");
		} else if (q == "AAK") {
			ctx.Use(r->trigger());
			Take(v.despatch_advice_reference, value, ctx, r->trigger(), "the despatch advice reference");
		} else if (q == "IV" || q == "OI") {
			ctx.Use(r->trigger());
			PrecedingInvoice p {value, ""};
			for (auto d : r->Segments(m, "DTM")) {
				p.issue_date = EdiDate(ctx.Use(d).Get(0, 1), m.Seg(d).Get(0, 2));
			}
			v.preceding_invoices.push_back(p);
		}
	}

	// parties: the first per role; SU before SE for the seller, BY before IV for the buyer, DP before ST for delivery
	static const std::set<std::string> roles {"SU", "SE", "BY", "IV", "DP", "ST", "PE"};
	std::map<std::string, Party> party;
	std::vector<PaymentAccount> party_accounts;
	for (auto *n : tree.Children("NAD")) {
		std::string role(m.Seg(n->trigger()).Get(0));
		if (roles.count(role) && party.count(role)) {
			ctx.Use(n->trigger());
			ctx.Warn(n->trigger(), "NAD+" + role + " occurs more than once; the first party is kept, the others are in raw",
			         "map.repeated");
			continue;
		}
		Party p;
		ReadParty(*n, ctx, p);
		if (!roles.count(role)) {
			v.other_parties.push_back({role, p});
			continue;
		}
		if (role == "SU" || role == "SE" || role == "PE") { // where the invoice says to pay; never the buyer's bank
			ReadAccounts(*n, ctx, party_accounts);
		}
		party[role] = std::move(p);
	}
	// one of two roles is the column; the other, if also present, stays visible in other_parties
	auto pick = [&](const char *first, const char *second, Party &into) {
		auto a = party.find(first), b = party.find(second);
		if (a != party.end()) {
			into = a->second;
			if (b != party.end()) {
				v.other_parties.push_back({second, b->second});
			}
		} else if (b != party.end()) {
			into = b->second;
		}
	};
	pick("SU", "SE", v.seller);
	pick("BY", "IV", v.buyer);
	pick("DP", "ST", v.delivery.party);
	if (party.count("PE")) {
		v.payee = party["PE"];
	}

	for (auto *c : tree.Children("CUX")) {
		Take(v.currency, std::string(ctx.Use(c->trigger()).Get(0, 1)), ctx, c->trigger(), "the currency");
	}
	for (auto *p : tree.Children("PAT")) {
		auto s = ctx.Use(p->trigger());
		auto text = Join({s.Get(1, 3), s.Get(1, 4)});
		if (!text.empty()) {
			v.payment.terms = Join({v.payment.terms, text});
		}
		for (auto d : p->Segments(m, "DTM")) {
			if (m.Seg(d).Get(0, 0) == "13") {
				Take(v.due_date, EdiDate(ctx.Use(d).Get(0, 1), m.Seg(d).Get(0, 2)), ctx, d, "the due date");
			}
		}
		ReadAccounts(*p, ctx, v.payment.accounts);
	}
	for (auto &a : party_accounts) {
		v.payment.accounts.push_back(a);
	}
	for (auto *a : tree.Children("ALC")) {
		AllowanceCharge ac;
		ReadAllowance(*a, ctx, ac);
		v.allowances_charges.push_back(std::move(ac));
	}
	for (auto *lin : tree.Children("LIN")) {
		InvoiceLine l;
		ReadLine(*lin, ctx, l);
		v.lines.push_back(std::move(l));
	}

	// summary: after UNS
	size_t summary_at = m.SegmentCount() > 0 ? m.SegmentCount() - 1 : 0;
	for (auto *uns : tree.Children("UNS")) {
		ctx.Use(uns->trigger());
		summary_at = uns->trigger();
		Amounts moa(ctx);
		moa.Read(*uns);
		v.totals.line_net = moa.First({"79", "66"});
		v.totals.tax_exclusive = moa.First({"125", "389"});
		v.totals.tax = moa.First({"124", "176"});
		v.totals.tax_inclusive = moa.First({"77", "128", "39", "86"});
		v.totals.payable = moa.First({"9"});
		v.totals.allowances = moa.First({"260"});
		v.totals.charges = moa.First({"259"});
		v.totals.prepaid = moa.First({"113"});
		v.totals.rounding = moa.First({"165"});
		if (v.totals.payable.empty() && v.totals.prepaid.empty() && v.totals.rounding.empty()) {
			v.totals.payable = v.totals.tax_inclusive; // nothing paid ahead: the total with tax is due
		}
		for (auto *t : uns->Children("TAX")) {
			VatBreakdown b;
			ReadTax(t->trigger(), b.category, b.rate, ctx);
			Amounts tm(ctx);
			tm.Read(*t);
			b.tax = tm.First({"124", "176"});
			b.taxable = tm.First({"125", "79"});
			v.vat_breakdown.push_back(std::move(b));
		}
		// an ALC after UNS repeats a header ALC as a total (same kind, reason and amount) or stands on its own
		size_t header_alcs = v.allowances_charges.size();
		for (auto *a : uns->Children("ALC")) {
			AllowanceCharge ac;
			ReadAllowance(*a, ctx, ac);
			bool repeats = std::any_of(v.allowances_charges.begin(), v.allowances_charges.begin() + header_alcs,
			                           [&](const AllowanceCharge &h) {
				                           return h.is_charge == ac.is_charge && h.reason_code == ac.reason_code &&
				                                  h.amount == ac.amount;
			                           });
			if (repeats) {
				ctx.Warn(a->trigger(),
				         "ALC after UNS repeats a header ALC (same kind, reason and amount): counted once",
				         "map.repeated", Severity::Info);
			} else {
				v.allowances_charges.push_back(std::move(ac));
			}
		}
	}
	CheckTotals(v, ctx, summary_at, StatedOrSummedTax(v));
	ctx.ReportBadDates();
	ctx.ReportNotCarried();
	return v;
}

// ---- X12 810 -------------------------------------------------------------------------------------------------------

namespace {

std::string X12Date(std::string_view v) {
	return v.size() == 8 && Digits(v) ? EdiDate(v, "102") : std::string(v);
}

//! An N2 amount (digits with two implied decimals, X12 type N2). Anything else is left empty with map.value: reading
//! "12.34" as 12.34 would be a guess, and as 0.1234 wrong.
std::string N2(EdiCtx &ctx, size_t i, std::string_view text) {
	std::string out;
	if (text.empty() || ImpliedDecimal(text, 2, out)) {
		return out;
	}
	ctx.Warn(i, "'" + std::string(text) + "' is not an N2 amount (digits, two implied decimals); the amount is left empty");
	return std::string();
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

//! SAC01 A (allowance) or C (charge); N (no allowance or charge, information only) stays unread: map.not_carried.
bool IsAllowanceOrCharge(const EdiMessage &m, size_t i) {
	auto code = m.Seg(i).Get(0);
	return code == "A" || code == "C";
}

AllowanceCharge ReadSac(size_t i, EdiCtx &ctx) {
	auto s = ctx.Use(i);
	AllowanceCharge a;
	a.is_charge = s.Get(0) == "C";
	a.reason_code = s.Get(1) == "ZZZZ" ? std::string() : std::string(s.Get(1)); // ZZZZ: mutually defined, no code
	a.amount = N2(ctx, i, s.Get(4)); // SAC05
	a.percent = ctx.Number(i, s.Get(6));
	a.reason = std::string(s.Get(14));
	return a;
}

//! TXI amounts: VAT into `vat` (one breakdown row each), any other tax into `other` with map.other_tax. A missing or
//! unreadable amount is never a tax of 0: an unknown VAT leaves the tax total empty, and either one leaves the totals
//! with tax unchecked.
struct X12Taxes {
	Decimal vat, other;
	bool any_vat = false, vat_complete = true, other_complete = true;
	void Read(size_t i, EdiCtx &ctx, std::vector<VatBreakdown> *rows, std::string *line_rate) {
		auto s = ctx.Use(i);
		auto amount = ctx.Number(i, s.Get(1));
		const bool is_vat = s.Get(0) == "VA";
		Decimal d;
		bool known = ParseAmount(amount, d);
		if (!known) {
			(is_vat ? vat_complete : other_complete) = false;
			ctx.Warn(i, amount.empty() ? std::string("TXI02 is empty; ") + (is_vat ? "the tax total is left empty"
			                                                                       : "the totals are not checked")
			                           : "TXI02 '" + amount + "' is not an amount; " +
			                                 (is_vat ? "the tax total is left empty" : "the totals are not checked"));
		}
		if (is_vat) {
			any_vat = true;
			vat = known ? vat + d : vat;
			if (rows != nullptr) {
				VatBreakdown b;
				b.tax = known ? amount : std::string();
				b.rate = ctx.Number(i, s.Get(2));
				rows->push_back(b);
			}
			if (line_rate != nullptr) {
				*line_rate = ctx.Number(i, s.Get(2));
			}
		} else {
			other = known ? other + d : other;
			ctx.Warn(i, "TXI+" + std::string(s.Get(0)) + OTHER_TAX, "map.other_tax");
		}
	}
	TaxForCheck ForCheck() const {
		TaxForCheck t;
		t.vat = vat;
		t.other = other;
		t.known = vat_complete && other_complete;
		if (!t.known) {
			t.why_unknown = "a TXI has no readable amount, so the total with tax is not checked";
		}
		return t;
	}
};

//! IT104 per IT105 price basis: PE (each) or none is per unit, HP per hundred, TP per thousand. Another basis is not
//! guessed: false, and the line has no amount.
bool UnitPriceFactor(std::string_view basis, Decimal &factor) {
	const char *f = basis.empty() || basis == "PE" ? "1" : basis == "HP" ? "0.01" : basis == "TP" ? "0.001" : nullptr;
	return f != nullptr && Decimal::Parse(f, factor);
}

} // namespace

Invoice MapX12Invoice(const EdiInterchange &ic, const EdiMessage &m, std::vector<Diagnostic> &warnings) {
	EdiCtx ctx(m, '.', true, warnings);
	Invoice v;
	FillEnvelope(ic, v);
	v.type_code = "380";
	auto tree = BuildGroups(m, X12InvoiceGroups());
	for (auto i : tree.Segments(m, "BIG")) {
		auto s = ctx.Use(i);
		Take(v.issue_date, X12Date(s.Get(0)), ctx, i, "the invoice date");
		Take(v.number, std::string(s.Get(1)), ctx, i, "the invoice number");
		Take(v.purchase_order_reference, std::string(s.Get(3)), ctx, i, "the order reference");
		if (s.Get(6) == "CR") {
			v.type_code = "381"; // BIG07 transaction type: credit memo
		}
	}
	for (auto i : tree.Segments(m, "CUR")) {
		Take(v.currency, std::string(ctx.Use(i).Get(1)), ctx, i, "the currency");
	}
	if (v.currency.empty()) {
		v.currency = "USD";
		ctx.Warn(0, "no CUR segment: the amounts are taken as USD, the X12 default", "map.assumed", Severity::Info);
	}
	for (auto i : tree.Segments(m, "REF")) {
		auto r = m.Seg(i);
		auto q = r.Get(0);
		if (q == "PO") {
			ctx.Use(i);
			Take(v.purchase_order_reference, std::string(r.Get(1)), ctx, i, "the order reference");
		} else if (q == "VN") {
			ctx.Use(i);
			Take(v.sales_order_reference, std::string(r.Get(1)), ctx, i, "the sales order reference");
		} else if (q == "CT") {
			ctx.Use(i);
			Take(v.contract_reference, std::string(r.Get(1)), ctx, i, "the contract reference");
		}
	}
	// parties: the first per role. Seller SE > SU > remit-to (RI/RE), which is the payee when a seller is named;
	// buyer BY > SO (sold to) > BT (bill to). SF (ship from) is a warehouse, not the seller.
	static const std::set<std::string> roles {"SE", "SU", "RI", "RE", "BY", "SO", "BT", "ST"};
	std::map<std::string, Party> party;
	for (auto *n : tree.Children("N1")) {
		std::string role(m.Seg(n->trigger()).Get(0));
		if (roles.count(role) && party.count(role)) {
			ctx.Use(n->trigger());
			ctx.Warn(n->trigger(), "N1*" + role + " occurs more than once; the first party is kept, the others are in raw",
			         "map.repeated");
			continue;
		}
		Party p;
		ReadX12Party(*n, ctx, p);
		if (roles.count(role)) {
			party[role] = std::move(p);
		} else {
			v.other_parties.push_back({role, p});
		}
	}
	auto first_of = [&](std::initializer_list<const char *> order, Party &into) -> std::string {
		std::string chosen;
		for (auto r : order) {
			auto it = party.find(r);
			if (it == party.end()) {
				continue;
			}
			if (chosen.empty()) {
				into = it->second;
				chosen = r;
			} else {
				v.other_parties.push_back({r, it->second});
			}
		}
		return chosen;
	};
	auto seller_role = first_of({"SE", "SU"}, v.seller);
	Party remit;
	auto remit_role = first_of({"RI", "RE"}, remit);
	if (seller_role.empty()) {
		v.seller = remit;
	} else if (!remit_role.empty()) {
		v.payee = remit; // remit-to differs from the seller
	}
	first_of({"BY", "SO", "BT"}, v.buyer);
	first_of({"ST"}, v.delivery.party);

	for (auto i : tree.Segments(m, "ITD")) {
		auto s = ctx.Use(i);
		if (s.Has(5)) {
			Take(v.due_date, X12Date(s.Get(5)), ctx, i, "the due date"); // ITD06 net due date
		}
		v.payment.terms = Join({v.payment.terms, s.Get(11)}); // ITD12 description
	}
	for (auto i : tree.Segments(m, "DTM")) {
		auto s = m.Seg(i);
		if (s.Get(0) == "011") { // shipped
			ctx.Use(i);
			Take(v.delivery.date, X12Date(s.Get(1)), ctx, i, "the delivery date");
		}
	}
	for (auto i : tree.Segments(m, "NTE")) {
		auto s = ctx.Use(i);
		v.notes.push_back({std::string(s.Get(0)), std::string(s.Get(1))});
	}
	X12Taxes line_taxes;
	for (auto *it : tree.Children("IT1")) {
		auto at = it->trigger();
		auto s = ctx.Use(at);
		InvoiceLine l;
		l.id = std::string(s.Get(0));
		l.quantity = ctx.Number(at, s.Get(1));
		std::string x12_unit(s.Get(2));
		l.unit = Rec20ForX12Unit(x12_unit); // the unit column is UN/ECE Rec 20, as for every other format (ADR 0006)
		if (l.unit.empty() && !x12_unit.empty()) {
			ctx.Warn(at, "X12 unit '" + x12_unit + "' has no UN/ECE Rec 20 code in the closed unit map; the unit is "
			             "left empty (raw has it)", "map.code");
		}
		l.price.net = ctx.Number(at, s.Get(3)); // IT104 is R: written with its decimal point
		for (size_t e = 5; e + 1 < s.ElementCount() + 1; e += 2) {
			auto q = s.Get(e);
			std::string id(s.Get(e + 1));
			if (id.empty()) {
				continue;
			}
			if (q == "VP" || q == "VN" || q == "SK") {
				l.item.seller_item_id = id;
			} else if (q == "BP" || q == "IN") {
				l.item.buyer_item_id = id;
			} else if (q == "UP" || q == "EN" || q == "UK" || q == "UA") { // GTIN-12/13/14, UPC case code
				l.item.standard_id = {"0160", id};
			}
		}
		for (auto *pid : it->Children("PID")) {
			auto ps = ctx.Use(pid->trigger());
			auto text = std::string(ps.Get(4));
			if (l.item.name.empty()) {
				l.item.name = text;
			} else {
				l.item.description = Join({l.item.description, text});
			}
		}
		for (auto *sac : it->Children("SAC")) {
			if (IsAllowanceOrCharge(m, sac->trigger())) {
				l.allowances_charges.push_back(ReadSac(sac->trigger(), ctx));
			}
		}
		for (auto i : it->Segments(m, "TXI")) {
			line_taxes.Read(i, ctx, nullptr, &l.vat.rate);
		}
		// an 810 line has no amount of its own: quantity × unit price (per IT105) ± line SAC, to the cent
		Decimal q, p, factor, amount;
		bool known = Decimal::Parse(l.quantity, q) && Decimal::Parse(l.price.net, p);
		if (s.Get(4) == "HP" || s.Get(4) == "TP") { // the price is per 100 / 1000 units of IT103
			l.price.base_quantity = s.Get(4) == "HP" ? "100" : "1000";
			l.price.base_unit = l.unit;
		}
		if (known && !UnitPriceFactor(s.Get(4), factor)) {
			known = false;
			ctx.Warn(at, "IT105 price basis '" + std::string(s.Get(4)) +
			                 "' is not per unit, hundred or thousand; the line has no amount");
		}
		if (known) {
			amount = (q * p * factor).Round(2);
			for (auto &a : l.allowances_charges) {
				Decimal d;
				if (!ParseAmount(a.amount, d)) {
					known = false; // a percentage-only SAC: not computed here
					break;
				}
				amount = a.is_charge ? amount + d : amount - d;
			}
		}
		if (known) {
			l.net_amount = amount.ToString(2);
		}
		v.lines.push_back(std::move(l));
	}
	size_t summary_at = m.SegmentCount() > 0 ? m.SegmentCount() - 1 : 0;
	for (auto i : tree.Segments(m, "TDS")) {
		auto s = ctx.Use(i);
		summary_at = i;
		Take(v.totals.payable, N2(ctx, i, s.Get(0)), ctx, i, "the invoice total"); // TDS01
		v.totals.tax_inclusive = v.totals.payable;
	}
	for (auto i : tree.Segments(m, "SAC")) {
		if (IsAllowanceOrCharge(m, i)) {
			v.allowances_charges.push_back(ReadSac(i, ctx));
		}
	}
	X12Taxes taxes;
	for (auto i : tree.Segments(m, "TXI")) {
		taxes.Read(i, ctx, &v.vat_breakdown, nullptr);
	}
	auto &used = taxes.any_vat || !tree.Segments(m, "TXI").empty() ? taxes : line_taxes; // summary wins over lines
	if (used.any_vat && used.vat_complete) {
		v.totals.tax = used.vat.ToString();
	}
	CheckTotals(v, ctx, summary_at, used.ForCheck());
	ctx.ReportNotCarried();
	return v;
}

} // namespace edi
