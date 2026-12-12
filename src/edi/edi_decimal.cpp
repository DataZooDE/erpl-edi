#include "edi_decimal.hpp"

#include <algorithm>

namespace edi {

namespace {

using Digits = std::vector<uint32_t>;
constexpr uint32_t BASE = 1000000000;

void Trim(Digits &d) {
	while (!d.empty() && d.back() == 0) {
		d.pop_back();
	}
}

int CompareDigits(const Digits &a, const Digits &b) {
	if (a.size() != b.size()) {
		return a.size() < b.size() ? -1 : 1;
	}
	for (size_t i = a.size(); i-- > 0;) {
		if (a[i] != b[i]) {
			return a[i] < b[i] ? -1 : 1;
		}
	}
	return 0;
}

Digits AddDigits(const Digits &a, const Digits &b) {
	Digits r;
	uint32_t carry = 0;
	for (size_t i = 0; i < std::max(a.size(), b.size()) || carry; i++) {
		uint32_t s = carry + (i < a.size() ? a[i] : 0) + (i < b.size() ? b[i] : 0);
		carry = s >= BASE;
		r.push_back(carry ? s - BASE : s);
	}
	return r;
}

Digits SubDigits(Digits a, const Digits &b) { // a >= b
	int64_t borrow = 0;
	for (size_t i = 0; i < a.size(); i++) {
		int64_t s = int64_t(a[i]) - borrow - (i < b.size() ? b[i] : 0);
		borrow = s < 0;
		a[i] = uint32_t(s < 0 ? s + BASE : s);
	}
	Trim(a);
	return a;
}

Digits MulDigits(const Digits &a, const Digits &b) {
	Digits r(a.size() + b.size(), 0);
	for (size_t i = 0; i < a.size(); i++) {
		uint64_t carry = 0;
		for (size_t j = 0; j < b.size() || carry; j++) {
			uint64_t s = r[i + j] + carry + (j < b.size() ? uint64_t(a[i]) * b[j] : 0);
			r[i + j] = uint32_t(s % BASE);
			carry = s / BASE;
		}
	}
	Trim(r);
	return r;
}

Digits Shift(const Digits &d, uint32_t places) { // d * 10^places
	if (d.empty()) {
		return d;
	}
	uint32_t rest = 1;
	for (uint32_t i = 0; i < places % 9; i++) {
		rest *= 10;
	}
	auto r = MulDigits(d, Digits {rest});
	r.insert(r.begin(), places / 9, 0);
	return r;
}

uint32_t DivSmall(Digits &d, uint32_t by) { // d /= by, returns the remainder
	uint64_t rem = 0;
	for (size_t i = d.size(); i-- > 0;) {
		uint64_t cur = rem * BASE + d[i];
		d[i] = uint32_t(cur / by);
		rem = cur % by;
	}
	Trim(d);
	return uint32_t(rem);
}

//! a / b, rounded half up (the caller handles the sign). Limb by limb, each quotient limb by bisection.
Digits DivRound(const Digits &a, const Digits &b) {
	Digits q(a.size(), 0), rem;
	for (size_t i = a.size(); i-- > 0;) {
		rem.insert(rem.begin(), a[i]);
		Trim(rem);
		uint32_t lo = 0, hi = BASE - 1;
		while (lo < hi) {
			uint32_t mid = lo + (hi - lo + 1) / 2;
			if (CompareDigits(MulDigits(b, Digits {mid}), rem) <= 0) {
				lo = mid;
			} else {
				hi = mid - 1;
			}
		}
		q[i] = lo;
		if (lo) {
			rem = SubDigits(rem, MulDigits(b, Digits {lo}));
		}
	}
	Trim(q);
	if (CompareDigits(AddDigits(rem, rem), b) >= 0) {
		q = AddDigits(q, Digits {1});
	}
	return q;
}

} // namespace

Decimal::Decimal(int64_t value) : negative_(value < 0) {
	uint64_t v = value < 0 ? uint64_t(0) - uint64_t(value) : uint64_t(value);
	for (; v; v /= BASE) {
		digits_.push_back(uint32_t(v % BASE));
	}
}

bool Decimal::Parse(const std::string &text, Decimal &out) {
	Decimal r;
	std::string digits;
	size_t i = 0;
	if (i < text.size() && (text[i] == '-' || text[i] == '+')) {
		r.negative_ = text[i++] == '-';
	}
	bool point = false;
	for (; i < text.size(); i++) {
		if (text[i] == '.' && !point) {
			point = true;
		} else if (text[i] >= '0' && text[i] <= '9') {
			digits += text[i];
			r.scale_ += point;
		} else {
			return false;
		}
	}
	if (digits.empty()) {
		return false;
	}
	for (size_t end = digits.size(); end > 0;) {
		size_t begin = end > 9 ? end - 9 : 0;
		r.digits_.push_back(uint32_t(std::stoul(digits.substr(begin, end - begin))));
		end = begin;
	}
	r.Normalize();
	out = std::move(r);
	return true;
}

void Decimal::Normalize() {
	Trim(digits_);
	while (scale_ > 0 && !digits_.empty() && digits_[0] % 10 == 0) {
		DivSmall(digits_, 10);
		scale_--;
	}
	if (digits_.empty()) {
		scale_ = 0;
		negative_ = false;
	}
}

void Decimal::Align(const Decimal &a, const Decimal &b, Digits &x, Digits &y) {
	uint32_t scale = std::max(a.scale_, b.scale_);
	x = Shift(a.digits_, scale - a.scale_);
	y = Shift(b.digits_, scale - b.scale_);
}

Decimal Decimal::operator-() const {
	Decimal r = *this;
	r.negative_ = !negative_ && !IsZero();
	return r;
}

Decimal Decimal::Abs() const {
	return negative_ ? -*this : *this;
}

Decimal Decimal::operator+(const Decimal &o) const {
	Digits x, y;
	Align(*this, o, x, y);
	Decimal r;
	r.scale_ = std::max(scale_, o.scale_);
	if (negative_ == o.negative_) {
		r.digits_ = AddDigits(x, y);
		r.negative_ = negative_;
	} else if (CompareDigits(x, y) >= 0) {
		r.digits_ = SubDigits(x, y);
		r.negative_ = negative_;
	} else {
		r.digits_ = SubDigits(y, x);
		r.negative_ = o.negative_;
	}
	r.Normalize();
	return r;
}

Decimal Decimal::operator-(const Decimal &o) const {
	return *this + -o;
}

Decimal Decimal::operator*(const Decimal &o) const {
	Decimal r;
	r.digits_ = MulDigits(digits_, o.digits_);
	r.scale_ = scale_ + o.scale_;
	r.negative_ = negative_ != o.negative_;
	r.Normalize();
	return r;
}

Decimal Decimal::Divide(const Decimal &a, const Decimal &b, uint32_t places) {
	// (a / 10^sa) / (b / 10^sb) = a * 10^(sb + places) / (b * 10^sa), as an integer with `places` places
	Decimal r;
	r.digits_ = DivRound(Shift(a.digits_, b.scale_ + places), Shift(b.digits_, a.scale_));
	r.scale_ = places;
	r.negative_ = a.negative_ != b.negative_;
	r.Normalize();
	return r;
}

int Decimal::Compare(const Decimal &a, const Decimal &b) {
	if (a.negative_ != b.negative_) {
		return a.negative_ ? -1 : 1;
	}
	Digits x, y;
	Align(a, b, x, y);
	int c = CompareDigits(x, y);
	return a.negative_ ? -c : c;
}

Decimal Decimal::Round(uint32_t places) const {
	return scale_ <= places ? *this : Divide(*this, Decimal(1), places);
}

std::string Decimal::ToString(uint32_t min_places) const {
	std::string s;
	for (size_t i = digits_.size(); i-- > 0;) {
		auto limb = std::to_string(digits_[i]);
		s += s.empty() ? limb : std::string(9 - limb.size(), '0') + limb;
	}
	if (s.size() <= scale_) {
		s.insert(0, scale_ + 1 - s.size(), '0');
	}
	uint32_t places = std::max(scale_, min_places);
	s.append(places - scale_, '0');
	if (places > 0) {
		s.insert(s.size() - places, ".");
	}
	return (negative_ ? "-" : "") + s;
}

} // namespace edi
