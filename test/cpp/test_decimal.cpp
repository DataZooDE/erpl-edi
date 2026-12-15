// Exact decimal arithmetic for invoice sums, against Python's decimal (codegen/golden_decimal.py).
#include "catch.hpp"
#include "edi_decimal.hpp"

#include <fstream>
#include <sstream>

using edi::Decimal;

static Decimal D(const std::string &s) {
	Decimal d;
	REQUIRE(Decimal::Parse(s, d));
	return d;
}

TEST_CASE("decimal: arithmetic equals Python's decimal", "[decimal]") {
	std::ifstream in("test/data/golden/decimal.csv");
	REQUIRE(in.good());
	std::string row;
	std::getline(in, row);
	size_t n = 0;
	while (std::getline(in, row)) {
		std::vector<std::string> c;
		std::stringstream ss(row);
		for (std::string cell; std::getline(ss, cell, ',');) {
			c.push_back(cell);
		}
		REQUIRE(c.size() == 8);
		auto a = D(c[0]), b = D(c[1]);
		INFO(row);
		CHECK((a + b).ToString() == c[2]);
		CHECK((a - b).ToString() == c[3]);
		CHECK((a * b).ToString() == c[4]);
		if (!c[5].empty()) {
			CHECK(Decimal::Divide(a, b, 2).ToString() == c[5]);
		}
		CHECK(a.Round(2).ToString() == c[6]);
		CHECK(Decimal::Compare(a, b) == std::stoi(c[7]));
		n++;
	}
	CHECK(n == 1984);
}

TEST_CASE("decimal: what is a number and what is not", "[decimal]") {
	Decimal d;
	for (auto *ok : {"1", "+1", "-1.50", ".5", "5.", "0001"}) {
		INFO(ok);
		CHECK(Decimal::Parse(ok, d));
	}
	for (auto *bad : {"", " ", "-", ".", "1,5", "1e3", "1.2.3", "0x1", "NaN", "1 000", "--1"}) {
		INFO(bad);
		CHECK_FALSE(Decimal::Parse(bad, d));
	}
}

TEST_CASE("decimal: places and the text of an amount", "[decimal]") {
	CHECK(D("1.50").Places() == 1); // trailing zeros carry nothing
	CHECK(D("10.000000").Places() == 0);
	CHECK(D("10.005").Places() == 3);
	CHECK(D("10").ToString(2) == "10.00");
	CHECK(D("1.5").ToString(2) == "1.50");
	CHECK(D("1.234").ToString(2) == "1.234"); // at least two places, never fewer digits than there are
	CHECK(D("-0.00").ToString(2) == "0.00");
	CHECK(D("-0.001").Round(2).ToString(2) == "0.00"); // no negative zero in a document
}
