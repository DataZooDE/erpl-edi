// The value checks shared by the core (the LLM reader, before the confidence step) and the DuckDB layer (InvoiceToValue):
// a calendar date in 1900-2999 and a decimal that fits DECIMAL(width, scale). Expected values by hand: the Gregorian
// leap-year rule and the width - scale digits DuckDB allows before the point.
#include "catch.hpp"
#include "edi_value_check.hpp"

using namespace edi;

TEST_CASE("value check: ISO dates", "[value]") {
	CHECK(CheckIsoDate("2026-01-31") == DateProblem::None);
	CHECK(CheckIsoDate("2024-02-29") == DateProblem::None); // divisible by 4
	CHECK(CheckIsoDate("2000-02-29") == DateProblem::None); // divisible by 400
	CHECK(CheckIsoDate("1900-01-01") == DateProblem::None);
	CHECK(CheckIsoDate("2999-12-31") == DateProblem::None);
	CHECK(CheckIsoDate("2026-02-29") == DateProblem::Calendar);
	CHECK(CheckIsoDate("2100-02-29") == DateProblem::Calendar); // divisible by 100, not by 400
	CHECK(CheckIsoDate("2026-02-30") == DateProblem::Calendar);
	CHECK(CheckIsoDate("2026-04-31") == DateProblem::Calendar);
	CHECK(CheckIsoDate("2026-13-01") == DateProblem::Calendar);
	CHECK(CheckIsoDate("2026-00-10") == DateProblem::Calendar);
	CHECK(CheckIsoDate("2026-01-00") == DateProblem::Calendar);
	CHECK(CheckIsoDate("1899-12-31") == DateProblem::Year);
	CHECK(CheckIsoDate("3000-01-01") == DateProblem::Year);
	CHECK(CheckIsoDate("0000-01-01") == DateProblem::Year);
	for (auto *bad : {"", "2026-1-31", "2026/01/31", "31.01.2026", "2026-01-31T00:00", "2026-01-3x", "+026-01-31",
	                  " 2026-01-31"}) {
		INFO(bad);
		CHECK(CheckIsoDate(bad) == DateProblem::Shape);
	}
}

TEST_CASE("value check: decimals against DECIMAL(width, scale)", "[value]") {
	// DECIMAL(19,4): at most 15 significant digits before the point
	CHECK(CheckDecimal("104.90", 19, 4).problem == DecimalProblem::None);
	CHECK(CheckDecimal("-104.90", 19, 4).problem == DecimalProblem::None);
	CHECK(CheckDecimal("+5", 19, 4).problem == DecimalProblem::None);
	CHECK(CheckDecimal(".5", 19, 4).problem == DecimalProblem::None);
	CHECK(CheckDecimal("5.", 19, 4).problem == DecimalProblem::None);
	CHECK(CheckDecimal("999999999999999.9999", 19, 4).problem == DecimalProblem::None); // 15 digits
	CHECK(CheckDecimal("0000000000000000000000001.5", 19, 4).problem == DecimalProblem::None); // leading zeros
	CHECK(CheckDecimal("1000000000000000", 19, 4).problem == DecimalProblem::TooLarge);       // 16 digits
	CHECK(CheckDecimal("12345678901234567890.00", 19, 4).problem == DecimalProblem::TooLarge);
	// DECIMAL(7,4): 3 digits
	CHECK(CheckDecimal("100", 7, 4).problem == DecimalProblem::None);
	CHECK(CheckDecimal("1000", 7, 4).problem == DecimalProblem::TooLarge);
	// more places than the scale: fits, but is rounded (only a nonzero dropped digit counts)
	CHECK_FALSE(CheckDecimal("10.000000", 19, 4).rounded);
	CHECK(CheckDecimal("336.90005", 19, 4).rounded);
	CHECK(CheckDecimal("336.90005", 19, 4).problem == DecimalProblem::None);
	for (auto *bad : {"", "-", ".", "1.2.3", "1,5", "1e3", "12 EUR", "--1", " 1"}) {
		INFO(bad);
		CHECK(CheckDecimal(bad, 19, 4).problem == DecimalProblem::Shape);
	}
}
