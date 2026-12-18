#pragma once

// Confidence of an LLM extraction (ADR 0010 decisions 9 and 10): consistency evidence, honestly named. Pure functions
// over an Extraction and the PDF's text layer; no log-probabilities, no self-reported confidence. The weights are
// heuristics: the guide quotes measured accuracy per bucket, not these numbers.
//
// Per field (the keys of Extraction::raw, i.e. map.value locations with 1-based indexes):
//
//   1. evidence  e = 1.0  printed field found in the text layer after normalisation (PageText)
//                    0.5  printed field not found while there is a text layer (cap; info llm.not_on_page)
//                    1.0  coded field (currency, countries, VAT categories, is_charge): the model maps it from
//                         words, so it is not looked up on the page
//                    0.8  mapped code (units, means code, type code): mapped from words too, but often wrongly
//                         (C62 read as H87, 30 as 58: pilot v2), and a short code matches any number on the page
//                    0.8  no text layer at all (a scan, or llm.no_text), printed or coded: "starts lower"
//                    0.9  no text layer, printed field in a totals relation that holds ("raised")
//   2. checks    c = e * 0.5^k, k = failed checks of the field: IBAN mod 97, IBAN/BIC/VAT id shape and
//                    country prefix, ISO 4217 currency, ISO 3166 country, UN/ECE Rec 20 unit, UNTDID 5305
//                    VAT category, UNTDID 4461 means code, UNTDID 1001 type code; issue date after due date (both);
//                    a totals relation (below) that holds as magnitudes but not as written (a sign is wrong:
//                    an allowance written negative, a correction's amounts of mixed signs), for each operand
//   3. totals    c = min(c, 0.3) if the field is an operand of a map.totals relation that fails
//                    (lines = line total; line total - allowances + charges + tax = total with tax;
//                    total with tax - prepaid + rounding = amount due; per VAT row: tax = taxable * rate)
//   4. schema    c = 0 if map.value rejected the value (the column is NULL)
//
// Every step only keeps or lowers the value of the step before (except the documented 0.8 -> 0.9 raise without text),
// so the score is monotone in the number of failed checks. Step 4 sees every rejection the SQL layer would make
// (shape, calendar, year range, DECIMAL width: edi_value_check.hpp), because the reader runs the same checks.
//
// Document confidence = the minimum over the booking fields. The required ones (number, issue_date, seller.name,
// currency, totals.payable) count as 0 when the answer has no value for them (the info llm.missing, location = the
// field); seller.vat_id and totals.tax count only when present (a small-business invoice has neither).
// A field below min_confidence gets the warning llm.low_confidence, unless map.value already warns at its location;
// a document below it gets one more llm.low_confidence with an empty location, naming the lowest booking field.

#include "edi_core.hpp"
#include "edi_llm.hpp"

#include <map>
#include <string>
#include <vector>

namespace edi {
namespace llm {

constexpr double kEvidenceFound = 1.0;
constexpr double kEvidenceNotOnPage = 0.5;
constexpr double kEvidenceCoded = 1.0;
constexpr double kEvidenceMapped = 0.8;
constexpr double kEvidenceNoText = 0.8;
constexpr double kEvidenceNoTextRelationHolds = 0.9;
constexpr double kFailedCheckFactor = 0.5;
constexpr double kFailedTotalsCap = 0.3;
//! Below these lengths a value must stand as a token on the page (PageText::HasText, HasId).
constexpr size_t kMinPlainText = 6;
constexpr size_t kMinPlainId = 5;
//! The default of llm_min_confidence.
constexpr double kDefaultMinConfidence = 0.8;

//! The text layer of a PDF (one string per page), normalised once for lookups. Empty or whitespace-only pages
//! mean "no text layer": Available() is false and every lookup is false.
//!
//! Normalisation: ASCII letters lower-cased; every run of whitespace (space, tab, CR, LF, FF, VT, U+00A0, U+202F,
//! U+2009) is one space; other bytes (accents) are compared as they are (no NFC).
class PageText {
public:
	explicit PageText(const std::vector<std::string> &pages);
	bool Available() const {
		return !text_.empty();
	}
	//! Text: the normalised value is a substring of the normalised page text (case-insensitive, whitespace-collapsed).
	//! A value shorter than kMinPlainText characters must stand as a token: no letter or digit right before or after
	//! it, nor a '.', ',' or '\'' that joins it to a digit ("1" is not found in "12" or "1,00").
	bool HasText(const std::string &value) const;
	//! Identifier (IBAN, BIC, VAT id, tax number): as HasText with all whitespace removed on both sides, so
	//! "FR11123456782" matches "FR 11 123 456 782". Shorter than kMinPlainId characters without spaces: as HasText.
	bool HasId(const std::string &value) const;
	//! Amount (a plain decimal "1234.50", as the model returns it): equal in value, ignoring the sign, to a number
	//! printed with a decimal point or comma and optional thousands separators ('.', ',', '\'', or a space before
	//! groups of three digits): "1.234,50", "1,234.50", "1 234,5", "1'234.50", "1234,50". False if `value` is no
	//! decimal.
	bool HasAmount(const std::string &value) const;
	//! Date (YYYY-MM-DD): printed as YYYY-MM-DD, YYYY/MM/DD, D.M.Y, D/M/Y, D-M-Y (day and month with or without a
	//! leading zero, year with 4 or 2 digits), M/D/YYYY, or with an English, German or French month name, full or
	//! (English) abbreviated: "31 January 2026", "31. Januar 2026", "31 janvier 2026", "January 31, 2026", "1er mars
	//! 2026", "31 Jan 2026". Numeric forms must not touch other digits. False if `value` is no ISO date.
	bool HasDate(const std::string &value) const;

private:
	std::string text_;    // normalised, pages joined by one space
	std::string compact_; // text_ without spaces
	std::vector<std::string> numbers_; // canonical Decimal strings of every number printed (absolute values)
};

//! ISO 13616: 2 letters, 2 digits, 11..30 more letters or digits (15..34 in all), mod 97 = 1. Spaces are ignored,
//! letters may be lower-case.
bool IbanValid(const std::string &iban);
//! ISO 9362 shape: 4 letters, an ISO 3166 country, 2 letters or digits, optionally 3 more (8 or 11).
bool BicPlausible(const std::string &bic);
//! VAT identifier shape: a VAT prefix of EN 16931 (BR-CO-09: ISO 3166 alpha-2, EL for Greece), then 2..13 letters or
//! digits. Spaces, dots and hyphens are ignored ("DE 123.456.789", "CHE-123.456.789").
bool VatIdPlausible(const std::string &vat_id);

struct Confidence {
	double document = 0;
	//! Key: a map.value location ("totals.payable", "lines[3].net_amount"): exactly the keys of Extraction::raw.
	std::map<std::string, double> fields;
	//! llm.not_on_page (info) and llm.low_confidence (warning), kind Llm, location = the field's path. The caller
	//! appends them to the row's warnings.
	std::vector<Diagnostic> warnings;
};

//! The confidence of every value of `x` (formula above). `page_texts` is the helper's text layer, one string per page;
//! empty when there is none (a scan: the caller adds llm.no_text). Reads x.warnings for map.value and re-runs the
//! totals relations of edi_map_common on x.invoice. `ctx` (optional): CheckCancel() before and after the page text is
//! indexed and per value, so a deadline or an interrupt stops the rating (limit.cancelled).
Confidence Assess(const Extraction &x, const std::vector<std::string> &page_texts,
                  double min_confidence = kDefaultMinConfidence, const ParseContext *ctx = nullptr);

} // namespace llm
} // namespace edi
