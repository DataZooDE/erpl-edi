// Value checks shared by the core and the DuckDB layer (edi_value_check.hpp).
#include "edi_value_check.hpp"

namespace edi {

namespace {
bool Digit(char c) {
	return c >= '0' && c <= '9';
}
} // namespace

DateProblem CheckIsoDate(const std::string &s) {
	if (s.size() != 10 || s[4] != '-' || s[7] != '-') {
		return DateProblem::Shape;
	}
	for (size_t i : {0, 1, 2, 3, 5, 6, 8, 9}) {
		if (!Digit(s[i])) {
			return DateProblem::Shape;
		}
	}
	int y = std::stoi(s.substr(0, 4)), m = std::stoi(s.substr(5, 2)), d = std::stoi(s.substr(8, 2));
	static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
	if (m < 1 || m > 12 || d < 1 || d > days[m - 1] + (m == 2 && leap ? 1 : 0)) {
		return DateProblem::Calendar;
	}
	if (y < 1900 || y > 2999) {
		return DateProblem::Year;
	}
	return DateProblem::None;
}

DecimalFit CheckDecimal(const std::string &text, int width, int scale) {
	DecimalFit out;
	size_t i = 0;
	if (!text.empty() && (text[0] == '+' || text[0] == '-')) {
		i++;
	}
	size_t int_digits = 0, frac_digits = 0, significant_int = 0;
	bool dot = false, leading = true;
	for (; i < text.size(); i++) {
		char c = text[i];
		if (Digit(c)) {
			if (dot) {
				frac_digits++;
				if (frac_digits > static_cast<size_t>(scale) && c != '0') {
					out.rounded = true;
				}
			} else {
				int_digits++;
				if (c != '0' || !leading) {
					leading = false;
					significant_int++;
				}
			}
		} else if (c == '.' && !dot) {
			dot = true;
		} else {
			out.rounded = false;
			return out; // Shape
		}
	}
	if (int_digits + frac_digits == 0) {
		out.rounded = false;
		return out;
	}
	if (significant_int > static_cast<size_t>(width - scale)) {
		out.problem = DecimalProblem::TooLarge;
		out.rounded = false;
		return out;
	}
	out.problem = DecimalProblem::None;
	return out;
}

} // namespace edi
