// The steps are those of the rule in ADR 0012. Everything is linear in the tokens: a hostile file has many of each.
#include "edi_instances.hpp"

#include <algorithm>
#include <iterator>
#include <unordered_map>
#include <unordered_set>

namespace edi {
namespace {

//! No lot or date is this long. A longer one stays where it is written: copying it to other instances would cost the
//! product of its length and their number.
constexpr size_t kMaxSharedValue = 100;

constexpr int kDates = 2; // expiry, best before

struct Unit {
	std::string lot, serial, date[kDates];
	size_t token = 0; // the token of its place that started it
};

bool IsDate(const InstanceToken &t) {
	return t.kind == InstanceToken::EXPIRY || t.kind == InstanceToken::BEST_BEFORE;
}

//! Two or more different lots directly followed by two or more different serials, or the other way round: nobody can say
//! which belongs to which. Dates between them do not count.
bool Unclear(const InstancePlace &place) {
	const InstanceToken *first = nullptr; // the first of the run of one kind at hand
	bool several = false, before = false; // the run at hand, the run before it
	for (auto &t : place) {
		if (IsDate(t)) {
			continue;
		}
		if (!first || first->kind != t.kind) {
			before = several;
			several = false;
			first = &t;
		} else if (first->value != t.value) {
			several = true;
			if (before) {
				return true;
			}
		}
	}
	return false;
}

// Step 1: the units of a place.
std::vector<Unit> UnitsOf(const InstancePlace &place) {
	const bool unclear = Unclear(place);
	std::vector<Unit> units;
	std::string lot; // of a lot-first place: the lot that its serials belong to
	bool lot_first = false, any = false;
	for (size_t i = 0; i < place.size(); i++) {
		auto &t = place[i];
		if (IsDate(t)) {
			continue;
		}
		const bool is_lot = t.kind == InstanceToken::LOT;
		if (!any) {
			any = true;
			lot_first = is_lot;
		}
		Unit *at_hand = units.empty() ? nullptr : &units.back();
		if (at_hand && (is_lot ? at_hand->lot : at_hand->serial) == t.value) {
			continue; // a repeat
		}
		Unit next;
		next.token = i;
		(is_lot ? next.lot : next.serial) = t.value;
		if (!unclear && lot_first) {
			if (is_lot) {
				if (t.value == lot) {
					continue; // a repeat of a lot too long to be on the unit at hand
				}
				lot = t.value;
			} else if (at_hand && at_hand->serial.empty()) {
				at_hand->serial = t.value;
				continue;
			} else if (lot.size() <= kMaxSharedValue) {
				next.lot = lot;
			}
		} else if (!unclear && is_lot && at_hand && at_hand->lot.empty()) {
			at_hand->lot = t.value;
			continue;
		}
		units.push_back(std::move(next));
	}
	return units;
}

// Step 2: the dates of one kind of a place that has units.
void AssignDates(const InstancePlace &place, InstanceToken::Kind kind, std::vector<Unit> &units) {
	if (units.empty()) {
		return;
	}
	std::vector<size_t> dates; // token indices
	bool differ = false;
	for (size_t i = 0; i < place.size(); i++) {
		if (place[i].kind == kind) {
			dates.push_back(i);
			differ = differ || place[i].value != place[dates[0]].value;
		}
	}
	const int slot = kind == InstanceToken::EXPIRY ? 0 : 1;
	if (dates.empty()) {
		return;
	}
	if (!differ) {
		for (auto &u : units) {
			u.date[slot] = place[dates[0]].value;
		}
		return;
	}
	// The first identifier starts the first unit. A date that stands after it belongs to the units started since the
	// date before; one that stands before, to the units started until the next date.
	const bool after = dates[0] > units[0].token;
	std::vector<const std::string *> given(units.size(), nullptr);
	size_t u = 0;
	for (size_t d = 0; d < dates.size(); d++) {
		const size_t end = after ? dates[d] : d + 1 < dates.size() ? dates[d + 1] : place.size();
		const size_t from = u;
		for (; u < units.size() && units[u].token < end; u++) {
			given[u] = &place[dates[d]].value;
		}
		if (u == from) {
			// no unit of its own: only fine for the same date said twice in a row
			const size_t twin = after ? (d ? d - 1 : d) : (d + 1 < dates.size() ? d + 1 : d);
			if (twin == d || place[dates[twin]].value != place[dates[d]].value) {
				return; // whose date is whose is not said: none is assigned
			}
		}
	}
	for (size_t k = 0; k < units.size(); k++) {
		if (given[k]) {
			units[k].date[slot] = *given[k];
		}
	}
}

void FillDates(Unit &to, const Unit &from) {
	for (int k = 0; k < kDates; k++) {
		if (to.date[k].empty()) {
			to.date[k] = from.date[k];
		}
	}
}

// Step 3: the units of all places as one line.
std::vector<Unit> OneLine(std::vector<Unit> units) {
	// exactly one lot in all places: it is that of every unit without one
	std::string lot;
	bool several = false;
	for (auto &u : units) {
		if (!u.lot.empty()) {
			several = several || (!lot.empty() && lot != u.lot);
			lot = u.lot;
		}
	}
	if (!several && lot.size() <= kMaxSharedValue) {
		for (auto &u : units) {
			u.lot = lot;
		}
	}
	// equal units are one, and the later date stands
	std::vector<Unit> rows;
	std::unordered_map<std::string, size_t> known;
	for (auto &u : units) {
		auto found = known.emplace(std::to_string(u.lot.size()) + ':' + u.lot + u.serial, rows.size());
		if (found.second) {
			rows.push_back(std::move(u));
			continue;
		}
		for (int k = 0; k < kDates; k++) {
			if (!u.date[k].empty()) {
				rows[found.first->second].date[k] = std::move(u.date[k]);
			}
		}
	}
	// a unit whose identifiers are all in another one is no row of its own; its dates go to those that have none
	std::unordered_map<std::string, std::vector<size_t>> with_lot, with_serial; // of the units that have both
	for (size_t i = 0; i < rows.size(); i++) {
		if (!rows[i].lot.empty() && !rows[i].serial.empty()) {
			with_lot[rows[i].lot].push_back(i);
			with_serial[rows[i].serial].push_back(i);
		}
	}
	std::vector<char> absorbed(rows.size(), 0);
	auto absorb = [&](const std::unordered_map<std::string, std::vector<size_t>> &full, bool by_lot) {
		for (size_t i = 0; i < rows.size(); i++) {
			auto &own = by_lot ? rows[i].lot : rows[i].serial;
			auto &other = by_lot ? rows[i].serial : rows[i].lot;
			if (own.empty() || !other.empty()) {
				continue;
			}
			auto found = full.find(own);
			if (found != full.end()) {
				absorbed[i] = 1;
				for (auto k : found->second) {
					FillDates(rows[k], rows[i]);
				}
			}
		}
	};
	absorb(with_serial, false); // the date of a serial says more than that of a lot
	absorb(with_lot, true);
	std::vector<Unit> out;
	for (size_t i = 0; i < rows.size(); i++) {
		if (!absorbed[i]) {
			out.push_back(std::move(rows[i]));
		}
	}
	return out;
}

//! The dates a place names, per kind: the last one, and whether it names different ones.
struct PlaceDates {
	std::string last[kDates];
	bool differ[kDates] = {false, false};

	explicit PlaceDates(const InstancePlace &place) {
		for (auto &t : place) {
			if (!IsDate(t)) {
				continue;
			}
			const int k = t.kind == InstanceToken::EXPIRY ? 0 : 1;
			differ[k] = differ[k] || (!last[k].empty() && last[k] != t.value);
			last[k] = t.value;
		}
	}
	void FillOne(Unit &u) const {
		for (int k = 0; k < kDates; k++) {
			if (u.date[k].empty() && !differ[k]) {
				u.date[k] = last[k];
			}
		}
	}
};

bool HasIdentifiers(const InstancePlace &place) {
	return std::any_of(place.begin(), place.end(), [](const InstanceToken &t) { return !IsDate(t); });
}

// Step 4: the dates of the places that have no units.
void DatesWithoutUnits(const InstancePlace &line, const std::vector<InstancePlace> &labels, std::vector<Unit> &rows) {
	if (rows.empty()) {
		// no identifier at all: one instance with the last date of each kind, the line's own before a label's
		Unit only;
		PlaceDates own(line);
		std::copy(own.last, own.last + kDates, only.date);
		for (auto label = labels.rbegin(); label != labels.rend(); ++label) {
			PlaceDates of_label(*label);
			for (int k = 0; k < kDates; k++) {
				if (only.date[k].empty()) {
					only.date[k] = of_label.last[k];
				}
			}
		}
		if (!only.date[0].empty() || !only.date[1].empty()) {
			rows.push_back(std::move(only));
		}
		return;
	}
	if (!HasIdentifiers(line)) {
		PlaceDates own(line);
		for (auto &u : rows) {
			own.FillOne(u);
		}
	}
	if (rows.size() == 1) {
		for (auto &label : labels) {
			if (!HasIdentifiers(label)) {
				PlaceDates(label).FillOne(rows[0]);
			}
		}
	}
}

// Step 5: a segment is used if at least one of its values is in the row.
void UsedSegments(const InstancePlace &place, const std::unordered_set<std::string> *dates, std::vector<size_t> &used) {
	for (auto &t : place) {
		if (!IsDate(t) || dates[t.kind == InstanceToken::EXPIRY ? 0 : 1].count(t.value)) {
			used.push_back(t.segment); // every lot and serial is in a row
		}
	}
}

} // namespace

std::vector<ItemInstance> LineInstances(const InstancePlace &line, const std::vector<InstancePlace> &labels,
                                        std::vector<size_t> &used) {
	std::vector<Unit> units; // in the order of their first segment: the line, then its labels
	auto add = [&](const InstancePlace &place) {
		auto own = UnitsOf(place);
		AssignDates(place, InstanceToken::EXPIRY, own);
		AssignDates(place, InstanceToken::BEST_BEFORE, own);
		std::move(own.begin(), own.end(), std::back_inserter(units));
	};
	add(line);
	for (auto &label : labels) {
		add(label);
	}
	auto rows = OneLine(std::move(units));
	DatesWithoutUnits(line, labels, rows);

	std::vector<ItemInstance> out;
	std::unordered_set<std::string> dates[kDates];
	for (auto &u : rows) {
		for (int k = 0; k < kDates; k++) {
			dates[k].insert(u.date[k]);
		}
		ItemInstance item;
		item.lot = std::move(u.lot);
		item.serial = std::move(u.serial);
		item.expiry_date = std::move(u.date[0]);
		item.best_before_date = std::move(u.date[1]);
		out.push_back(std::move(item));
	}
	UsedSegments(line, dates, used);
	for (auto &label : labels) {
		UsedSegments(label, dates, used);
	}
	return out;
}

} // namespace edi
