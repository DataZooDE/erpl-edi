// EDIFACT INVOIC and X12 810 -> the invoice model (ADR 0006, decision 8 and the mapping appendix). Values are found by
// segment group and qualifier, never by directory version. What is present and not used is reported once per tag and
// qualifier (map.not_carried); stated totals are never corrected (map.totals says when the lines disagree).
#include "edi_decimal.hpp"
#include "edi_groups.hpp"
#include "edi_map.hpp"

#include <map>
#include <set>

namespace edi {

namespace {

bool PlausibleDate(std::string_view v);

//! Shared state of one message: warnings, the segments read, the decimal mark.
class EdiCtx {
public:
	EdiCtx(const EdiMessage &m, char mark, std::vector<Diagnostic> &warnings) : msg(m), mark_(mark), warnings_(warnings) {
	}
	const EdiMessage &msg;

	EdiSegmentRef Use(size_t i) {
		used_.insert(i);
		return msg.Seg(i);
	}
	std::string Location(size_t i) const {
		auto s = msg.Seg(i);
		std::string q(s.Qualifier());
		return "segment " + std::to_string(i + 1) + " " + std::string(s.tag()) + (q.empty() ? "" : "+" + q);
	}
	void Warn(size_t i, const std::string &message, const char *rule = "map.value") {
		Diagnostic d;
		d.kind = DiagKind::Mapping;
		d.severity = Severity::Warning;
		d.rule = rule;
		d.location = Location(i);
		d.message = message;
		warnings_.push_back(std::move(d));
	}
	//! A number as written; text that is not a number stays as written (the SQL layer reports it at its column).
	std::string Number(std::string_view text) const {
		std::string out;
		return text.empty() ? std::string() : (EdiNumber(text, mark_, out) ? out : std::string(text));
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
			std::string tag(msg.Seg(i).tag());
			if (used_.count(i) || structural.count(tag)) {
				continue;
			}
			std::string key = tag + (msg.Seg(i).Qualifier().empty() ? "" : "+" + std::string(msg.Seg(i).Qualifier()));
			auto it = seen.find(key);
			if (it == seen.end()) {
				seen.emplace(key, std::make_pair(i, size_t(1)));
			} else {
				it->second.second++;
			}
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

struct Amounts { // MOA by qualifier, in the order found
	std::map<std::string, std::pair<std::string, size_t>> by_code;
	void Add(EdiCtx &ctx, size_t i) {
		auto s = ctx.Use(i);
		by_code.emplace(std::string(s.Get(0, 0)), std::make_pair(ctx.Number(s.Get(0, 1)), i));
	}
	//! The first present of `codes` (precedence order).
	std::string First(std::initializer_list<const char *> codes) const {
		for (auto c : codes) {
			auto it = by_code.find(c);
			if (it != by_code.end() && !it->second.first.empty()) {
				return it->second.first;
			}
		}
		return std::string();
	}
};

void ReadMoas(const EdiGroup &g, EdiCtx &ctx, Amounts &into) {
	for (auto *m : g.Children("MOA")) {
		into.Add(ctx, m->trigger());
	}
	for (auto i : g.Segments(ctx.msg, "MOA")) {
		into.Add(ctx, i);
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

void ReadTax(const EdiSegmentRef &tax, std::string &category, std::string &rate, EdiCtx &ctx) {
	category = std::string(tax.Get(5));
	rate = ctx.Number(tax.Get(4, 3));
}

void ReadAllowance(const EdiGroup &alc, EdiCtx &ctx, AllowanceCharge &a) {
	auto s = ctx.Use(alc.trigger());
	a.is_charge = s.Get(0) == "C";
	a.reason_code = std::string(s.Has(4, 0) ? s.Get(4, 0) : s.Get(1, 1));
	a.reason = Join({s.Get(4, 3), s.Get(4, 4)});
	Amounts m;
	ReadMoas(alc, ctx, m);
	a.amount = m.First({"8", "23", "204", "131"});
	a.base_amount = m.First({"25"});
	for (auto *p : alc.Children("PCD")) {
		a.percent = ctx.Number(ctx.Use(p->trigger()).Get(0, 1));
	}
	for (auto *t : alc.Children("TAX")) {
		ReadTax(ctx.Use(t->trigger()), a.vat_category, a.vat_rate, ctx);
	}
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
			l.quantity = ctx.Number(q.Get(0, 1));
			l.unit = std::string(q.Get(0, 2));
		}
	}
	std::string net_price, inv_price;
	for (auto *p : lin.Children("PRI")) {
		auto ps = ctx.Use(p->trigger());
		auto q = ps.Get(0, 0);
		auto value = ctx.Number(ps.Get(0, 1));
		if (q == "AAA") {
			net_price = value;
		} else if (q == "INV") {
			inv_price = value;
		} else if (q == "AAB") {
			l.price.gross = value;
		}
		if (ps.Has(0, 4)) {
			l.price.base_quantity = ctx.Number(ps.Get(0, 4));
			l.price.base_unit = std::string(ps.Get(0, 5));
		}
	}
	l.price.net = !net_price.empty() ? net_price : inv_price;
	Amounts m;
	ReadMoas(lin, ctx, m);
	l.net_amount = m.First({"203", "66"});
	for (auto *t : lin.Children("TAX")) {
		ReadTax(ctx.Use(t->trigger()), l.vat.category, l.vat.rate, ctx);
	}
	for (auto *a : lin.Children("ALC")) {
		AllowanceCharge ac;
		ReadAllowance(*a, ctx, ac);
		l.allowances_charges.push_back(std::move(ac));
	}
	for (auto *r : lin.Children("RFF")) {
		auto rs = ctx.msg.Seg(r->trigger());
		if (rs.Get(0, 0) == "ON") {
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

//! Lines plus allowances minus charges against the stated totals; the stated total is kept either way.
void CheckTotals(Invoice &v, EdiCtx &ctx, size_t at) {
	if (v.lines.empty()) {
		return;
	}
	Decimal sum;
	for (auto &l : v.lines) {
		Decimal d;
		if (!Decimal::Parse(l.net_amount, d)) {
			return;
		}
		sum = sum + d;
	}
	Decimal stated;
	if (Decimal::Parse(v.totals.line_net, stated)) {
		if (sum != stated) {
			ctx.Warn(at, "the lines add up to " + sum.ToString(2) + ", the invoice states a line total of " +
			                 stated.ToString(2) + "; both are kept as written", "map.totals");
		}
		return;
	}
	// no line total: lines + charges - allowances + tax against the payable amount, when all are known
	Decimal expected = sum;
	for (auto &a : v.allowances_charges) {
		Decimal d;
		if (!Decimal::Parse(a.amount, d)) {
			return;
		}
		expected = a.is_charge ? expected + d : expected - d;
	}
	Decimal tax, payable;
	if (!v.totals.tax.empty() && Decimal::Parse(v.totals.tax, tax)) {
		expected = expected + tax;
	}
	if (Decimal::Parse(v.totals.payable, payable) && payable != expected) {
		ctx.Warn(at, "the lines add up to " + sum.ToString(2) + " and with allowances, charges and tax to " +
		                 expected.ToString(2) + ", the invoice states " + payable.ToString(2) +
		                 " to pay; both are kept as written", "map.totals");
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
	EdiCtx ctx(m, ic.separators.decimal_mark, warnings);
	Invoice v;
	FillEnvelope(ic, v);
	auto tree = BuildGroups(m, InvoicGroups());

	for (auto i : tree.Segments(m, "BGM")) {
		auto s = ctx.Use(i);
		v.type_code = std::string(s.Get(0, 0));
		v.number = std::string(s.Get(1, 0));
	}
	std::string issue_3;
	for (auto i : tree.Segments(m, "DTM")) {
		auto s = m.Seg(i);
		auto q = s.Get(0, 0);
		auto date = EdiDate(s.Get(0, 1), s.Get(0, 2));
		if (q == "137") {
			ctx.Use(i);
			v.issue_date = date;
		} else if (q == "3") {
			ctx.Use(i);
			issue_3 = date;
		} else if (q == "35") {
			ctx.Use(i);
			v.delivery.date = date;
		} else if (q == "13") {
			ctx.Use(i);
			v.due_date = date;
		} else if (q == "131") {
			ctx.Use(i);
			v.tax_point_date = date;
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
		v.payment.means_code = std::string(ctx.Use(i).Get(0, 2));
	}
	for (auto i : tree.Segments(m, "FTX")) {
		auto f = ctx.Use(i);
		v.notes.push_back({std::string(f.Get(0)), Join({f.Get(3, 0), f.Get(3, 1), f.Get(3, 2), f.Get(3, 3), f.Get(3, 4)})});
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

	// parties: SU before SE for the seller, BY before IV for the buyer
	Party su, se, by, iv;
	for (auto *n : tree.Children("NAD")) {
		auto role = m.Seg(n->trigger()).Get(0);
		Party p;
		ReadParty(*n, ctx, p);
		if (role == "SU") {
			su = p;
		} else if (role == "SE") {
			se = p;
		} else if (role == "BY") {
			by = p;
		} else if (role == "IV") {
			iv = p;
		} else if (role == "DP" || role == "ST") {
			v.delivery.party = p;
		} else if (role == "PE") {
			v.payee = p;
		} else {
			v.other_parties.push_back({std::string(role), p});
		}
	}
	v.seller = !su.empty() ? su : se;
	if (!su.empty() && !se.empty()) {
		v.other_parties.push_back({"SE", se});
	}
	v.buyer = !by.empty() ? by : iv;
	if (!by.empty() && !iv.empty()) {
		v.other_parties.push_back({"IV", iv});
	}

	for (auto *c : tree.Children("CUX")) {
		v.currency = std::string(ctx.Use(c->trigger()).Get(0, 1));
	}
	for (auto *p : tree.Children("PAT")) {
		auto s = ctx.Use(p->trigger());
		auto text = Join({s.Get(1, 3), s.Get(1, 4)});
		if (!text.empty()) {
			v.payment.terms = Join({v.payment.terms, text});
		}
		for (auto d : p->Segments(m, "DTM")) {
			if (m.Seg(d).Get(0, 0) == "13") {
				v.due_date = EdiDate(ctx.Use(d).Get(0, 1), m.Seg(d).Get(0, 2));
			}
		}
		for (auto f : p->Segments(m, "FII")) {
			auto fs = ctx.Use(f);
			PaymentAccount a;
			std::string account(fs.Get(1, 0));
			(LooksLikeIban(account) ? a.iban : a.account_number) = account;
			a.name = std::string(fs.Get(1, 1));
			a.bic = std::string(fs.Get(2, 0));
			v.payment.accounts.push_back(a);
		}
	}
	for (auto *n : tree.Children("NAD")) { // FII under the seller's or payee's NAD (SG2)
		for (auto f : n->Segments(m, "FII")) {
			auto fs = ctx.Use(f);
			PaymentAccount a;
			std::string account(fs.Get(1, 0));
			(LooksLikeIban(account) ? a.iban : a.account_number) = account;
			a.name = std::string(fs.Get(1, 1));
			a.bic = std::string(fs.Get(2, 0));
			v.payment.accounts.push_back(a);
		}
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
		Amounts moa;
		ReadMoas(*uns, ctx, moa);
		v.totals.line_net = moa.First({"79", "66"});
		v.totals.tax_exclusive = moa.First({"125", "389"});
		v.totals.tax = moa.First({"124", "176"});
		v.totals.tax_inclusive = moa.First({"77", "128", "39", "86"});
		v.totals.payable = moa.First({"9"});
		if (v.totals.payable.empty()) {
			v.totals.payable = v.totals.tax_inclusive;
		}
		v.totals.allowances = moa.First({"260"});
		v.totals.charges = moa.First({"259"});
		v.totals.prepaid = moa.First({"113"});
		v.totals.rounding = moa.First({"165"});
		for (auto *t : uns->Children("TAX")) {
			VatBreakdown b;
			ReadTax(ctx.Use(t->trigger()), b.category, b.rate, ctx);
			Amounts tm;
			ReadMoas(*t, ctx, tm);
			b.tax = tm.First({"124", "176"});
			b.taxable = tm.First({"125", "79"});
			v.vat_breakdown.push_back(std::move(b));
		}
		for (auto *a : uns->Children("ALC")) {
			AllowanceCharge ac;
			ReadAllowance(*a, ctx, ac);
			v.allowances_charges.push_back(std::move(ac));
		}
		// MOA codes read but not placed in a column (EANCOM 64, 131, ...) are reported like unread segments
		for (auto &k : moa.by_code) {
			static const std::set<std::string> placed {"79", "66", "125", "389", "124", "176", "77", "128",
			                                            "39", "86", "9", "260", "259", "113", "165"};
			if (!placed.count(k.first)) {
				ctx.Warn(k.second.second, "MOA+" + k.first + " has no place in the invoice columns; it is in raw and in "
				                          "edi_segments()", "map.not_carried");
			}
		}
	}
	CheckTotals(v, ctx, summary_at);
	ctx.ReportBadDates();
	ctx.ReportNotCarried();
	return v;
}

// ---- X12 810 -------------------------------------------------------------------------------------------------------

namespace {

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
		p.name = Join({p.name, ctx.Use(i).Get(0), ctx.msg.Seg(i).Get(1)});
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

AllowanceCharge ReadSac(EdiSegmentRef s, EdiCtx &ctx) {
	AllowanceCharge a;
	a.is_charge = s.Get(0) == "C";
	a.reason_code = std::string(s.Get(1));
	std::string amount;
	a.amount = ImpliedDecimal(s.Get(4), 2, amount) ? amount : std::string(s.Get(4)); // SAC05 is N2
	a.percent = ctx.Number(s.Get(6));
	a.reason = std::string(s.Get(14));
	return a;
}

} // namespace

Invoice MapX12Invoice(const EdiInterchange &ic, const EdiMessage &m, std::vector<Diagnostic> &warnings) {
	EdiCtx ctx(m, '.', warnings);
	Invoice v;
	FillEnvelope(ic, v);
	v.type_code = "380";
	auto tree = BuildGroups(m, X12InvoiceGroups());
	for (auto i : tree.Segments(m, "BIG")) {
		auto s = ctx.Use(i);
		v.issue_date = X12Date(s.Get(0));
		v.number = std::string(s.Get(1));
		v.purchase_order_reference = std::string(s.Get(3));
		if (s.Get(6) == "CR") {
			v.type_code = "381"; // BIG07 transaction type: credit memo
		}
	}
	for (auto i : tree.Segments(m, "CUR")) {
		v.currency = std::string(ctx.Use(i).Get(1));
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
	Party se, ri, by, bt;
	for (auto *n : tree.Children("N1")) {
		auto role = m.Seg(n->trigger()).Get(0);
		Party p;
		ReadX12Party(*n, ctx, p);
		if (role == "SE" || role == "SU" || role == "SF") {
			se = p;
		} else if (role == "RI" || role == "RE") {
			ri = p;
		} else if (role == "BY") {
			by = p;
		} else if (role == "BT") {
			bt = p;
		} else if (role == "ST") {
			v.delivery.party = p;
		} else {
			v.other_parties.push_back({std::string(role), p});
		}
	}
	v.seller = !se.empty() ? se : ri;
	if (!se.empty() && !ri.empty()) {
		v.payee = ri; // remit-to differs from the seller
	}
	v.buyer = !by.empty() ? by : bt;
	if (!by.empty() && !bt.empty()) {
		v.other_parties.push_back({"BT", bt});
	}
	for (auto i : tree.Segments(m, "ITD")) {
		auto s = ctx.Use(i);
		if (s.Has(5)) {
			v.due_date = X12Date(s.Get(5)); // ITD06 net due date
		}
		v.payment.terms = Join({v.payment.terms, s.Get(11)}); // ITD12 description
	}
	for (auto i : tree.Segments(m, "DTM")) {
		auto s = m.Seg(i);
		if (s.Get(0) == "011") { // shipped
			ctx.Use(i);
			v.delivery.date = X12Date(s.Get(1));
		}
	}
	for (auto i : tree.Segments(m, "NTE")) {
		auto s = ctx.Use(i);
		v.notes.push_back({std::string(s.Get(0)), std::string(s.Get(1))});
	}
	for (auto *it : tree.Children("IT1")) {
		auto s = ctx.Use(it->trigger());
		InvoiceLine l;
		l.id = std::string(s.Get(0));
		l.quantity = ctx.Number(s.Get(1));
		l.unit = std::string(s.Get(2));
		l.price.net = ctx.Number(s.Get(3)); // IT104 is R: written with its decimal point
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
		// an 810 line has no amount of its own: quantity × unit price, to the cent
		Decimal q, p;
		if (Decimal::Parse(l.quantity, q) && Decimal::Parse(l.price.net, p)) {
			l.net_amount = (q * p).Round(2).ToString(2);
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
			l.allowances_charges.push_back(ReadSac(ctx.Use(sac->trigger()), ctx));
		}
		v.lines.push_back(std::move(l));
	}
	size_t summary_at = m.SegmentCount() > 0 ? m.SegmentCount() - 1 : 0;
	for (auto i : tree.Segments(m, "TDS")) {
		auto s = ctx.Use(i);
		summary_at = i;
		std::string total;
		v.totals.payable = ImpliedDecimal(s.Get(0), 2, total) ? total : std::string(s.Get(0)); // TDS01 is N2
		v.totals.tax_inclusive = v.totals.payable;
	}
	for (auto i : tree.Segments(m, "SAC")) {
		v.allowances_charges.push_back(ReadSac(ctx.Use(i), ctx));
	}
	for (auto i : tree.Segments(m, "TXI")) {
		auto s = m.Seg(i);
		if (s.Get(0) == "VA") { // value added tax
			ctx.Use(i);
			VatBreakdown b;
			b.tax = ctx.Number(s.Get(1));
			b.rate = ctx.Number(s.Get(2));
			v.vat_breakdown.push_back(b);
			v.totals.tax = b.tax;
		} else {
			ctx.Use(i);
			ctx.Warn(i, "TXI+" + std::string(s.Get(0)) + OTHER_TAX, "map.other_tax");
		}
	}
	CheckTotals(v, ctx, summary_at);
	ctx.ReportNotCarried();
	return v;
}

} // namespace edi
