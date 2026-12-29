// Despatch advice mappers (ADR 0008): UBL DespatchAdvice, EDIFACT DESADV and X12 856 onto DespatchAdvice. Values are
// found by segment group and qualifier, as for INVOIC and 810 (ADR 0006, decision 8). A quantity is never split by the
// reader (decision 8): a line whose packages cannot be told keeps its full quantity once, with the candidates.
#include "edi_map_despatch.hpp"
#include "edi_decimal.hpp"

#include "edi_groups.hpp"
#include "edi_map_common.hpp"

#include <algorithm>
#include <array>
#include <set>
#include <unordered_map>

namespace edi {

// ---- SSCC ---------------------------------------------------------------------------------------------------------

namespace {
//! The GS1 mod-10 check digit of the first 17 digits (weights 3, 1, 3, ... from the right).
char CheckDigit(std::string_view first17) {
	int sum = 0;
	for (size_t i = 0; i < first17.size(); i++) {
		int d = first17[first17.size() - 1 - i] - '0';
		sum += d * (i % 2 == 0 ? 3 : 1);
	}
	return static_cast<char>('0' + (10 - sum % 10) % 10);
}
} // namespace

SsccResult NormaliseSscc(std::string_view value) {
	SsccResult r;
	auto v = ubl::Trim(std::string(value));
	if (!Digits(v)) {
		return r;
	}
	if (v.size() == 20 && v.compare(0, 2, "00") == 0) {
		v = v.substr(2);
		r.stripped_ai = true;
	}
	if (v.size() != 18) {
		r.stripped_ai = false;
		return r;
	}
	r.is_sscc = true;
	r.sscc = v;
	r.check_ok = CheckDigit(std::string_view(v).substr(0, 17)) == v[17];
	return r;
}

// ---- the package list, shared by the three syntaxes ---------------------------------------------------------------

namespace {

constexpr size_t kNone = static_cast<size_t>(-1);

class PackageSet {
public:
	explicit PackageSet(std::vector<Package> &out) : packs_(out) {
	}
	bool Has(const std::string &id) const {
		return index_.count(id) != 0;
	}
	//! Adds `p` (its parent_id names a package already added, or is empty); a known id is not added twice.
	size_t Add(Package p) {
		auto found = index_.find(p.id);
		if (found != index_.end()) {
			return found->second;
		}
		size_t parent = p.parent_id.empty() ? kNone : Find(p.parent_id);
		if (parent == kNone) {
			p.parent_id.clear();
		}
		size_t depth = parent == kNone ? 1 : depth_[parent] + 1;
		p.depth = std::to_string(depth);
		index_.emplace(p.id, packs_.size());
		parent_.push_back(parent);
		depth_.push_back(depth);
		has_child_.push_back(0);
		if (parent != kNone) {
			has_child_[parent] = 1;
		}
		packs_.push_back(std::move(p));
		return packs_.size() - 1;
	}
	Package &At(size_t i) {
		return packs_[i];
	}
	//! outer: no package above (also when alone); inner: none below; intermediate: both.
	void Finish() {
		for (size_t i = 0; i < packs_.size(); i++) {
			packs_[i].level = parent_[i] == kNone ? "outer" : has_child_[i] ? "intermediate" : "inner";
		}
	}
	//! Puts the line into the innermost of `candidates` when there is one; with several, the quantity is not split: the
	//! package is NULL, the candidates are listed, and the path and SSCCs are those of their lowest common ancestor.
	//! True when the split is unknown.
	bool Assign(DespatchLine &l, const std::vector<std::string> &candidates) const {
		std::vector<size_t> at;
		for (auto &c : candidates) {
			auto i = Find(c);
			if (i != kNone) {
				at.push_back(i);
			}
		}
		if (at.empty()) {
			return false;
		}
		size_t node = at[0];
		if (at.size() == 1) {
			l.package_id = packs_[node].id;
		} else {
			for (auto i : at) {
				l.package_ids.push_back(packs_[i].id);
			}
			for (size_t k = 1; k < at.size() && node != kNone; k++) {
				node = Lca(node, at[k]);
			}
		}
		for (size_t k = node; k != kNone; k = parent_[k]) {
			l.package_path.push_back(packs_[k].id);
		}
		for (size_t k = node; k != kNone; k = parent_[k]) {
			if (!packs_[k].ssccs.empty()) {
				l.ssccs = packs_[k].ssccs;
				break;
			}
		}
		return at.size() > 1;
	}
	std::string Id(size_t i) const {
		return packs_[i].id;
	}

private:
	size_t Find(const std::string &id) const {
		auto f = index_.find(id);
		return f == index_.end() ? kNone : f->second;
	}
	size_t Lca(size_t a, size_t b) const {
		while (a != kNone && b != kNone && a != b) {
			if (depth_[a] > depth_[b]) {
				a = parent_[a];
			} else if (depth_[b] > depth_[a]) {
				b = parent_[b];
			} else {
				a = parent_[a];
				b = parent_[b];
			}
		}
		return a == b ? a : kNone;
	}

	std::vector<Package> &packs_;
	std::unordered_map<std::string, size_t> index_;
	std::vector<size_t> parent_, depth_;
	std::vector<char> has_child_;
};

//! At most the first few candidates in a message: a hostile file must not make the diagnostic the problem.
std::string Listed(const std::vector<std::string> &ids) {
	std::string out;
	for (size_t i = 0; i < ids.size() && i < 5; i++) {
		out += (i ? ", " : "") + ids[i];
	}
	return ids.size() > 5 ? out + ", ... (" + std::to_string(ids.size()) + " in all)" : out;
}

//! The tree's diagnostics (decision 10: unknown, later or duplicate parents, cycles, the depth cap, limit.nodes) go
//! into the document's warnings, with the segment as every mapper warning has it. validate_document does not build the
//! tree yet (ADR 0008, decision 10).
void ReportTree(EdiCtx &ctx, const PointerTree &tree, std::vector<Diagnostic> &warnings) {
	for (auto &d : tree.diagnostics) {
		static const std::string prefix = "segment ";
		if (d.location.compare(0, prefix.size(), prefix) == 0) {
			ctx.Warn(std::stoul(d.location.substr(prefix.size())), d.message, d.rule.c_str(), d.severity, d.kind);
		} else {
			AddEdiDiagnostic(warnings, d);
		}
	}
}

std::string SplitText(const DespatchLine &l, const std::string &what, const std::string &source = std::string()) {
	auto qty = l.quantity.empty() ? std::string("line ") + l.id + " has no quantity and"
	                              : "the quantity " + l.quantity + source + " of line " + l.id;
	return qty + " cannot be split over " + what + " " + Listed(l.package_ids) +
	       ": package_id is empty and package_ids lists them" + (l.quantity.empty() ? "" : ", the quantity is kept once");
}

//! A mark of a package: an SSCC (when the qualifier says so and the value is one) or another mark. `warn(severity,
//! text)` reports what was changed or is wrong.
template <class Warn>
void AddMark(Package &p, const std::string &scheme, const std::string &value, bool sscc, Warn warn) {
	if (value.empty()) {
		return;
	}
	if (sscc) {
		auto r = NormaliseSscc(value);
		if (r.is_sscc) {
			if (r.stripped_ai) {
				warn(Severity::Info, "'" + value + "' has 20 digits and starts with the application identifier 00: read as "
				                                    "the SSCC " + r.sscc);
			}
			if (!r.check_ok) {
				warn(Severity::Warning, "the SSCC " + r.sscc + " has a wrong GS1 check digit (it should be " +
				                            std::string(1, CheckDigit(std::string_view(r.sscc).substr(0, 17))) +
				                            "); it is kept as written");
			}
			p.ssccs.push_back(r.sscc);
			return;
		}
	}
	p.other_marks.push_back({scheme, value});
}


//! The segments `tag` of `group` and of its groups, added to `out`.
void InGroup(const EdiGroup &group, const EdiMessage &m, const char *tag, std::vector<size_t> &out) {
	auto own = group.Segments(m, tag);
	out.insert(out.end(), own.begin(), own.end());
	for (auto &c : group.children) {
		InGroup(c, m, tag, out);
	}
}

//! The segments `tag` of `group` itself and of the groups it opens with one of `loops`, in file order.
std::vector<size_t> WithLoops(const EdiGroup &group, const EdiMessage &m, const char *tag,
                              std::initializer_list<const char *> loops) {
	auto out = group.Segments(m, tag);
	for (auto loop : loops) {
		for (auto *g : group.Children(loop)) {
			InGroup(*g, m, tag, out);
		}
	}
	std::sort(out.begin(), out.end());
	return out;
}


// ---- lots, serials and their dates: one rule for DESADV and 856 -----------------------------------------------------

//! No lot, serial or date is this long. A longer text stays where it is written: copying it to every other instance would
//! cost their product.
constexpr size_t kMaxSharedValue = 100;

//! The lot, serial and dates of one instance, each with the segment it is from.
struct Unit {
	enum Field { LOT, SERIAL, EXPIRY, BEST_BEFORE, FIELDS };
	std::string value[FIELDS];
	size_t at[FIELDS] = {kNone, kNone, kNone, kNone};

	void Set(Field f, std::string v, size_t segment) {
		if (!v.empty()) {
			value[f] = std::move(v);
			at[f] = segment;
		}
	}
	bool HasDate() const {
		return !value[EXPIRY].empty() || !value[BEST_BEFORE].empty();
	}
	//! Takes what this one does not have from `other`. A segment is marked as read only if its value is kept.
	void Fill(const Unit &other, EdiCtx &ctx) {
		for (int f = 0; f < FIELDS; f++) {
			if (other.value[f].empty() || other.value[f].size() > kMaxSharedValue) {
				continue;
			}
			if (value[f].empty()) {
				Set(Field(f), other.value[f], other.at[f]);
			}
			if (value[f] == other.value[f]) {
				ctx.Use(other.at[f]);
			}
		}
	}
};

//! What one place names: the line or item itself, or one of its labels (PCI, CLD).
struct UnitPlace {
	std::vector<Unit> ids; // the identifiers in file order, one per instance
	Unit dates;
	std::vector<size_t> repeats; // segments that name the current lot once more

	//! A lot joins the current instance if that has none, else it starts a new one; a serial joins if the current one
	//! has no serial, else it starts a new one with the same lot.
	void AddId(Unit::Field f, std::string v, size_t segment) {
		if (v.empty()) {
			return;
		}
		if (f == Unit::LOT && !ids.empty() && ids.back().value[f] == v) {
			repeats.push_back(segment);
			return;
		}
		if (ids.empty() || !ids.back().value[f].empty()) {
			Unit next;
			if (f == Unit::SERIAL && !ids.empty() && ids.back().value[Unit::LOT].size() <= kMaxSharedValue) {
				next.Set(Unit::LOT, ids.back().value[Unit::LOT], ids.back().at[Unit::LOT]);
			}
			ids.push_back(std::move(next));
		}
		ids.back().Set(f, std::move(v), segment);
	}
};

//! If the identifiers of a place name exactly one lot, every instance of it has it; the place's dates go to each.
void Complete(UnitPlace &place, EdiCtx &ctx) {
	Unit lot;
	bool several = false;
	for (auto &u : place.ids) {
		auto &v = u.value[Unit::LOT];
		if (!v.empty()) {
			several = several || (!lot.value[Unit::LOT].empty() && lot.value[Unit::LOT] != v);
			lot.Set(Unit::LOT, v, u.at[Unit::LOT]);
		}
	}
	for (auto &u : place.ids) {
		if (!several) {
			u.Fill(lot, ctx);
		}
		u.Fill(place.dates, ctx);
	}
}

//! The instances of the line's own identifiers together with those of its labels, in one pass over each (a hostile file
//! has many of both). A label that agrees with the line's identifiers or adds to them is merged with them; one that
//! names another lot or serial than the line's own is left out, and so reported as not carried.
std::vector<Unit> MergeLabels(const std::vector<Unit> &own, const std::vector<UnitPlace> &labels, EdiCtx &ctx) {
	std::unordered_map<std::string, size_t> serials;
	std::unordered_map<std::string, std::vector<size_t>> lots;
	for (size_t k = 0; k < own.size(); k++) {
		if (!own[k].value[Unit::SERIAL].empty()) {
			serials.emplace(own[k].value[Unit::SERIAL], k);
		}
		if (!own[k].value[Unit::LOT].empty()) {
			lots[own[k].value[Unit::LOT]].push_back(k);
		}
	}
	std::set<std::string> label_lots; // of the labels that name no serial
	for (auto &label : labels) {
		for (auto &l : label.ids) {
			if (l.value[Unit::SERIAL].empty()) {
				label_lots.insert(l.value[Unit::LOT]);
			}
		}
	}

	std::vector<std::vector<Unit>> merged(own.size()); // what stands for own[k]
	std::vector<Unit> added;                           // the labels' instances that stand for no own one
	std::set<std::string> taken;                       // lots whose own instances a label has filled
	// the label's fields first, what it does not have from the line's own
	auto with = [&](size_t k, Unit u) {
		u.Fill(own[k], ctx);
		merged[k].push_back(std::move(u));
	};
	// an instance beside the line's own ones, filled from `partner` where the label can only mean that one
	auto add = [&](Unit u, size_t partner) {
		if (partner != kNone) {
			u.Fill(own[partner], ctx);
		}
		added.push_back(std::move(u));
	};
	for (auto &label : labels) {
		for (auto &l : label.ids) {
			auto &lot = l.value[Unit::LOT];
			auto &serial = l.value[Unit::SERIAL];
			if (!lot.empty() && !lots.empty() && !lots.count(lot)) {
				continue; // another lot than the line's own
			}
			if (!serial.empty()) {
				auto same = serials.find(serial);
				if (same != serials.end()) {
					auto &mine = own[same->second].value[Unit::LOT];
					if (lot.empty() || mine.empty() || lot == mine) {
						with(same->second, l);
					}
				} else if (serials.empty()) { // the line names lots only: the label adds a serial to one
					auto partner = !lot.empty()      ? lots[lot].front()
					               : lots.size() == 1 ? lots.begin()->second.front()
					                                  : kNone;
					if (partner != kNone) {
						with(partner, l);
					} else {
						add(l, kNone);
					}
				}
			} else if (!lots.empty()) {
				auto &group = lots[lot];
				if (taken.insert(lot).second) {
					for (auto k : group) {
						with(k, l);
					}
				} else {
					add(l, group.size() == 1 ? group[0] : kNone);
				}
			} else if (own.size() == 1 || label_lots.size() == 1) { // the line names serials only
				if (taken.insert(lot).second) {
					for (size_t k = 0; k < own.size(); k++) {
						with(k, l);
					}
				} else {
					add(l, own.size() == 1 ? 0 : kNone);
				}
			} else {
				add(l, kNone);
			}
		}
	}

	std::vector<Unit> out;
	for (size_t k = 0; k < own.size(); k++) {
		if (merged[k].empty()) {
			out.push_back(own[k]);
		}
		out.insert(out.end(), merged[k].begin(), merged[k].end());
	}
	out.insert(out.end(), added.begin(), added.end());
	return out;
}

//! The instances of a line or item from what it says itself (`own`) and its labels. Equal instances are one.
void ReadInstances(EdiCtx &ctx, UnitPlace own, std::vector<UnitPlace> labels, std::vector<ItemInstance> &out) {
	Complete(own, ctx);
	for (auto &label : labels) {
		Complete(label, ctx);
	}
	auto use = [&](const std::vector<size_t> &segments) {
		for (auto s : segments) {
			ctx.Use(s);
		}
	};
	use(own.repeats);
	std::vector<Unit> units;
	if (!own.ids.empty()) {
		units = MergeLabels(own.ids, labels, ctx);
	} else {
		for (auto &label : labels) {
			units.insert(units.end(), label.ids.begin(), label.ids.end());
			use(label.repeats);
		}
	}
	if (units.empty() && own.dates.HasDate()) {
		units.push_back(own.dates);
	}
	// a label with only a date: of the only instance, or one of its own when there is none
	for (auto &label : labels) {
		if (!label.ids.empty() || !label.dates.HasDate()) {
			continue;
		}
		if (units.empty()) {
			units.push_back(label.dates);
		} else if (units.size() == 1) {
			units[0].Fill(label.dates, ctx);
		}
	}
	std::set<std::array<std::string, Unit::FIELDS>> seen;
	for (auto &u : units) {
		u.Fill(own.dates, ctx); // a date of the line is that of every instance that has none
		for (int f = 0; f < Unit::FIELDS; f++) {
			if (!u.value[f].empty()) {
				ctx.Use(u.at[f]);
			}
		}
		std::array<std::string, Unit::FIELDS> key;
		std::copy(u.value, u.value + Unit::FIELDS, key.begin());
		if (seen.insert(key).second) {
			ItemInstance item;
			item.lot = u.value[Unit::LOT];
			item.serial = u.value[Unit::SERIAL];
			item.expiry_date = u.value[Unit::EXPIRY];
			item.best_before_date = u.value[Unit::BEST_BEFORE];
			out.push_back(std::move(item));
		}
	}
}
} // namespace

// ---- X12 856 ------------------------------------------------------------------------------------------------------

namespace {

bool IsPack(std::string_view level) {
	return level == "T" || level == "P";
}

} // namespace

DespatchAdvice MapX12Ship856(const EdiInterchange &ic, const EdiMessage &m, std::vector<Diagnostic> &warnings) {
	EdiCtx ctx(m, '.', true, warnings);
	DespatchAdvice d;
	FillEnvelope(ic, d.envelope);
	d.specification_id = EdiSpecificationId(m);
	auto tree = BuildGroups(m, X12ShipNoticeGroups());

	for (auto i : tree.Segments(m, "BSN")) {
		auto s = ctx.Use(i);
		Take(d.type_code, std::string(s.Get(0)), ctx, i, "the purpose code");
		Take(d.number, std::string(s.Get(1)), ctx, i, "the shipment identification");
		Take(d.issue_date, X12Date(s.Get(2)), ctx, i, "the shipment date");
		Take(d.issue_time, X12Time(s.Get(3)), ctx, i, "the shipment time");
		d.shipment.id = d.number;
	}

	// the shipment and order levels carry the header; the segments before the first HL are read the same way. A level's
	// own DTM and REF are read before those of its vessel (V1) and load detail (CLD) loops, which only fill what is left
	RoleParties roles;
	std::vector<size_t> own_dates, vessel_dates, own_refs, load_refs;
	auto gather = [&](const EdiGroup &g) {
		auto add = [](std::vector<size_t> &to, const std::vector<size_t> &from) {
			to.insert(to.end(), from.begin(), from.end());
		};
		add(own_dates, g.Segments(m, "DTM"));
		add(own_refs, g.Segments(m, "REF"));
		for (auto *v : g.Children("V1")) {
			add(vessel_dates, v->Segments(m, "DTM"));
		}
		for (auto *c : g.Children("CLD")) {
			add(load_refs, c->Segments(m, "REF"));
		}
	};
	auto read_date = [&](size_t i) {
		auto s = ctx.Use(i);
		auto q = s.Get(0);
		if (q == "011") {
			Take(d.shipment.despatch_date, X12Date(s.Get(1)), ctx, i, "the despatch date");
		} else if (q == "017") {
			auto date = X12Date(s.Get(1));
			Take(d.shipment.estimated_delivery.start_date, date, ctx, i, "the estimated delivery date");
			d.shipment.estimated_delivery.end_date = d.shipment.estimated_delivery.start_date;
		} else if (q != "036") { // an expiry date belongs to the item level
			d.document_references.push_back({std::string(q), std::string(), X12Date(s.Get(1))});
		}
	};
	auto read_reference = [&](size_t i, bool own) {
		auto s = ctx.msg.Seg(i);
		auto q = s.Get(0);
		if (q != "BM" && q != "CN") {
			return;
		}
		auto &field = q == "BM" ? d.shipment.bill_of_lading : d.shipment.tracking_id;
		if (own || field.empty()) {
			ctx.Use(i);
			Take(field, std::string(s.Get(1)), ctx, i, q == "BM" ? "the bill of lading" : "the carrier's reference");
		}
	};
	gather(tree);
	own_refs.clear(); // the heading has no REF: one before the first HL is not read
	load_refs.clear();

	std::vector<const EdiGroup *> hls = tree.Children("HL");
	auto id_of = [&](const EdiGroup &g) { return std::string(m.Seg(g.trigger()).Get(0)); };
	auto parent_of = [&](const EdiGroup &g) { return std::string(m.Seg(g.trigger()).Get(1)); };
	auto ptree = BuildPointerTree(hls, id_of, parent_of, PointerLimits());
	ReportTree(ctx, ptree, warnings);
	const size_t n = ptree.nodes.size();

	PackageSet packages(d.packages);
	std::vector<std::string> level(n);
	std::vector<size_t> pack_above(n, kNone); // nearest package strictly above, as a node index
	std::vector<std::string> package_id(n);
	std::vector<std::string> order_ref(n); // PRF01 of the node or of its nearest ancestor that has one
	std::unordered_set<std::string> distinct_orders;
	std::unordered_set<std::string> warned_units;

	// pass 1: the shipment and order headers, the packages, the order references
	for (size_t i = 0; i < n; i++) {
		auto &node = ptree.nodes[i];
		auto &g = *node.group;
		auto hl = ctx.Use(g.trigger());
		level[i] = std::string(hl.Get(2));
		package_id[i] = std::string(hl.Get(0));
		if (node.parent != kPointerRoot) {
			order_ref[i] = order_ref[node.parent];
			pack_above[i] = IsPack(level[node.parent]) ? node.parent : pack_above[node.parent];
		}
		for (auto p : g.Segments(m, "PRF")) {
			auto s = ctx.Use(p);
			order_ref[i] = std::string(s.Get(0));
			if (!order_ref[i].empty()) {
				distinct_orders.insert(order_ref[i]);
			}
		}
		if (level[i] == "S" || level[i] == "O") {
			gather(g);
			for (auto t : g.Segments(m, "TD1")) {
				auto s = ctx.Use(t);
				Take(d.shipment.handling_unit_count, std::string(s.Get(1)), ctx, t, "the lading quantity");
				if (s.Get(5) == "G") {
					Take(d.shipment.gross_weight, ctx.Number(t, s.Get(6)), ctx, t, "the gross weight");
					Take(d.shipment.gross_weight_unit, std::string(s.Get(7)), ctx, t, "the weight unit");
				}
			}
			for (auto t : g.Segments(m, "TD3")) {
				Take(d.shipment.transport_id, std::string(ctx.Use(t).Get(2)), ctx, t, "the equipment number");
			}
			for (auto t : g.Segments(m, "TD5")) {
				auto s = ctx.Use(t);
				Take(d.shipment.carrier_id, std::string(s.Get(2)), ctx, t, "the carrier");
				Take(d.shipment.transport_mode, std::string(s.Get(3)), ctx, t, "the transport mode");
				Take(d.shipment.carrier_name, std::string(s.Get(4)), ctx, t, "the routing");
			}
			for (auto t : g.Segments(m, "MEA")) {
				auto s = ctx.msg.Seg(t);
				if (s.Get(0) == "PD" && s.Get(1) == "G") {
					ctx.Use(t);
					Take(d.shipment.gross_weight, ctx.Number(t, s.Get(2)), ctx, t, "the gross weight");
					Take(d.shipment.gross_weight_unit, std::string(s.Get(3)), ctx, t, "the weight unit");
				}
			}
			for (auto *n1 : g.Children("N1")) {
				Party p;
				ReadX12Party(*n1, ctx, p);
				roles.Add(std::string(m.Seg(n1->trigger()).Get(0)), std::move(p));
			}
		} else if (IsPack(level[i])) {
			Package pk;
			pk.id = package_id[i];
			pk.level_code = level[i];
			if (pack_above[i] != kNone) {
				pk.parent_id = package_id[pack_above[i]];
			}
			for (auto t : g.Segments(m, "TD1")) {
				auto s = ctx.Use(t);
				if (pk.type_code.empty()) {
					pk.type_code = std::string(s.Get(0));
					pk.count = std::string(s.Get(1));
				}
				if (s.Get(5) == "G" && pk.gross_weight.empty()) {
					pk.gross_weight = ctx.Number(t, s.Get(6));
					pk.gross_weight_unit = std::string(s.Get(7));
				}
			}
			for (auto t : g.Segments(m, "MEA")) {
				auto s = ctx.msg.Seg(t);
				if (s.Get(0) == "PD" && s.Get(1) == "G" && pk.gross_weight.empty()) {
					ctx.Use(t);
					pk.gross_weight = ctx.Number(t, s.Get(2));
					pk.gross_weight_unit = std::string(s.Get(3));
				}
			}
			for (auto t : g.Segments(m, "MAN")) {
				auto s = ctx.Use(t);
				std::string q(s.Get(0));
				AddMark(pk, q, std::string(s.Get(1)), q == "GM",
				        [&](Severity sev, const std::string &text) { ctx.Warn(t, text, "map.value", sev); });
			}
			packages.Add(std::move(pk));
		}
	}

	for (auto i : own_dates) {
		read_date(i);
	}
	const bool own_despatch = !d.shipment.despatch_date.empty();
	const bool own_delivery = !d.shipment.estimated_delivery.start_date.empty();
	for (auto i : vessel_dates) {
		auto q = m.Seg(i).Get(0);
		if (!((q == "011" && own_despatch) || (q == "017" && own_delivery))) {
			read_date(i);
		}
	}
	for (auto i : own_refs) {
		read_reference(i, true);
	}
	for (auto i : load_refs) {
		read_reference(i, false);
	}

	// parties: the first of each role; the supplier is the ship-from party when no N1 SU is sent
	roles.Take({"SU", "SE", "MF"}, d.supplier);
	if (d.supplier.empty()) { // no N1 SU: the ship-from party supplies (lailarallc sends only N1 SF)
		if (auto *sf = roles.Peek("SF")) {
			d.supplier = *sf;
		}
	}
	roles.Take({"SF"}, d.ship_from);
	roles.Take({"ST"}, d.customer);
	roles.Take({"BY"}, d.buyer);
	roles.Rest(d.other_parties);
	if (distinct_orders.size() == 1) {
		d.order_reference = *distinct_orders.begin();
	}

	// pass 2: the item HLs
	size_t repeatable = 100000; // instances that may be repeated over packs, for the whole message
	bool said_too_many = false;
	for (size_t i = 0; i < n; i++) {
		if (level[i] != "I") {
			continue;
		}
		auto &g = *ptree.nodes[i].group;
		DespatchLine base;
		std::string lin_order;
		size_t qty_at = g.trigger();
		auto lins = g.Segments(m, "LIN");
		if (!lins.empty()) {
			auto s = ctx.Use(lins[0]);
			base.order_line_id = std::string(s.Get(0));
			ReadX12ItemPairs(s, 1, base.item, &lin_order);
		}
		for (auto t : g.Segments(m, "PID")) {
			auto s = ctx.Use(t);
			auto text = std::string(s.Get(4));
			if (std::string(s.Get(0)) != "F") {
				continue;
			}
			if (base.item.name.empty()) {
				base.item.name = text;
			} else {
				base.item.description = Join({base.item.description, text});
			}
		}
		base.order_reference = !order_ref[i].empty() ? order_ref[i] : lin_order;
		// the item's own lots are in LIN and REF*LT, its expiry in DTM 036 (else that of its V1); a lot of a load detail
		// (CLD) is a label of it
		UnitPlace own;
		for (size_t e = 1; !lins.empty() && e < ctx.msg.Seg(lins[0]).ElementCount(); e += 2) {
			if (ctx.msg.Seg(lins[0]).Get(e) == "LT") {
				own.AddId(Unit::LOT, std::string(ctx.msg.Seg(lins[0]).Get(e + 1)), lins[0]);
			}
		}
		auto lots = [&](const std::vector<size_t> &refs, UnitPlace &into) {
			for (auto t : refs) {
				auto s = ctx.msg.Seg(t);
				if (s.Get(0) == "LT") {
					into.AddId(Unit::LOT, std::string(s.Get(1)), t);
				}
			}
		};
		lots(g.Segments(m, "REF"), own);
		auto expiry = [&](const std::vector<size_t> &dates) {
			for (auto t : dates) {
				auto s = ctx.msg.Seg(t);
				if (s.Get(0) == "036") {
					own.dates.Set(Unit::EXPIRY, X12Date(s.Get(1)), t);
				}
			}
		};
		expiry(g.Segments(m, "DTM"));
		if (!own.dates.HasDate()) {
			for (auto *v : g.Children("V1")) {
				expiry(v->Segments(m, "DTM"));
			}
		}
		std::vector<UnitPlace> loads;
		for (auto *cld : g.Children("CLD")) {
			UnitPlace load;
			lots(cld->Segments(m, "REF"), load);
			loads.push_back(std::move(load));
		}
		ReadInstances(ctx, std::move(own), std::move(loads), base.instances);
		auto sn1 = g.Segments(m, "SN1");
		auto read_sn1 = [&](size_t t, DespatchLine &l) {
			auto s = ctx.Use(t);
			qty_at = t;
			l.quantity = ctx.Number(t, s.Get(1));
			X12MappedUnit(ctx, t, std::string(s.Get(2)), l.unit, l.unit_source, warned_units);
			l.ordered_quantity = ctx.Number(t, s.Get(4));
			if (l.id.empty()) {
				l.id = std::string(s.Get(0));
			}
		};
		if (!sn1.empty()) {
			read_sn1(sn1[0], base);
		}

		// the packs below this item: the first pack on every branch
		std::vector<size_t> below, stack(ptree.nodes[i].children.rbegin(), ptree.nodes[i].children.rend());
		while (!stack.empty()) {
			auto k = stack.back();
			stack.pop_back();
			if (IsPack(level[k])) {
				below.push_back(k);
			} else {
				for (auto it = ptree.nodes[k].children.rbegin(); it != ptree.nodes[k].children.rend(); it++) {
					stack.push_back(*it);
				}
			}
		}
		auto add_line = [&](DespatchLine l, const std::vector<std::string> &candidates, size_t at,
		                    const std::string &source = std::string()) {
			if (l.id.empty()) {
				l.id = std::to_string(d.lines.size() + 1);
			}
			if (packages.Assign(l, candidates)) {
				ctx.Warn(at, SplitText(l, "the packages", source), "map.value");
			}
			d.lines.push_back(std::move(l));
		};
		bool split_known = !below.empty();
		for (auto k : below) {
			auto pack_sn1 = ptree.nodes[k].group->Segments(m, "SN1");
			split_known = split_known && !pack_sn1.empty() && ctx.msg.Seg(pack_sn1[0]).Has(1);
		}
		// decision 8: the packs' SN1 must add up to the item's SN1 (same unit); otherwise the item's quantity is kept
		// once with the split unknown, and map.totals names both numbers (user decision 2026-12-16)
		if (split_known && !base.quantity.empty()) {
			Decimal item, sum;
			bool comparable = Decimal::Parse(base.quantity, item);
			for (auto k : below) {
				auto ps = ctx.msg.Seg(ptree.nodes[k].group->Segments(m, "SN1")[0]);
				Decimal q;
				auto unit = std::string(ps.Get(2));
				comparable = comparable && Decimal::Parse(ctx.Number(kNone, ps.Get(1)), q) &&
				             (unit.empty() || unit == base.unit_source);
				sum = sum + q;
			}
			if (!comparable || item != sum) {
				std::vector<std::string> candidates;
				for (auto k : below) {
					ctx.Use(ptree.nodes[k].group->Segments(m, "SN1")[0]);
					candidates.push_back(package_id[k]);
				}
				ctx.Warn(qty_at,
				         "the item's SN1 says " + base.quantity + " " + base.unit_source + " but the SN1 of its packs " +
				             Listed(candidates) + " add up to " + (comparable ? sum.ToString() : "a different quantity") +
				             ": the item's quantity is kept once and the split is unknown",
				         "map.totals");
				add_line(base, candidates, qty_at);
				continue;
			}
		}
		if (split_known) {
			// every pack's line repeats the item's lots: items x lots x packs would grow far beyond the file
			if (below.size() > 1 && !base.instances.empty()) {
				if (base.instances.size() <= repeatable / below.size()) {
					repeatable -= base.instances.size() * below.size();
				} else {
					if (!said_too_many) {
						ctx.Warn(qty_at,
						         "the message has too many lots to repeat them on the line of every pack: instances is "
						         "empty here and may be on later items",
						         "map.value");
						said_too_many = true;
					}
					base.instances.clear();
				}
			}
			for (auto k : below) {
				DespatchLine l = base;
				l.id.clear();
				auto pack_sn1 = ptree.nodes[k].group->Segments(m, "SN1");
				std::string item_unit = l.unit, item_source = l.unit_source;
				read_sn1(pack_sn1[0], l);
				if (l.unit.empty()) {
					l.unit = item_unit;
					l.unit_source = item_source;
				}
				l.ordered_quantity.clear();
				add_line(std::move(l), {package_id[k]}, pack_sn1[0]);
			}
		} else if (!below.empty()) {
			std::vector<std::string> candidates;
			std::string source;
			Decimal sum;
			bool summed = base.quantity.empty();
			for (auto k : below) {
				candidates.push_back(package_id[k]);
				auto pack_sn1 = ptree.nodes[k].group->Segments(m, "SN1");
				if (base.quantity.empty() && !pack_sn1.empty()) { // no item SN1: the packs that have one count
					auto ps = ctx.Use(pack_sn1[0]);
					Decimal q;
					summed = summed && Decimal::Parse(ctx.Number(pack_sn1[0], ps.Get(1)), q);
					sum = sum + q;
					if (base.unit_source.empty()) {
						X12MappedUnit(ctx, pack_sn1[0], std::string(ps.Get(2)), base.unit, base.unit_source, warned_units);
					}
					source = " (the sum of the packs' SN1; the item has no SN1)";
				}
			}
			if (!source.empty() && summed) {
				base.quantity = sum.ToString();
			}
			add_line(base, candidates, qty_at, source);
		} else {
			std::vector<std::string> candidates;
			if (pack_above[i] != kNone) {
				candidates.push_back(package_id[pack_above[i]]);
			}
			add_line(base, candidates, qty_at);
		}
	}
	packages.Finish();
	ctx.ReportBadDates();
	ctx.ReportNotCarried("despatch advice");
	return d;
}

// ---- EDIFACT DESADV -----------------------------------------------------------------------------------------------

namespace {

//! The line's QTY `qualifier`. Its own; else that of its packages (SGP), else of its labels (PCI), the first of each
//! (ReadQuantityParts). Never that of its dangerous goods (DGS).
void ReadDesadvQuantity(const EdiGroup &lin, EdiCtx &ctx, const char *qualifier, std::string &value, std::string *unit) {
	auto wanted = [&](size_t i) { return ctx.msg.Seg(i).Get(0, 0) == qualifier; };
	for (auto i : lin.Segments(ctx.msg, "QTY")) {
		if (wanted(i) && value.empty()) {
			auto q = ctx.Use(i);
			value = ctx.Number(i, q.Get(0, 1));
			if (unit) {
				*unit = std::string(q.Get(0, 2));
			}
		}
	}
	if (!value.empty()) {
		return;
	}
	std::vector<size_t> parts;
	for (auto loop : {"SGP", "PCI"}) {
		for (auto *g : lin.Children(loop)) {
			auto quantities = g->Segments(ctx.msg, "QTY");
			auto found = std::find_if(quantities.begin(), quantities.end(), wanted);
			if (found != quantities.end()) {
				parts.push_back(*found);
			}
		}
		if (!parts.empty()) {
			break;
		}
	}
	if (!parts.empty()) {
		ReadQuantityParts(ctx, parts, value, unit);
	}
}

//! The identifiers (GIN+BN serials, GIN+BX lots) and dates one group of segments names.
UnitPlace ReadDesadvPlace(const EdiCtx &ctx, const std::vector<size_t> &gins, const std::vector<size_t> &dates) {
	UnitPlace out;
	for (auto i : gins) {
		auto s = ctx.msg.Seg(i);
		auto q = s.Get(0);
		if (q != "BX" && q != "BN") {
			continue;
		}
		for (size_t e = 1; e < s.ElementCount() && e <= 5; e++) {
			out.AddId(q == "BX" ? Unit::LOT : Unit::SERIAL, std::string(s.Get(e, 0)), i);
		}
	}
	for (auto i : dates) {
		auto s = ctx.msg.Seg(i);
		if (s.Get(0, 0) == "36" || s.Get(0, 0) == "361") {
			out.dates.Set(s.Get(0, 0) == "36" ? Unit::EXPIRY : Unit::BEST_BEFORE, EdiDate(s.Get(0, 1), s.Get(0, 2)), i);
		}
	}
	return out;
}

//! The line's own GIN and DTM and those of each of its labels (PCI).
void ReadDesadvInstances(const EdiGroup &lin, EdiCtx &ctx, std::vector<ItemInstance> &out) {
	auto own = ReadDesadvPlace(ctx, lin.Segments(ctx.msg, "GIN"), WithLoops(lin, ctx.msg, "DTM", {"QVR"}));
	std::vector<UnitPlace> labels;
	for (auto *pci : lin.Children("PCI")) {
		std::vector<size_t> gins;
		InGroup(*pci, ctx.msg, "GIN", gins);
		std::sort(gins.begin(), gins.end());
		labels.push_back(ReadDesadvPlace(ctx, gins, pci->Segments(ctx.msg, "DTM")));
	}
	ReadInstances(ctx, std::move(own), std::move(labels), out);
}

} // namespace

DespatchAdvice MapEdifactDesadv(const EdiInterchange &ic, const EdiMessage &m, std::vector<Diagnostic> &warnings) {
	EdiCtx ctx(m, ic.separators.decimal_mark, false, warnings);
	DespatchAdvice d;
	FillEnvelope(ic, d.envelope);
	d.specification_id = EdiSpecificationId(m);
	auto tree = BuildGroups(m, DesadvGroups());

	for (auto i : tree.Segments(m, "BGM")) {
		auto s = ctx.Use(i);
		Take(d.type_code, std::string(s.Get(0, 0)), ctx, i, "the document type");
		Take(d.number, std::string(s.Get(1, 0)), ctx, i, "the despatch advice number");
		d.shipment.id = d.number;
	}
	for (auto i : tree.Segments(m, "DTM")) {
		auto s = ctx.Use(i);
		auto q = s.Get(0, 0), value = s.Get(0, 1), format = s.Get(0, 2);
		auto date = EdiDate(value, format);
		if (q == "137") {
			Take(d.issue_date, date, ctx, i, "the document date");
			Take(d.issue_time, EdiTime(value, format), ctx, i, "the document time");
		} else if (q == "11") {
			Take(d.shipment.despatch_date, date, ctx, i, "the despatch date");
		} else if (q == "17") {
			Take(d.shipment.estimated_delivery.start_date, date, ctx, i, "the estimated delivery date");
		} else if (q == "132") {
			Take(d.shipment.estimated_delivery.end_date, date, ctx, i, "the estimated arrival date");
		} else {
			d.document_references.push_back({std::string(q), std::string(), date});
		}
	}
	if (d.shipment.estimated_delivery.end_date.empty()) {
		d.shipment.estimated_delivery.end_date = d.shipment.estimated_delivery.start_date;
	} else if (d.shipment.estimated_delivery.start_date.empty()) {
		d.shipment.estimated_delivery.start_date = d.shipment.estimated_delivery.end_date;
	}
	// a text of the terms of delivery (TOD) is a note of the despatch advice; one of equipment (EQD) is not
	for (auto i : WithLoops(tree, m, "FTX", {"TOD"})) {
		d.notes.push_back(EdiNote(ctx.Use(i)));
	}
	for (auto i : tree.Segments(m, "MEA")) {
		auto s = ctx.msg.Seg(i);
		if (s.Get(1, 0) == "AAB") {
			ctx.Use(i);
			Take(d.shipment.gross_weight, ctx.Number(i, s.Get(2, 1)), ctx, i, "the gross weight");
			Take(d.shipment.gross_weight_unit, std::string(s.Get(2, 0)), ctx, i, "the weight unit");
		}
	}
	for (auto i : tree.Segments(m, "CNT")) {
		auto s = ctx.msg.Seg(i);
		if (s.Get(0, 0) == "11") { // total number of packages
			ctx.Use(i);
			Take(d.shipment.handling_unit_count, std::string(s.Get(0, 1)), ctx, i, "the number of packages");
		}
	}
	for (auto *r : tree.Children("RFF")) {
		auto s = ctx.msg.Seg(r->trigger());
		auto q = s.Get(0, 0);
		std::string v(s.Get(0, 1));
		if (q == "ON") {
			ctx.Use(r->trigger());
			Take(d.order_reference, v, ctx, r->trigger(), "the order reference");
		} else if (q == "BM") {
			ctx.Use(r->trigger());
			Take(d.shipment.bill_of_lading, v, ctx, r->trigger(), "the bill of lading");
		} else if (q == "CN") {
			ctx.Use(r->trigger());
			Take(d.shipment.tracking_id, v, ctx, r->trigger(), "the carrier's reference");
		} else {
			ctx.Use(r->trigger());
			Reference ref {std::string(q), v, std::string()};
			for (auto t : r->Segments(m, "DTM")) {
				auto ds = ctx.Use(t);
				ref.date = EdiDate(ds.Get(0, 1), ds.Get(0, 2));
			}
			d.document_references.push_back(std::move(ref));
		}
	}
	RoleParties roles;
	for (auto *n : tree.Children("NAD")) {
		Party p;
		ReadParty(*n, ctx, p);
		roles.Add(std::string(m.Seg(n->trigger()).Get(0, 0)), std::move(p));
	}
	roles.Take({"SU", "CZ"}, d.supplier);
	roles.Take({"DP", "CN", "ST"}, d.customer);
	roles.Take({"BY"}, d.buyer);
	roles.Take({"SF"}, d.ship_from);
	roles.Rest(d.other_parties);
	for (auto *t : tree.Children("TDT")) {
		auto s = ctx.Use(t->trigger());
		if (s.Get(0, 0) != "20" && !d.shipment.transport_id.empty()) {
			continue;
		}
		Take(d.shipment.transport_id, std::string(s.Get(1, 0)), ctx, t->trigger(), "the conveyance reference");
		Take(d.shipment.transport_mode, std::string(s.Get(2, 0)), ctx, t->trigger(), "the transport mode");
		Take(d.shipment.carrier_id, std::string(s.Get(4, 0)), ctx, t->trigger(), "the carrier");
		Take(d.shipment.carrier_name, std::string(s.Get(4, 3)), ctx, t->trigger(), "the carrier name");
	}

	// the CPS tree
	auto cps = tree.Children("CPS");
	auto ptree = BuildPointerTree(
	    cps, [&](const EdiGroup &g) { return std::string(m.Seg(g.trigger()).Get(0)); },
	    [&](const EdiGroup &g) { return std::string(m.Seg(g.trigger()).Get(1)); }, [] {
		    PointerLimits l;
		    l.rule = "edi.structure.cps_parent";
		    return l;
	    }());
	ReportTree(ctx, ptree, warnings);
	PackageSet packages(d.packages);
	std::vector<std::vector<std::string>> effective(ptree.nodes.size()); // the packages a CPS stands for
	auto read_line = [&](const EdiGroup &lin, const std::vector<std::string> &candidates) {
		DespatchLine l;
		ReadEdifactItem(lin, ctx, l.item);
		l.id = std::string(ctx.msg.Seg(lin.trigger()).Get(0));
		ReadDesadvQuantity(lin, ctx, "12", l.quantity, &l.unit);
		l.unit_source = l.unit;
		ReadDesadvQuantity(lin, ctx, "21", l.ordered_quantity, nullptr);
		for (auto *qvr : lin.Children("QVR")) {
			auto q = ctx.Use(qvr->trigger());
			l.outstanding_quantity = ctx.Number(qvr->trigger(), q.Get(0, 0));
			l.outstanding_reason = std::string(q.Get(1, 0));
		}
		for (auto *r : lin.Children("RFF")) {
			auto rs = ctx.msg.Seg(r->trigger());
			if (rs.Get(0, 0) == "ON") {
				ctx.Use(r->trigger());
				l.order_reference = std::string(rs.Get(0, 1));
				l.order_line_id = std::string(rs.Get(0, 2));
			}
		}
		ReadDesadvInstances(lin, ctx, l.instances);
		// the texts of its dangerous goods and of its labels are about the line
		for (auto i : WithLoops(lin, m, "FTX", {"DGS", "PCI"})) {
			l.notes.push_back(EdiNote(ctx.Use(i)));
		}
		if (l.id.empty()) {
			l.id = std::to_string(d.lines.size() + 1);
		}
		if (packages.Assign(l, candidates)) {
			ctx.Warn(lin.trigger(), SplitText(l, "the packages of its CPS"), "map.value");
		}
		d.lines.push_back(std::move(l));
	};
	for (size_t i = 0; i < ptree.nodes.size(); i++) {
		auto &node = ptree.nodes[i];
		auto &g = *node.group;
		auto cs = ctx.Use(g.trigger());
		std::string cps_id(cs.Get(0));
		std::vector<std::string> parent_candidates;
		if (node.parent != kPointerRoot) {
			parent_candidates = effective[node.parent];
		}
		std::string parent_package;
		if (parent_candidates.size() == 1) {
			parent_package = parent_candidates[0];
		} else if (parent_candidates.size() > 1) {
			ctx.Warn(g.trigger(), "its parent CPS holds several packages, so the parent of CPS " + cps_id +
			                          " is not known: parent_id is empty");
		}
		auto pacs = g.Children("PAC");
		size_t k = 0;
		for (auto *pac : pacs) {
			k++;
			Package pk;
			pk.id = pacs.size() == 1 ? cps_id : cps_id + "." + std::to_string(k);
			pk.parent_id = parent_package;
			pk.level_code = std::string(cs.Get(2));
			auto ps = ctx.Use(pac->trigger());
			pk.count = std::string(ps.Get(0));
			pk.type_code = std::string(ps.Get(2, 0));
			for (auto t : pac->Segments(m, "MEA")) {
				auto s = ctx.msg.Seg(t);
				if (s.Get(1, 0) == "AAB" && pk.gross_weight.empty()) {
					ctx.Use(t);
					pk.gross_weight = ctx.Number(t, s.Get(2, 1));
					pk.gross_weight_unit = std::string(s.Get(2, 0));
				}
			}
			for (auto *pci : pac->Children("PCI")) {
				ctx.Use(pci->trigger());
			}
			for (auto t : WithLoops(*pac, m, "GIN", {"PCI"})) {
				auto s = ctx.Use(t);
				std::string q(s.Get(0));
				for (size_t e = 1; e < s.ElementCount() && e <= 5; e++) {
					AddMark(pk, q, std::string(s.Get(e, 0)), q == "BJ",
					        [&](Severity sev, const std::string &text) { ctx.Warn(t, text, "map.value", sev); });
				}
			}
			effective[i].push_back(pk.id);
			packages.Add(std::move(pk));
		}
		if (pacs.empty()) {
			effective[i] = parent_candidates; // structure only: the packages above stand for it
		}
		for (auto *lin : g.Children("LIN")) {
			read_line(*lin, effective[i]);
		}
	}
	for (auto *lin : tree.Children("LIN")) {
		read_line(*lin, {});
	}
	packages.Finish();
	ctx.ReportBadDates();
	ctx.ReportNotCarried("despatch advice");
	return d;
}

// ---- UBL DespatchAdvice -------------------------------------------------------------------------------------------

namespace {

using namespace ubl;

class UblDespatch {
public:
	UblDespatch(const XmlNode &root, std::vector<Diagnostic> &warnings)
	    : root_(root), warnings_(warnings), packages_(out_.packages) {
	}

	DespatchAdvice Run() {
		auto &d = out_;
		d.specification_id = Cbc(&root_, "CustomizationID");
		d.business_process = Cbc(&root_, "ProfileID");
		d.number = Cbc(&root_, "ID");
		d.issue_date = Cbc(&root_, "IssueDate");
		d.issue_time = Cbc(&root_, "IssueTime");
		d.type_code = Cbc(&root_, "DespatchAdviceTypeCode");
		for (auto *n : root_.children_named(ns::UBL_CBC, "Note")) {
			d.notes.push_back({std::string(), Txt(n)});
		}
		d.order_reference = Cbc(Cac(&root_, "OrderReference"), "ID");
		for (auto *r : CacAll(&root_, "AdditionalDocumentReference")) {
			d.document_references.push_back({Cbc(r, "DocumentTypeCode"), Cbc(r, "ID"), std::string()});
		}
		d.supplier = PartyOf(Cac(Cac(&root_, "DespatchSupplierParty"), "Party"));
		auto *customer = Cac(&root_, "DeliveryCustomerParty");
		d.customer = PartyOf(Cac(customer, "Party"));
		if (d.customer.contact.name.empty()) {
			auto *c = Cac(customer, "DeliveryContact");
			d.customer.contact = {Cbc(c, "Name"), Cbc(c, "Telephone"), Cbc(c, "ElectronicMail")};
		}
		d.buyer = PartyOf(Cac(Cac(&root_, "BuyerCustomerParty"), "Party"));
		auto originator = PartyOf(Cac(Cac(&root_, "OriginatorCustomerParty"), "Party"));
		if (!originator.empty()) {
			d.other_parties.push_back({"originator", originator});
		}
		auto seller = PartyOf(Cac(Cac(&root_, "SellerSupplierParty"), "Party"));
		if (!seller.empty()) {
			d.other_parties.push_back({"seller", seller});
		}
		auto *sh = Cac(&root_, "Shipment");
		if (sh != nullptr) {
			d.shipment.id = Cbc(sh, "ID");
			auto *gw = sh->child(ns::UBL_CBC, "GrossWeightMeasure");
			d.shipment.gross_weight = Txt(gw);
			d.shipment.gross_weight_unit = Attr(gw, "unitCode");
			d.shipment.handling_unit_count = Cbc(sh, "TotalTransportHandlingUnitQuantity");
			auto *cons = Cac(sh, "Consignment");
			if (cons != nullptr && !Cbc(cons, "ID").empty()) {
				d.document_references.push_back({"CN", Cbc(cons, "ID"), std::string()});
			}
			auto *carrier = Cac(cons, "CarrierParty");
			d.shipment.carrier_name = Cbc(Cac(carrier, "PartyName"), "Name");
			d.shipment.carrier_id = Cbc(Cac(carrier, "PartyIdentification"), "ID");
			d.shipment.transport_mode = Cbc(Cac(sh, "ShipmentStage"), "TransportModeCode");
			auto *del = Cac(sh, "Delivery");
			d.shipment.tracking_id = Cbc(del, "TrackingID");
			auto *period = Cac(del, "EstimatedDeliveryPeriod");
			d.shipment.estimated_delivery = {Cbc(period, "StartDate"), Cbc(period, "EndDate")};
			d.shipment.despatch_date = Cbc(Cac(del, "Despatch"), "ActualDespatchDate");
			auto *from = Cac(Cac(del, "Despatch"), "DespatchAddress");
			if (from != nullptr) {
				d.ship_from.address = AddressOf(from);
			}
			for (auto *thu : CacAll(sh, "TransportHandlingUnit")) {
				AddThu(thu);
			}
		}
		for (auto *dl : CacAll(&root_, "DespatchLine")) {
			Line(dl);
		}
		packages_.Finish();
		return std::move(out_);
	}

private:
	const XmlNode &root_;
	std::vector<Diagnostic> &warnings_;
	DespatchAdvice out_;
	PackageSet packages_;
	size_t no_id_ = 0;
	size_t line_no_ = 0;

	void Warn(const std::string &where, Severity severity, const std::string &text) {
		Diagnostic w;
		w.kind = DiagKind::Mapping;
		w.severity = severity;
		w.rule = "map.value";
		w.location = "/DespatchAdvice" + where;
		w.message = text;
		AddEdiDiagnostic(warnings_, std::move(w));
	}

	//! A THU, once per distinct ID (decision 9); a THU without an ID is THU<n> in document order. Nested packages are
	//! its child packages. Returns the package id.
	std::string AddThu(const XmlNode *thu) {
		auto *idn = thu->child(ns::UBL_CBC, "ID");
		std::string id = Txt(idn);
		if (id.empty()) {
			id = "THU" + std::to_string(++no_id_);
		} else if (packages_.Has(id)) {
			return id;
		}
		Package p;
		p.id = id;
		p.level_code = "THU";
		p.type_code = Cbc(thu, "TransportHandlingUnitTypeCode");
		if (p.type_code.empty()) {
			p.type_code = Cbc(thu, "PackagingTypeCode");
		}
		AddMark(p, Attr(idn, "schemeID"), Txt(idn), true,
		        [&](Severity s, const std::string &text) { Warn("/cac:TransportHandlingUnit/cbc:ID", s, text); });
		auto *gw = thu->child(ns::UBL_CBC, "GrossWeightMeasure");
		p.gross_weight = Txt(gw);
		p.gross_weight_unit = Attr(gw, "unitCode");
		for (auto *md : CacAll(thu, "MeasurementDimension")) {
			if (p.gross_weight.empty() && Cbc(md, "AttributeID") == "AAB") {
				auto *meas = md->child(ns::UBL_CBC, "Measure");
				p.gross_weight = Txt(meas);
				p.gross_weight_unit = Attr(meas, "unitCode");
			}
		}
		packages_.Add(std::move(p));
		for (auto *pkg : CacAll(thu, "ActualPackage")) {
			AddPackage(pkg, id, 1);
		}
		return id;
	}

	void AddPackage(const XmlNode *pkg, const std::string &parent, int depth) {
		std::string id = Cbc(pkg, "ID");
		if (id.empty()) {
			id = parent + "." + std::to_string(++no_id_);
		} else if (packages_.Has(id)) {
			// package ids are unique within their THU only: a repeated one is qualified with its parent, never merged
			auto qualified = parent + "/" + id;
			Warn("/cac:TransportHandlingUnit/cac:ActualPackage/cbc:ID", Severity::Warning,
			     "the package id '" + id + "' is used again under '" + parent + "': it is read as '" + qualified + "'");
			id = qualified;
		}
		Package p;
		p.id = id;
		p.parent_id = parent;
		p.level_code = "Package";
		p.type_code = Cbc(pkg, "PackagingTypeCode");
		p.count = Cbc(pkg, "Quantity");
		packages_.Add(std::move(p));
		if (depth < 99) {
			for (auto *c : CacAll(pkg, "ContainedPackage")) {
				AddPackage(c, id, depth + 1);
			}
		}
	}

	void Line(const XmlNode *dl) {
		line_no_++;
		DespatchLine l;
		l.id = Cbc(dl, "ID");
		for (auto *n : dl->children_named(ns::UBL_CBC, "Note")) {
			l.notes.push_back({std::string(), Txt(n)});
		}
		auto *q = dl->child(ns::UBL_CBC, "DeliveredQuantity");
		l.quantity = Txt(q);
		l.unit = Attr(q, "unitCode");
		l.unit_source = l.unit;
		l.outstanding_quantity = Cbc(dl, "OutstandingQuantity");
		l.outstanding_reason = Cbc(dl, "OutstandingReason");
		auto *olr = Cac(dl, "OrderLineReference");
		l.order_line_id = Cbc(olr, "LineID");
		l.order_reference = Cbc(Cac(olr, "OrderReference"), "ID");
		auto *item = Cac(dl, "Item");
		l.item.name = Cbc(item, "Name");
		l.item.description = Cbc(item, "Description");
		l.item.seller_item_id = Cbc(Cac(item, "SellersItemIdentification"), "ID");
		l.item.buyer_item_id = Cbc(Cac(item, "BuyersItemIdentification"), "ID");
		auto *std_id = Cac(item, "StandardItemIdentification");
		auto *sid = std_id ? std_id->child(ns::UBL_CBC, "ID") : nullptr;
		l.item.standard_id = {Attr(sid, "schemeID"), Txt(sid)};
		for (auto *ii : CacAll(item, "ItemInstance")) {
			ItemInstance inst;
			inst.serial = Cbc(ii, "SerialID");
			auto *lot = Cac(ii, "LotIdentification");
			inst.lot = Cbc(lot, "LotNumberID");
			inst.expiry_date = Cbc(lot, "ExpiryDate");
			inst.best_before_date = Cbc(ii, "BestBeforeDate");
			l.instances.push_back(inst);
		}
		std::vector<std::string> candidates;
		for (auto *sh : CacAll(dl, "Shipment")) {
			for (auto *thu : CacAll(sh, "TransportHandlingUnit")) {
				if (thu->children.empty() && thu->text.empty()) {
					// an empty element has no ID and no content: still a THU without an ID (THU<n>)
				}
				auto id = AddThu(thu);
				if (std::find(candidates.begin(), candidates.end(), id) == candidates.end()) {
					candidates.push_back(id);
				}
			}
		}
		if (packages_.Assign(l, candidates)) {
			Warn("/cac:DespatchLine[" + std::to_string(line_no_) + "]", Severity::Warning,
			     SplitText(l, "the transport handling units"));
		}
		out_.lines.push_back(std::move(l));
	}
};

} // namespace

DespatchAdvice MapUblDespatchAdvice(const XmlDocument &doc, std::vector<Diagnostic> &warnings) {
	UblDespatch mapper(doc.root, warnings);
	return mapper.Run();
}

} // namespace edi
