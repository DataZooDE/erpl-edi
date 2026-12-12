#pragma once
// Exact decimal numbers of any size for invoice arithmetic: quantity times price has more digits than a 64-bit
// integer holds, and a cent must never depend on binary floating point. Rounding is half away from zero.

#include <cstdint>
#include <string>
#include <vector>

namespace edi {

class Decimal {
public:
	Decimal() = default;
	explicit Decimal(int64_t value);

	//! [+-]digits[.digits]; no exponent, no thousands separators. False if it is anything else.
	static bool Parse(const std::string &text, Decimal &out);

	Decimal operator+(const Decimal &o) const;
	Decimal operator-(const Decimal &o) const;
	Decimal operator*(const Decimal &o) const;
	Decimal operator-() const;
	//! a / b, rounded to `places`. b must not be zero.
	static Decimal Divide(const Decimal &a, const Decimal &b, uint32_t places);
	static int Compare(const Decimal &a, const Decimal &b); // -1, 0, 1
	bool operator==(const Decimal &o) const { return Compare(*this, o) == 0; }
	bool operator!=(const Decimal &o) const { return Compare(*this, o) != 0; }
	bool operator<(const Decimal &o) const { return Compare(*this, o) < 0; }

	Decimal Round(uint32_t places) const;
	Decimal Abs() const;
	bool IsZero() const { return digits_.empty(); }
	bool IsNegative() const { return negative_; }
	//! Decimal places without trailing zeros.
	uint32_t Places() const { return scale_; }
	//! Without trailing zeros, but with at least `min_places` places.
	std::string ToString(uint32_t min_places = 0) const;

private:
	using Digits = std::vector<uint32_t>; // base 10^9, least significant first, no leading zero limbs
	void Normalize();                     // drops trailing zeros of the fraction; zero is never negative
	static void Align(const Decimal &a, const Decimal &b, Digits &x, Digits &y);

	Digits digits_; // the number without its decimal point
	uint32_t scale_ = 0;
	bool negative_ = false;
};

} // namespace edi
