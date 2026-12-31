// The steps are those of the rule in ADR 0012. No nested scans: a hostile file has many tokens of each kind.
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
	size_t token = 0;   // the token of its place that started it
	size_t segment = 0; // and that token's segment
	bool undated[kDates] = {false, false}; // a serial next to several lots: which of their dates is its is not said
};

bool IsDate(const InstanceToken &t) {
	return t.kind == InstanceToken::EXPIRY || t.kind == InstanceToken::BEST_BEFORE;
}

//! The one lot that all the units or tokens name; empty if they name none, or different ones.
template <class T, class Lot>
std::string OnlyLot(const std::vector<T> &all, Lot lot_of) {
	const std::string *only = nullptr;
	for (auto &one : all) {
		const std::string *lot = lot_of(one);
		if (lot && !lot->empty()) {
			if (only && *only != *lot) {
				return std::string();
			}
			only = lot;
		}
	}
	return only ? *only : std::string();
}

//! Exactly one lot: it is that of every unit without one.
void ShareOnlyLot(std::vector<Unit> &units) {
	auto lot = OnlyLot(units, [](const Unit &u) { return &u.lot; });
	if (!lot.empty() && lot.size() <= kMaxSharedValue) {
		for (auto &u : units) {
			u.lot = lot; // the others have it already
		}
	}
}

//! Two or more different lots directly one after the other, next to a serial: nobody can say whose it is. Dates between
//! them do not count. (The runs of lots and serials alternate, so any serial stands next to such a run or to one that
//! does.)
bool Unclear(const InstancePlace &place) {
	const std::string *lot = nullptr; // of the run of lots at hand
	bool several = false, serial = false;
	for (auto &t : place) {
		if (t.kind == InstanceToken::SERIAL) {
			serial = true;
			lot = nullptr;
		} else if (t.kind == InstanceToken::LOT) {
			several = several || (lot && *lot != t.value);
			lot = &t.value;
		}
	}
	return several && serial;
}

// Step 1: the units of a place.
std::vector<Unit> UnitsOf(const InstancePlace &place) {
	const bool unclear = Unclear(place);
	std::vector<Unit> units;
	std::string lot;  // of a lot-first place: the lot that its serials belong to
	size_t since = 0; // of a serial-first place: the first unit started after the lot before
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
			since = is_lot ? units.size() : since;
			continue; // a repeat
		}
		Unit next;
		next.token = i;
		next.segment = t.segment;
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
		} else if (!unclear && is_lot) {
			// serials first: the lot is that of all the serials since the lot before
			bool taken = false;
			if (t.value.size() > kMaxSharedValue) {
				since = std::max(since, units.empty() ? 0 : units.size() - 1);
			}
			for (; since < units.size(); since++) {
				if (units[since].lot.empty()) {
					units[since].lot = t.value;
					taken = true;
				}
			}
			if (taken) {
				continue;
			}
		}
		units.push_back(std::move(next));
		since = is_lot ? units.size() : since;
	}
	ShareOnlyLot(units);
	return units;
}

// Step 2: the dates of one kind of a place that has units. `one` says that the line names one lot and one date of the
// kind in all its places with numbers.
void AssignDates(const InstancePlace &place, InstanceToken::Kind kind, bool one, std::vector<Unit> &units) {
	if (units.empty()) {
		return;
	}
	const size_t first_id = units[0].token; // the first identifier starts the first unit
	size_t last_id = first_id, started = 0;
	std::vector<size_t> dates; // token indices; the same date twice with no unit started between is one
	bool differ = false;
	for (size_t i = 0; i < place.size(); i++) {
		if (!IsDate(place[i])) {
			last_id = i;
		} else if (place[i].kind == kind) {
			bool new_units = false;
			for (; started < units.size() && units[started].token < i; started++) {
				new_units = new_units || (!dates.empty() && units[started].token > dates.back());
			}
			differ = differ || (!dates.empty() && place[i].value != place[dates[0]].value);
			if (dates.empty() || new_units || place[i].value != place[dates.back()].value) {
				dates.push_back(i);
			}
		}
	}
	if (dates.empty()) {
		return;
	}
	const int slot = kind == InstanceToken::EXPIRY ? 0 : 1;
	auto all_the_same = [&]() {
		for (auto &u : units) {
			u.date[slot] = place[dates[0]].value;
		}
	};
	// one value is the date of every unit when it does not stand between identifiers, or when there is only one lot
	const bool outside = std::all_of(dates.begin(), dates.end(), [&](size_t d) { return d < first_id || d > last_id; });
	auto lot_of = [](const InstanceToken &t) { return t.kind == InstanceToken::LOT ? &t.value : nullptr; };
	if (!differ && (outside || one || !OnlyLot(place, lot_of).empty())) {
		all_the_same();
		return;
	}
	// A date that stands after the first identifier belongs to the units started since the date before; one that stands
	// before, to the units started until the next date.
	const bool after = dates[0] > first_id;
	std::vector<const std::string *> given(units.size(), nullptr);
	size_t u = 0;
	for (size_t d = 0; d < dates.size(); d++) {
		const size_t end = after ? dates[d] : d + 1 < dates.size() ? dates[d + 1] : place.size();
		const size_t from = u;
		for (; u < units.size() && units[u].token < end; u++) {
			given[u] = &place[dates[d]].value;
		}
		if (u == from && differ) {
			return; // a date without a unit: whose date is whose is not said, none is assigned
		}
	}
	// A serial next to several lots may be of any of them. If all of them have the same date, it is the serial's too; else
	// a date that it shares with a lot is the lot's.
	const bool unclear = Unclear(place);
	bool dated_lot = false, undated_lot = false;
	for (size_t k = 0; k < units.size(); k++) {
		if (!units[k].lot.empty()) {
			(given[k] ? dated_lot : undated_lot) = true;
		}
	}
	if (unclear && !differ && !undated_lot) {
		all_the_same();
		return;
	}
	for (size_t k = 0; k < units.size();) {
		size_t end = k;
		bool lot = false;
		for (; end < units.size() && given[end] == given[k]; end++) {
			lot = lot || !units[end].lot.empty();
		}
		for (; k < end; k++) {
			if (unclear && units[k].lot.empty() && (given[k] ? lot : dated_lot)) {
				units[k].undated[slot] = true;
			} else if (given[k]) {
				units[k].date[slot] = *given[k];
			}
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
	ShareOnlyLot(units); // exactly one lot in all places
	// equal units are one, and the later date stands
	std::vector<Unit> rows;
	std::unordered_map<std::string, size_t> known;
	for (auto &u : units) {
		auto found = known.emplace(std::to_string(u.lot.size()) + ':' + u.lot + u.serial, rows.size());
		if (found.second) {
			rows.push_back(std::move(u));
			continue;
		}
		auto &row = rows[found.first->second];
		for (int k = 0; k < kDates; k++) {
			if (!u.date[k].empty()) {
				row.date[k] = std::move(u.date[k]);
			}
			row.undated[k] = row.undated[k] || u.undated[k];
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

//! The dates some places name, per kind: the last one, and whether they name different ones.
struct PlaceDates {
	std::string last[kDates];
	bool differ[kDates] = {false, false};

	PlaceDates() = default;
	explicit PlaceDates(const InstancePlace &place) {
		Add(place);
	}
	void Add(const InstancePlace &place) {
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
			if (u.date[k].empty() && !differ[k] && !u.undated[k]) {
				u.date[k] = last[k];
			}
		}
	}
};

//! Whether one value was named, and no other.
struct OneValue {
	const std::string *value = nullptr;
	bool differ = false;

	void Add(const std::string &v) {
		differ = differ || (value && *value != v);
		value = &v;
	}
	bool One() const {
		return value && !differ;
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
	// the labels with only dates, taken together: for the only row, or for rows of one lot
	const bool one_lot =
	    std::all_of(rows.begin(), rows.end(), [&](const Unit &u) { return u.lot == rows[0].lot && !u.lot.empty(); });
	if (rows.size() == 1 || one_lot) {
		PlaceDates dated;
		for (auto &label : labels) {
			if (!HasIdentifiers(label)) {
				dated.Add(label);
			}
		}
		for (auto &u : rows) {
			dated.FillOne(u);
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
                                        std::vector<size_t> &used, std::vector<size_t> &undated) {
	OneValue lot, date[kDates];
	auto look = [&](const InstancePlace &place) {
		const bool numbers = HasIdentifiers(place);
		for (auto &t : place) {
			if (t.kind == InstanceToken::LOT) {
				lot.Add(t.value);
			} else if (IsDate(t) && numbers) {
				date[t.kind == InstanceToken::EXPIRY ? 0 : 1].Add(t.value);
			}
		}
	};
	look(line);
	for (auto &label : labels) {
		look(label);
	}
	std::vector<Unit> units;
	auto add = [&](const InstancePlace &place) {
		auto own = UnitsOf(place);
		AssignDates(place, InstanceToken::EXPIRY, lot.One() && date[0].One(), own);
		AssignDates(place, InstanceToken::BEST_BEFORE, lot.One() && date[1].One(), own);
		std::move(own.begin(), own.end(), std::back_inserter(units));
	};
	add(line);
	for (auto &label : labels) {
		add(label);
	}
	// in the order of their first segment: the line's own segments may stand after a label
	std::stable_sort(units.begin(), units.end(), [](const Unit &a, const Unit &b) { return a.segment < b.segment; });
	auto rows = OneLine(std::move(units));
	DatesWithoutUnits(line, labels, rows);

	std::vector<ItemInstance> out;
	std::unordered_set<std::string> dates[kDates];
	for (auto &u : rows) {
		bool no_date = false;
		for (int k = 0; k < kDates; k++) {
			no_date = no_date || (u.undated[k] && u.date[k].empty());
			dates[k].insert(u.date[k]);
		}
		if (no_date) {
			undated.push_back(u.segment);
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
