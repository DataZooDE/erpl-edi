// Order, order change and order response mappers (ADR 0008). Values are found by segment group and qualifier, as for
// INVOIC and 810 (ADR 0006, decision 8). Codes that decision 12 normalises keep the code as written beside the word.
#include "edi_map_order.hpp"

#include "edi_groups.hpp"
#include "edi_map_common.hpp"

#include <algorithm>

namespace edi {

std::string LineStatusWord(const std::string &code) {
	static const char *words[][2] = {{"1", "added"},    {"2", "deleted"},  {"3", "changed"},
	                                 {"4", "unchanged"}, {"5", "accepted"}, {"7", "rejected"}};
	for (auto &w : words) {
		if (code == w[0]) {
			return w[1];
		}
	}
	return std::string();
}

std::string ResponseCodeWord(const std::string &code) {
	static const char *words[][2] = {
	    {"AP", "accepted"}, {"RE", "rejected"}, {"CA", "conditionally_accepted"}, {"AB", "acknowledged"}};
	for (auto &w : words) {
		if (code == w[0]) {
			return w[1];
		}
	}
	return std::string();
}

namespace {

using namespace ubl;

struct PartyList {
	std::vector<std::pair<std::string, Party>> found;
	void Add(const std::string &role, Party p) {
		found.emplace_back(role, std::move(p));
	}
	bool Take(std::initializer_list<const char *> codes, Party &into) {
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
	void Rest(std::vector<OtherParty> &other) {
		for (auto &f : found) {
			if (!f.first.empty() && !f.second.empty()) {
				other.push_back({f.first, std::move(f.second)});
			}
		}
	}
};

void SpecificationId(Header &h, const EdiMessage &m) {
	h.specification_id = m.type + (m.version.empty() ? "" : ":" + m.version) +
	                     (m.association.empty() ? "" : ":" + m.association);
}

Period OneDay(const std::string &date) {
	return {date, date};
}

//! CCYYMMDD-CCYYMMDD (DTM format 718) to a period; anything else is not a range.
bool DateRange(std::string_view value, Period &out) {
	auto dash = value.find('-');
	if (dash == std::string_view::npos) {
		return false;
	}
	out = {EdiDate(value.substr(0, dash), "102"), EdiDate(value.substr(dash + 1), "102")};
	return true;
}

// ---- EDIFACT ORDERS -------------------------------------------------------------------------------------------------

void ReadOrdersLine(const EdiGroup &lin, EdiCtx &ctx, OrderLine &l) {
	ReadEdifactItem(lin, ctx, l.item);
	l.id = std::string(ctx.msg.Seg(lin.trigger()).Get(0));
	const size_t none = static_cast<size_t>(-1);
	size_t q21 = none, q1 = none;
	for (auto i : lin.Segments(ctx.msg, "QTY")) {
		auto q = ctx.msg.Seg(i).Get(0, 0);
		if (q == "21" && q21 == none) {
			q21 = i;
		} else if (q == "1" && q1 == none) {
			q1 = i;
		}
	}
	size_t qty = q21 != none ? q21 : q1;
	if (qty != none) {
		auto q = ctx.Use(qty);
		l.quantity = ctx.Number(qty, q.Get(0, 1));
		l.unit = std::string(q.Get(0, 2));
		l.unit_source = l.unit;
	}
	const EdiGroup *aaa = nullptr, *aab = nullptr;
	for (auto *p : lin.Children("PRI")) {
		auto q = ctx.msg.Seg(p->trigger()).Get(0, 0);
		if (q == "AAA" && aaa == nullptr) {
			aaa = p;
		} else if (q == "AAB" && aab == nullptr) {
			aab = p;
		}
	}
	if (auto *pri = aaa != nullptr ? aaa : aab) {
		auto ps = ctx.Use(pri->trigger());
		l.price.net = ctx.Number(pri->trigger(), ps.Get(0, 1));
		l.price.base_quantity = ctx.Number(pri->trigger(), ps.Get(0, 4));
		l.price.base_unit = std::string(ps.Get(0, 5));
	}
	for (auto *moa : lin.Children("MOA")) {
		auto s = ctx.msg.Seg(moa->trigger());
		if (s.Get(0, 0) == "203" && l.net_amount.empty()) {
			ctx.Use(moa->trigger());
			l.net_amount = ctx.Number(moa->trigger(), s.Get(0, 1));
		}
	}
	for (auto i : lin.Segments(ctx.msg, "DTM")) {
		auto d = ctx.msg.Seg(i);
		if (d.Get(0, 0) == "2") {
			ctx.Use(i);
			if (d.Get(0, 2) != "718" || !DateRange(d.Get(0, 1), l.requested_delivery)) {
				l.requested_delivery = OneDay(EdiDate(d.Get(0, 1), d.Get(0, 2)));
			}
		}
	}
	for (auto i : lin.Segments(ctx.msg, "FTX")) {
		auto f = ctx.Use(i);
		l.notes.push_back({std::string(f.Get(0)), Join({f.Get(3, 0), f.Get(3, 1), f.Get(3, 2), f.Get(3, 3), f.Get(3, 4)})});
	}
}

} // namespace

Order MapEdifactOrders(const EdiInterchange &ic, const EdiMessage &m, std::vector<Diagnostic> &warnings) {
	EdiCtx ctx(m, ic.separators.decimal_mark, false, warnings);
	Order o;
	FillEnvelope(ic, o.envelope);
	SpecificationId(o, m);
	auto tree = BuildGroups(m, OrdersGroups());
	for (auto i : tree.Segments(m, "BGM")) {
		auto s = ctx.Use(i);
		Take(o.type_code, std::string(s.Get(0, 0)), ctx, i, "the document type");
		Take(o.number, std::string(s.Get(1, 0)), ctx, i, "the order number");
	}
	Period d2, d64, d63;
	for (auto i : tree.Segments(m, "DTM")) {
		auto s = ctx.msg.Seg(i);
		auto q = s.Get(0, 0), value = s.Get(0, 1), format = s.Get(0, 2);
		if (q == "137") {
			ctx.Use(i);
			Take(o.issue_date, EdiDate(value, format), ctx, i, "the order date");
			Take(o.issue_time, EdiTime(value, format), ctx, i, "the order time");
		} else if (q == "2" || q == "64" || q == "63") {
			// DTM 2, else 64 (earliest), else 63 (latest); format 718 is a range CCYYMMDD-CCYYMMDD
			ctx.Use(i);
			Period p;
			if (format != "718" || !DateRange(value, p)) {
				p = OneDay(EdiDate(value, format));
			}
			(q == "2" ? d2 : q == "64" ? d64 : d63) = p;
		}
	}
	o.requested_delivery = !d2.start_date.empty() ? d2 : !d64.start_date.empty() ? d64 : d63;
	for (auto i : tree.Segments(m, "FTX")) {
		auto f = ctx.Use(i);
		o.notes.push_back({std::string(f.Get(0)), Join({f.Get(3, 0), f.Get(3, 1), f.Get(3, 2), f.Get(3, 3), f.Get(3, 4)})});
	}
	for (auto *r : tree.Children("RFF")) {
		auto s = ctx.Use(r->trigger());
		auto q = s.Get(0, 0);
		std::string v(s.Get(0, 1));
		if (q == "CT") {
			Take(o.contract_reference, v, ctx, r->trigger(), "the contract reference");
		} else if (q == "VN") {
			Take(o.sales_order_reference, v, ctx, r->trigger(), "the sales order reference");
		} else {
			Reference ref {std::string(q), v, std::string()};
			for (auto t : r->Segments(m, "DTM")) {
				auto ds = ctx.Use(t);
				ref.date = EdiDate(ds.Get(0, 1), ds.Get(0, 2));
			}
			o.document_references.push_back(std::move(ref));
		}
	}
	for (auto *c : tree.Children("CUX")) {
		auto s = ctx.Use(c->trigger());
		Take(o.currency, std::string(s.Get(0, 1)), ctx, c->trigger(), "the currency");
	}
	for (auto *t : tree.Children("TOD")) {
		auto s = ctx.Use(t->trigger());
		auto terms = s.Has(1, 0) ? s.Get(1, 0) : s.Get(2, 0);
		Take(o.delivery_terms, std::string(terms), ctx, t->trigger(), "the delivery terms");
	}
	PartyList parties;
	for (auto *n : tree.Children("NAD")) {
		Party p;
		ReadParty(*n, ctx, p);
		parties.Add(std::string(m.Seg(n->trigger()).Get(0, 0)), std::move(p));
	}
	parties.Take({"BY"}, o.buyer);
	parties.Take({"SU", "SE"}, o.seller);
	parties.Take({"IV"}, o.invoicee);
	parties.Take({"DP", "ST"}, o.delivery_party);
	parties.Rest(o.other_parties);
	for (auto *a : tree.Children("ALC")) {
		auto s = ctx.Use(a->trigger());
		AllowanceCharge ac;
		ac.is_charge = s.Get(0) == "C";
		ac.reason_code = std::string(s.Get(4, 0));
		ac.reason = Join({s.Get(4, 3), s.Get(4, 4)});
		for (auto *moa : a->Children("MOA")) {
			auto ms = ctx.msg.Seg(moa->trigger());
			if (ms.Get(0, 0) == "204" && ac.amount.empty()) {
				ctx.Use(moa->trigger());
				ac.amount = ctx.Number(moa->trigger(), ms.Get(0, 1));
			}
		}
		o.allowances_charges.push_back(std::move(ac));
	}
	for (auto *lin : tree.Children("LIN")) {
		OrderLine l;
		ReadOrdersLine(*lin, ctx, l);
		o.lines.push_back(std::move(l));
	}
	for (auto *uns : tree.Children("UNS")) {
		ctx.Use(uns->trigger());
		auto first = [&](std::initializer_list<const char *> codes) {
			for (auto code : codes) {
				for (auto *moa : uns->Children("MOA")) {
					auto s = ctx.msg.Seg(moa->trigger());
					if (s.Get(0, 0) == code) {
						ctx.Use(moa->trigger());
						return ctx.Number(moa->trigger(), s.Get(0, 1));
					}
				}
			}
			return std::string();
		};
		o.totals.line_net = first({"79"});
		o.totals.tax_exclusive = first({"125"});
		o.totals.tax = first({"124"});
		o.totals.tax_inclusive = first({"128", "86", "77"});
	}
	ctx.ReportBadDates();
	ctx.ReportNotCarried("order");
	return o;
}

// ---- X12 850 and 855 ------------------------------------------------------------------------------------------------

namespace {

//! The header segments both 850 and 855 share: CUR, REF, FOB, DTM; N1 loops into `parties`.
//! DTM 002 (delivery requested) goes to `requested`, DTM 067/068 (promised) to `promised`; a null target keeps the
//! date in document_references (an 855 echoes the buyer's requested date, which is not the seller's promise).
void ReadX12OrderHeader(const EdiGroup &tree, EdiCtx &ctx, Header &h, std::string &contract, std::string &delivery_terms,
                        Period *requested, Period *promised, PartyList &parties) {
	const EdiMessage &m = ctx.msg;
	for (auto i : tree.Segments(m, "CUR")) {
		Take(h.currency, std::string(ctx.Use(i).Get(1)), ctx, i, "the currency");
	}
	for (auto i : tree.Segments(m, "REF")) {
		auto s = ctx.Use(i);
		if (s.Get(0) == "CT") {
			Take(contract, std::string(s.Get(1)), ctx, i, "the contract reference");
		} else {
			h.document_references.push_back({std::string(s.Get(0)), std::string(s.Get(1)), std::string()});
		}
	}
	for (auto i : tree.Segments(m, "FOB")) {
		auto s = ctx.Use(i);
		Take(delivery_terms, std::string(s.Has(2) ? s.Get(2) : s.Get(0)), ctx, i, "the delivery terms");
	}
	for (auto i : tree.Segments(m, "DTM")) {
		auto s = ctx.msg.Seg(i);
		auto q = s.Get(0);
		if (q == "002" && requested) {
			ctx.Use(i);
			*requested = OneDay(X12Date(s.Get(1)));
		} else if ((q == "067" || q == "068") && promised && promised->start_date.empty()) {
			ctx.Use(i);
			*promised = OneDay(X12Date(s.Get(1)));
		} else {
			ctx.Use(i);
			h.document_references.push_back({std::string(s.Get(0)), std::string(), X12Date(s.Get(1))});
		}
	}
	for (auto i : tree.Segments(m, "NTE")) {
		auto s = ctx.Use(i);
		h.notes.push_back({std::string(s.Get(0)), std::string(s.Get(1))});
	}
	for (auto *n1 : tree.Children("N1")) {
		Party p;
		ReadX12Party(*n1, ctx, p);
		parties.Add(std::string(m.Seg(n1->trigger()).Get(0)), std::move(p));
	}
}

} // namespace

Order MapX12Order850(const EdiInterchange &ic, const EdiMessage &m, std::vector<Diagnostic> &warnings) {
	EdiCtx ctx(m, '.', true, warnings);
	Order o;
	FillEnvelope(ic, o.envelope);
	SpecificationId(o, m);
	auto tree = BuildGroups(m, X12PurchaseOrderGroups());
	for (auto i : tree.Segments(m, "BEG")) {
		auto s = ctx.Use(i);
		Take(o.type_code, std::string(s.Get(1)), ctx, i, "the order type");
		Take(o.number, std::string(s.Get(2)), ctx, i, "the order number");
		Take(o.issue_date, X12Date(s.Get(4)), ctx, i, "the order date");
		if (s.Has(3)) {
			o.document_references.push_back({"RL", std::string(s.Get(3)), std::string()}); // the release number
		}
	}
	PartyList parties;
	ReadX12OrderHeader(tree, ctx, o, o.contract_reference, o.delivery_terms, &o.requested_delivery, nullptr, parties);
	for (auto i : tree.Segments(m, "AMT")) {
		auto s = ctx.msg.Seg(i);
		if (s.Get(0) == "TT") {
			ctx.Use(i);
			Take(o.totals.payable, ctx.Number(i, s.Get(1)), ctx, i, "the transaction total");
		}
	}
	for (auto *po1 : tree.Children("PO1")) {
		auto at = po1->trigger();
		auto s = ctx.Use(at);
		OrderLine l;
		std::unordered_set<std::string> warned;
		l.id = std::string(s.Get(0));
		l.quantity = ctx.Number(at, s.Get(1));
		X12MappedUnit(ctx, at, std::string(s.Get(2)), l.unit, l.unit_source, warned);
		l.price.net = ctx.Number(at, s.Get(3));
		ReadX12ItemPairs(s, 5, l.item);
		for (auto t : po1->Segments(m, "PID")) {
			auto ps = ctx.Use(t);
			if (ps.Get(0) == "F") {
				if (l.item.name.empty()) {
					l.item.name = std::string(ps.Get(4));
				} else {
					l.item.description = Join({l.item.description, ps.Get(4)});
				}
			}
		}
		for (auto t : po1->Segments(m, "DTM")) {
			auto ds = ctx.msg.Seg(t);
			if (ds.Get(0) == "002") {
				ctx.Use(t);
				l.requested_delivery = OneDay(X12Date(ds.Get(1)));
			}
		}
		o.lines.push_back(std::move(l));
	}
	parties.Take({"BY"}, o.buyer);
	parties.Take({"SU", "SE", "VN"}, o.seller);
	parties.Take({"BT"}, o.invoicee);
	parties.Take({"ST"}, o.delivery_party);
	parties.Rest(o.other_parties);
	ctx.ReportBadDates();
	ctx.ReportNotCarried("order");
	return o;
}

namespace {

//! ACK01 to a UNCL1229 code (decision 12); "" for a code that is not in the table.
std::string AckToStatus(const std::string &ack) {
	if (ack == "IA") {
		return "5";
	}
	if (ack == "IR" || (ack.size() == 2 && ack[0] == 'R' && ack[1] >= '1' && ack[1] <= '8')) {
		return "7";
	}
	if (ack == "ID") {
		return "2";
	}
	for (auto c : {"IC", "IQ", "IP", "DR", "IB", "IS", "IF"}) {
		if (ack == c) {
			return "3";
		}
	}
	return std::string();
}

} // namespace

OrderResponse MapX12OrderResponse855(const EdiInterchange &ic, const EdiMessage &m, std::vector<Diagnostic> &warnings) {
	EdiCtx ctx(m, '.', true, warnings);
	OrderResponse o;
	FillEnvelope(ic, o.envelope);
	SpecificationId(o, m);
	auto tree = BuildGroups(m, X12OrderAckGroups());
	size_t bak_at = 0;
	for (auto i : tree.Segments(m, "BAK")) {
		auto s = ctx.Use(i);
		bak_at = i;
		Take(o.type_code, std::string(s.Get(0)), ctx, i, "the purpose code");
		Take(o.response_code_source, std::string(s.Get(1)), ctx, i, "the acknowledgement type");
		Take(o.order_reference, std::string(s.Get(2)), ctx, i, "the order number");
		Take(o.order_issue_date, X12Date(s.Get(3)), ctx, i, "the order date");
		Take(o.number, std::string(s.Get(7)), ctx, i, "the seller's order number");
		if (s.Has(8)) {
			Take(o.issue_date, X12Date(s.Get(8)), ctx, i, "the acknowledgement date");
		}
	}
	// BAK02 (decision 12): AD, AK, AT accept, AC accepts with changes, RD, RJ reject; any other value has no word
	{
		auto &c = o.response_code_source;
		o.response_code = (c == "AD" || c == "AK" || c == "AT") ? "AP" : c == "AC" ? "CA" : (c == "RD" || c == "RJ") ? "RE" : "";
		o.response = ResponseCodeWord(o.response_code);
		if (o.response_code.empty() && !c.empty()) {
			ctx.Warn(bak_at, "BAK02 '" + c + "' is not a code the reader maps (AD, AK, AT, AC, RD, RJ): response_code is "
			                 "empty, response_code_source has it");
		}
	}
	if (o.issue_date.empty()) {
		for (size_t i = 0; i < ic.envelope_segments.SegmentCount(); i++) {
			auto s = ic.envelope_segments.Seg(i);
			if (s.tag() == "GS" && s.Has(3)) {
				o.issue_date = X12Date(s.Get(3));
				ctx.Warn(bak_at, "BAK09 is empty: the date of GS04 is taken as the acknowledgement date", "map.assumed",
				         Severity::Info);
				break;
			}
		}
	}
	std::string unused_contract, unused_terms;
	PartyList parties;
	ReadX12OrderHeader(tree, ctx, o, unused_contract, unused_terms, nullptr, &o.promised_delivery, parties);
	for (auto *po1 : tree.Children("PO1")) {
		auto at = po1->trigger();
		auto s = ctx.Use(at);
		ResponseLine l;
		std::unordered_set<std::string> warned;
		std::string po_unit, po_unit_source;
		l.id = std::string(s.Get(0));
		l.order_line_id = l.id;
		l.price.net = ctx.Number(at, s.Get(3));
		ReadX12ItemPairs(s, 5, l.item);
		X12MappedUnit(ctx, at, std::string(s.Get(2)), po_unit, po_unit_source, warned);
		for (auto t : po1->Segments(m, "PID")) {
			auto ps = ctx.Use(t);
			if (ps.Get(0) == "F" && l.item.name.empty()) {
				l.item.name = std::string(ps.Get(4));
			}
		}
		bool any = false, unknown = false, r7 = false, r2 = false, r3 = false;
		std::string first_unknown;
		for (auto t : po1->Segments(m, "ACK")) {
			auto a = ctx.Use(t);
			std::string code(a.Get(0));
			l.status_detail.push_back(code);
			any = true;
			auto status = AckToStatus(code);
			if (status.empty()) {
				if (!unknown) {
					first_unknown = code;
				}
				unknown = true;
			}
			r7 = r7 || status == "7";
			r2 = r2 || status == "2";
			r3 = r3 || status == "3";
			if (a.Has(1) && l.quantity.empty()) {
				l.quantity = ctx.Number(t, a.Get(1));
				if (a.Has(2)) {
					X12MappedUnit(ctx, t, std::string(a.Get(2)), l.unit, l.unit_source, warned);
				} else {
					l.unit = po_unit;
					l.unit_source = po_unit_source;
				}
			}
			auto q = a.Get(3);
			if (a.Has(4) && (q == "067" || q == "068" || q == "106")) {
				l.promised_delivery = OneDay(X12Date(a.Get(4)));
			}
			if (a.Has(7)) {
				ReadX12ItemPairs(a, 6, l.substituted_item);
			}
		}
		// SCH with 067/068 (SCH05, the date in SCH06): the promised delivery runs from the first to the last date
		for (auto t : po1->Segments(m, "SCH")) {
			auto sch = ctx.msg.Seg(t);
			auto q = sch.Get(4);
			if (q != "067" && q != "068") {
				continue;
			}
			ctx.Use(t);
			auto date = X12Date(sch.Get(5));
			if (l.promised_delivery.start_date.empty() || date < l.promised_delivery.start_date) {
				l.promised_delivery.start_date = date;
			}
			if (l.promised_delivery.end_date.empty() || date > l.promised_delivery.end_date) {
				l.promised_delivery.end_date = date;
			}
		}
		if (!any) {
			ctx.Warn(at, "PO1 " + l.id + " has no ACK: its status is empty (silence is not acceptance)", "map.missing",
			         Severity::Info);
		} else if (unknown) {
			ctx.Warn(at, "ACK01 '" + first_unknown + "' of PO1 " + l.id + " is not in the table of decision 12: the line "
			             "status is empty, status_detail has the codes");
		} else {
			l.status_code = r7 ? "7" : r2 ? "2" : r3 ? "3" : "5";
			l.line_status = LineStatusWord(l.status_code);
		}
		o.lines.push_back(std::move(l));
	}
	parties.Take({"BY"}, o.buyer);
	parties.Take({"SU", "SE", "VN"}, o.seller);
	parties.Rest(o.other_parties);
	ctx.ReportBadDates();
	ctx.ReportNotCarried("order response");
	return o;
}

// ---- UBL ------------------------------------------------------------------------------------------------------------

namespace {

class UblBase {
public:
	UblBase(const XmlNode &root, std::vector<Diagnostic> &warnings, std::string base)
	    : root_(root), warnings_(warnings), base_(std::move(base)) {
	}

protected:
	const XmlNode &root_;
	std::vector<Diagnostic> &warnings_;
	std::string base_;

	void Warn(const std::string &where, const std::string &text, const char *rule = "map.value") {
		Diagnostic w;
		w.kind = DiagKind::Mapping;
		w.severity = Severity::Warning;
		w.rule = rule;
		w.location = base_ + where;
		w.message = text;
		AddEdiDiagnostic(warnings_, std::move(w));
	}

	void ReadHeader(Header &h) {
		h.specification_id = Cbc(&root_, "CustomizationID");
		h.business_process = Cbc(&root_, "ProfileID");
		h.number = Cbc(&root_, "ID");
		h.issue_date = Cbc(&root_, "IssueDate");
		h.issue_time = Cbc(&root_, "IssueTime");
		h.currency = Cbc(&root_, "DocumentCurrencyCode");
		for (auto *n : root_.children_named(ns::UBL_CBC, "Note")) {
			h.notes.push_back({std::string(), Txt(n)});
		}
		static const std::pair<const char *, const char *> refs[] = {
		    {"QuotationDocumentReference", "quotation"}, {"OrderDocumentReference", "order"},
		    {"OriginatorDocumentReference", "originator"}, {"CatalogueReference", "catalogue"},
		    {"ProjectReference", "project"}};
		for (auto &r : refs) {
			for (auto *n : CacAll(&root_, r.first)) {
				h.document_references.push_back({r.second, Cbc(n, "ID"), std::string()});
			}
		}
		for (auto *n : CacAll(&root_, "AdditionalDocumentReference")) {
			auto code = Cbc(n, "DocumentTypeCode");
			h.document_references.push_back({code.empty() ? "additional" : code, Cbc(n, "ID"), std::string()});
		}
	}
	static Party PartyIn(const XmlNode *parent, const char *role) {
		return PartyOf(Cac(Cac(parent, role), "Party"));
	}
	static Period PeriodOf(const XmlNode *p) {
		return {Cbc(p, "StartDate"), Cbc(p, "EndDate")};
	}
	static Price PriceOf(const XmlNode *line) {
		Price out;
		auto *price = Cac(line, "Price");
		out.net = Cbc(price, "PriceAmount");
		auto *base = price ? price->child(ns::UBL_CBC, "BaseQuantity") : nullptr;
		out.base_quantity = Txt(base);
		out.base_unit = Attr(base, "unitCode");
		return out;
	}
};

class UblOrderMapper : public UblBase {
public:
	UblOrderMapper(const XmlNode &root, std::vector<Diagnostic> &warnings)
	    : UblBase(root, warnings, "/" + root.name) {
	}

	Order Run() {
		Order o;
		ReadHeader(o);
		bool change = root_.name == "OrderChange";
		o.type_code = Cbc(&root_, "OrderTypeCode");
		o.sales_order_reference = Cbc(&root_, "SalesOrderID");
		o.buyer_reference = Cbc(&root_, "CustomerReference");
		o.contract_reference = Cbc(Cac(&root_, "Contract"), "ID");
		if (change) {
			o.sequence_number = Cbc(&root_, "SequenceNumberID");
			o.order_reference = Cbc(Cac(&root_, "OrderReference"), "ID");
		}
		o.buyer = PartyIn(&root_, "BuyerCustomerParty");
		o.seller = PartyIn(&root_, "SellerSupplierParty");
		o.invoicee = PartyIn(&root_, "AccountingCustomerParty");
		auto originator = PartyIn(&root_, "OriginatorCustomerParty");
		if (!originator.empty()) {
			o.other_parties.push_back({"originator", originator});
		}
		auto *del = Cac(&root_, "Delivery");
		o.delivery_party = PartyOf(Cac(del, "DeliveryParty"));
		o.requested_delivery = PeriodOf(Cac(del, "RequestedDeliveryPeriod"));
		o.delivery_location = LocationOf(Cac(del, "DeliveryLocation"));
		o.delivery_terms = Cbc(Cac(&root_, "DeliveryTerms"), "ID");
		for (auto *ac : CacAll(&root_, "AllowanceCharge")) {
			AllowanceCharge a;
			a.is_charge = Cbc(ac, "ChargeIndicator") == "true";
			a.reason_code = Cbc(ac, "AllowanceChargeReasonCode");
			a.reason = Cbc(ac, "AllowanceChargeReason");
			a.amount = Cbc(ac, "Amount");
			a.base_amount = Cbc(ac, "BaseAmount");
			a.percent = Cbc(ac, "MultiplierFactorNumeric");
			o.allowances_charges.push_back(a);
		}
		auto *t = Cac(&root_, "AnticipatedMonetaryTotal");
		o.totals.line_net = Cbc(t, "LineExtensionAmount");
		o.totals.allowances = Cbc(t, "AllowanceTotalAmount");
		o.totals.charges = Cbc(t, "ChargeTotalAmount");
		o.totals.tax_exclusive = Cbc(t, "TaxExclusiveAmount");
		o.totals.tax_inclusive = Cbc(t, "TaxInclusiveAmount");
		o.totals.prepaid = Cbc(t, "PrepaidAmount");
		o.totals.rounding = Cbc(t, "PayableRoundingAmount");
		o.totals.payable = Cbc(t, "PayableAmount");
		o.totals.tax = Cbc(Cac(&root_, "TaxTotal"), "TaxAmount");
		for (auto *ol : CacAll(&root_, "OrderLine")) {
			o.lines.push_back(Line(ol, change));
		}
		return o;
	}

private:
	static Location LocationOf(const XmlNode *loc) {
		Location out;
		auto *id = loc ? loc->child(ns::UBL_CBC, "ID") : nullptr;
		out.id = {Attr(id, "schemeID"), Txt(id)};
		out.name = Cbc(loc, "Name");
		out.address = AddressOfLocation(loc);
		return out;
	}

	OrderLine Line(const XmlNode *ol, bool change) {
		OrderLine l;
		for (auto *n : ol->children_named(ns::UBL_CBC, "Note")) {
			l.notes.push_back({std::string(), Txt(n)});
		}
		auto *li = Cac(ol, "LineItem");
		l.id = Cbc(li, "ID");
		l.status_code = Cbc(li, "LineStatusCode");
		if (change) {
			l.line_status = LineStatusWord(l.status_code);
			if (!l.status_code.empty() && l.line_status.empty()) {
				Warn("/cac:OrderLine/cac:LineItem/cbc:LineStatusCode",
				     "LineStatusCode '" + l.status_code + "' of line " + l.id + " is not 1 to 5 or 7: line_status is empty");
			}
		}
		auto *q = li ? li->child(ns::UBL_CBC, "Quantity") : nullptr;
		l.quantity = Txt(q);
		l.unit = Attr(q, "unitCode");
		l.unit_source = l.unit;
		l.net_amount = Cbc(li, "LineExtensionAmount");
		l.partial_delivery = Cbc(li, "PartialDeliveryIndicator");
		l.accounting_reference = Cbc(li, "AccountingCost");
		l.price = PriceOf(li);
		l.item = ItemOf(Cac(li, "Item"));
		auto *del = Cac(li, "Delivery");
		l.requested_delivery = PeriodOf(Cac(del, "RequestedDeliveryPeriod"));
		l.delivery_location = LocationOf(Cac(del, "DeliveryLocation"));
		return l;
	}
};

class UblResponseMapper : public UblBase {
public:
	UblResponseMapper(const XmlNode &root, std::vector<Diagnostic> &warnings)
	    : UblBase(root, warnings, "/OrderResponse") {
	}

	OrderResponse Run() {
		OrderResponse o;
		ReadHeader(o);
		o.response_code = Cbc(&root_, "OrderResponseCode");
		o.response_code_source = o.response_code;
		o.response = ResponseCodeWord(o.response_code);
		if (!o.response_code.empty() && o.response.empty()) {
			Warn("/cbc:OrderResponseCode", "OrderResponseCode '" + o.response_code +
			                                   "' is not AP, RE, CA or AB: response is empty");
		}
		auto *ref = Cac(&root_, "OrderReference");
		o.order_reference = Cbc(ref, "ID");
		o.order_issue_date = Cbc(ref, "IssueDate");
		o.sales_order_reference = Cbc(ref, "SalesOrderID");
		o.buyer = PartyIn(&root_, "BuyerCustomerParty");
		o.seller = PartyIn(&root_, "SellerSupplierParty");
		o.promised_delivery = PeriodOf(Cac(Cac(&root_, "Delivery"), "PromisedDeliveryPeriod"));
		auto *t = Cac(&root_, "LegalMonetaryTotal");
		if (t == nullptr) {
			t = Cac(&root_, "AnticipatedMonetaryTotal");
		}
		o.totals.line_net = Cbc(t, "LineExtensionAmount");
		o.totals.tax_exclusive = Cbc(t, "TaxExclusiveAmount");
		o.totals.tax_inclusive = Cbc(t, "TaxInclusiveAmount");
		o.totals.payable = Cbc(t, "PayableAmount");
		o.totals.tax = Cbc(Cac(&root_, "TaxTotal"), "TaxAmount");
		for (auto *ol : CacAll(&root_, "OrderLine")) {
			o.lines.push_back(Line(ol));
		}
		return o;
	}

private:
	ResponseLine Line(const XmlNode *ol) {
		ResponseLine l;
		auto *li = Cac(ol, "LineItem");
		l.id = Cbc(li, "ID");
		l.status_code = Cbc(li, "LineStatusCode");
		l.line_status = LineStatusWord(l.status_code);
		for (auto *n : ol->children_named(ns::UBL_CBC, "Note")) {
			l.notes.push_back({std::string(), Txt(n)});
		}
		for (auto *n : li ? li->children_named(ns::UBL_CBC, "Note") : std::vector<const XmlNode *>()) {
			l.notes.push_back({std::string(), Txt(n)});
		}
		auto *ref = Cac(ol, "OrderLineReference");
		if (ref == nullptr) {
			ref = Cac(li, "OrderLineReference");
		}
		l.order_line_id = Cbc(ref, "LineID");
		auto *q = li ? li->child(ns::UBL_CBC, "Quantity") : nullptr;
		l.quantity = Txt(q);
		l.unit = Attr(q, "unitCode");
		l.unit_source = l.unit;
		l.backorder_quantity = Cbc(li, "BackorderQuantity");
		l.price = PriceOf(li);
		l.item = ItemOf(Cac(li, "Item"));
		l.substituted_item = ItemOf(Cac(Cac(ol, "SellerSubstitutedLineItem"), "Item"));
		l.promised_delivery = PeriodOf(Cac(Cac(li, "Delivery"), "PromisedDeliveryPeriod"));
		return l;
	}
};

} // namespace

Order MapUblOrder(const XmlDocument &doc, std::vector<Diagnostic> &warnings) {
	return UblOrderMapper(doc.root, warnings).Run();
}

OrderResponse MapUblOrderResponse(const XmlDocument &doc, std::vector<Diagnostic> &warnings) {
	return UblResponseMapper(doc.root, warnings).Run();
}

} // namespace edi
