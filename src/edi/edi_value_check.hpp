#pragma once

// Value checks shared by the core and the DuckDB layer (crew review F5): whether a date text becomes a DATE and a
// decimal text a DECIMAL(width, scale). The LLM reader (edi_llm.cpp) runs them before the confidence step, so a value
// the SQL layer would turn into NULL is map.value, rated 0, before Assess; InvoiceToValue (src/edi_invoice_value.cpp)
// runs the same checks for every reader. No DuckDB headers.

#include <string>

namespace edi {

enum class DateProblem {
	None,     // a calendar date in 1900-2999
	Shape,    // not YYYY-MM-DD with ASCII digits
	Calendar, // no such day (2026-02-30, 2100-02-29, month 13)
	Year      // a real day outside 1900-2999 (year 0000 would become 1 BC)
};

//! "YYYY-MM-DD": the Gregorian calendar and the year range of an invoice date.
DateProblem CheckIsoDate(const std::string &text);

enum class DecimalProblem {
	None,    // fits (perhaps rounded: see `rounded`)
	Shape,   // not [+-]digits[.digits] with at least one digit
	TooLarge // more significant digits before the point than width - scale
};

struct DecimalFit {
	DecimalProblem problem = DecimalProblem::Shape;
	bool rounded = false; // a nonzero digit after `scale` places is dropped (10.000000 fits exactly; 336.90005 does not)
};

//! A plain decimal text against DECIMAL(width, scale), as DuckDB casts it.
DecimalFit CheckDecimal(const std::string &text, int width, int scale);

} // namespace edi
