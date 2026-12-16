// X12 830 mapper (ADR 0008, decisions 13 to 15). Schedules are kept as written: one FST gives FST lines or SDQ lines,
// never both, so that the sum of `quantity` is the demand. Cumulative quantities are never differenced, periods are
// never spread over weeks.
#include "edi_map_schedule.hpp"

#include "edi_decimal.hpp"
#include "edi_groups.hpp"
#include "edi_map_common.hpp"

namespace edi {

namespace {

std::string PeriodType(std::string_view code) {
	return code == "D" ? "day" : code == "W" ? "week" : code == "M" ? "month" : code == "F" ? "flexible" : "other";
}

std::string Commitment(std::string_view code) {
	return code == "C" ? "firm" : code == "D" ? "planning" : code == "A" ? "immediate" : "other";
}

} // namespace

DeliverySchedule MapX12Schedule830(const EdiInterchange &ic, const EdiMessage &m, std::vector<Diagnostic> &warnings) {
	EdiCtx ctx(m, '.', true, warnings);
	DeliverySchedule d;
	FillEnvelope(ic, d.envelope);
	d.specification_id = m.type + (m.version.empty() ? "" : ":" + m.version) +
	                     (m.association.empty() ? "" : ":" + m.association);
	d.schedule_kind = "forecast";
	auto tree = BuildGroups(m, X12ScheduleGroups());

	std::string date_kind, date_kind_code, basis;
	for (auto i : tree.Segments(m, "BFR")) {
		auto s = ctx.Use(i);
		Take(d.purpose_code, std::string(s.Get(0)), ctx, i, "the purpose code");
		Take(d.number, std::string(s.Has(1) ? s.Get(1) : s.Get(2)), ctx, i, "the schedule number");
		auto kind = s.Get(3), q = s.Get(4);
		date_kind_code = std::string(kind);
		if (kind == "DL") {
			date_kind = "delivery";
		} else if (kind == "SH") {
			date_kind = "ship";
		} else if (kind == "BB" || kind == "KB" || kind == "PD") {
			date_kind = "other"; // known X12 675 codes (customer production, kanban, planned shipment based): no warning
		} else if (!kind.empty()) {
			ctx.Warn(i, "BFR04 '" + std::string(kind) + "' is not an X12 schedule type (DL, SH, BB, KB, PD): date_kind is empty");
		}
		if (q == "A") {
			basis = "discrete";
		} else if (q == "C") {
			basis = "cumulative";
		} else if (!q.empty()) {
			ctx.Warn(i, "BFR05 '" + std::string(q) + "' is neither A (discrete) nor C (cumulative): quantity_basis is empty");
		}
		d.horizon_start = X12Date(s.Get(5));
		d.horizon_end = X12Date(s.Get(6));
		d.issue_date = X12Date(s.Get(7));
	}
	std::vector<std::pair<std::string, Party>> parties;
	for (auto *n1 : tree.Children("N1")) {
		Party p;
		ReadX12Party(*n1, ctx, p);
		parties.emplace_back(std::string(m.Seg(n1->trigger()).Get(0)), std::move(p));
	}
	auto take = [&](std::initializer_list<const char *> codes, Party &into) {
		for (auto code : codes) {
			for (auto &f : parties) {
				if (f.first == code && !f.second.empty()) {
					into = std::move(f.second);
					f.first.clear();
					return;
				}
			}
		}
	};
	take({"BY", "BT"}, d.buyer);
	take({"SU", "SE"}, d.supplier);
	for (auto &f : parties) {
		if (!f.first.empty() && !f.second.empty()) {
			d.other_parties.push_back({f.first, std::move(f.second)});
		}
	}

	std::unordered_set<std::string> warned;
	for (auto *lin : tree.Children("LIN")) {
		ScheduleItem item;
		auto s = ctx.Use(lin->trigger());
		ReadX12ItemPairs(s, 1, item.item);
		item.id = std::string(s.Get(0)); // LIN01 only; the article is in item
		std::string unit_source;
		for (auto t : lin->Segments(m, "UIT")) {
			auto u = ctx.Use(t);
			if (item.unit.empty()) {
				X12MappedUnit(ctx, t, std::string(u.Get(0, 0)), item.unit, unit_source, warned);
			}
		}
		for (auto t : lin->Segments(m, "PO4")) {
			auto p = ctx.Use(t);
			if (item.unit.empty() && p.Has(2)) {
				X12MappedUnit(ctx, t, std::string(p.Get(2)), item.unit, unit_source, warned);
			}
		}
		for (auto t : lin->Segments(m, "PID")) {
			auto p = ctx.Use(t);
			if (p.Get(0) == "F" && item.item.name.empty()) {
				item.item.name = std::string(p.Get(4));
			}
		}
		for (auto *n1 : lin->Children("N1")) {
			Party p;
			ReadX12Party(*n1, ctx, p);
			auto role = m.Seg(n1->trigger()).Get(0);
			if (role == "ST" && item.ship_to.empty()) {
				item.ship_to = std::move(p);
			} else if (role == "SF" && item.ship_from.empty()) {
				item.ship_from = std::move(p);
			} else if (!p.empty()) { // no column in the item: kept with the document's other parties
				d.other_parties.push_back({std::string(role), std::move(p)});
			}
		}
		for (auto *fst : lin->Children("FST")) {
			auto at = fst->trigger();
			auto f = ctx.Use(at);
			ScheduleLine base;
			base.commitment = Commitment(f.Get(1));
			base.commitment_code = std::string(f.Get(1));
			base.period_code = std::string(f.Get(2));
			base.period_type = PeriodType(f.Get(2));
			base.period = {X12Date(f.Get(3)), X12Date(f.Get(4))};
			base.quantity_basis = basis;
			base.date_kind = date_kind;
			base.date_kind_code = date_kind_code;
			auto total = ctx.Number(at, f.Get(0));
			auto sdqs = fst->Segments(m, "SDQ");
			if (sdqs.empty()) {
				base.source = "fst";
				base.quantity = total;
				base.unit = item.unit;
				base.unit_source = unit_source;
				item.schedule.push_back(std::move(base));
				continue;
			}
			Decimal sum, stated;
			bool sum_known = true;
			for (auto t : sdqs) {
				auto q = ctx.Use(t);
				for (size_t e = 2; e < q.ElementCount(); e += 2) {
					std::string id(q.Get(e)), qty(q.Get(e + 1));
					if (id.empty() && qty.empty()) {
						continue;
					}
					ScheduleLine l = base;
					l.source = "sdq";
					l.period_total = total;
					l.location.id = {std::string(q.Get(1)), id};
					l.quantity = ctx.Number(t, qty);
					if (q.Has(0)) {
						X12MappedUnit(ctx, t, std::string(q.Get(0)), l.unit, l.unit_source, warned);
					} else {
						l.unit = item.unit;
						l.unit_source = unit_source;
					}
					Decimal part;
					if (Decimal::Parse(l.quantity, part)) {
						sum = sum + part;
					} else {
						sum_known = false;
					}
					item.schedule.push_back(std::move(l));
				}
			}
			if (sum_known && Decimal::Parse(total, stated) && sum != stated) {
				ctx.Warn(at, "the SDQ quantities add up to " + sum.ToString() + ", FST01 says " + total +
				                 ": the SDQ lines count, period_total keeps the stated total",
				         "map.totals");
			}
		}
		for (auto *shp : lin->Children("SHP")) {
			auto at = shp->trigger();
			auto h = ctx.Use(at);
			auto qty = ctx.Number(at, h.Get(1));
			auto date = X12Date(h.Get(3));
			if (h.Get(0) == "02") { // cumulative
				item.cumulative_quantity = qty;
				item.cumulative_since = date;
			} else if (h.Get(0) == "01") { // discrete: the last shipment or receipt
				Receipt r;
				r.quantity = qty;
				r.unit = item.unit;
				r.date = date;
				for (auto t : shp->Segments(m, "REF")) {
					r.reference = std::string(ctx.Use(t).Get(1));
				}
				item.last_receipts.push_back(std::move(r));
			} else {
				ctx.Warn(at, "SHP01 '" + std::string(h.Get(0)) + "' is neither 01 (discrete) nor 02 (cumulative): the quantity "
				             "is not carried");
			}
		}
		d.items.push_back(std::move(item));
	}
	ctx.ReportBadDates();
	ctx.ReportNotCarried("delivery schedule");
	return d;
}

} // namespace edi
