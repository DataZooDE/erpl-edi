#pragma once

// Mappings from a parsed business document to the canonical invoice model.
// One function per (syntax, class). Each reads only from the ordered XmlDocument.

#include "edi_core.hpp"
#include "edi_model.hpp"
#include "edi_xml.hpp"

#include <vector>

namespace edi {

//! BT-87 is a masked card number (EN 16931: the last 4 to 6 digits) and kept as written. A sender who wrote
//! a full number breaks that rule: more than 10 digits (card standards show at most first 6 + last 4) are
//! cut to the last four, so that a card number never ends up in a table. Returns true when it was cut.
inline bool MaskCardNumber(std::string &pan) {
	std::string digits;
	for (char c : pan) {
		if (c >= '0' && c <= '9') {
			digits += c;
		}
	}
	if (digits.size() <= 10) {
		return false;
	}
	pan = digits.substr(digits.size() - 4);
	return true;
}

//! Does it look like an IBAN (country, check digits, account)? Spaces are allowed. Check digits are not verified.
inline bool LooksLikeIban(const std::string &s) {
	size_t n = 0;
	for (char c : s) {
		if (c == ' ') {
			continue;
		}
		bool digit = c >= '0' && c <= '9', upper = c >= 'A' && c <= 'Z', lower = c >= 'a' && c <= 'z';
		if (n < 2 ? !(upper || lower) : n < 4 ? !digit : !(digit || upper || lower)) {
			return false;
		}
		n++;
	}
	return n >= 15 && n <= 34;
}

//! Takes a value EN 16931 allows once per invoice or line. False: a second, different value does not fit the
//! model; the first is kept and the mapper warns with map.repeated.
inline bool TakeOnce(std::string &field, const std::string &value) {
	if (field.empty()) {
		field = value;
	}
	return value.empty() || value == field;
}

constexpr const char *REPEATED = " occurs more than once with different values; EN 16931 allows one, the first is kept";
constexpr const char *FULL_CARD_NUMBER = "the document contains a full card number; only the last four digits are kept";

//! Strict base64: alphabet, padding only at the end, complete groups of four. Whitespace is skipped.
bool DecodeBase64(const std::string &in, std::string &out);

//! CII (rsm:CrossIndustryInvoice; ZUGFeRD 2.x / Factur-X / XRechnung CII, all profiles)
//! -> Invoice. Fields absent in a profile stay empty. Non-fatal issues (e.g. an
//! unparseable date) go to `warnings` with an XPath location, not an exception.
Invoice MapCiiInvoice(const XmlDocument &doc, std::vector<Diagnostic> &warnings, const ParseContext *cancel = nullptr);

//! UBL 2.1 Invoice or CreditNote (XRechnung UBL, Peppol BIS Billing 3) -> Invoice.
//! A CreditNote's lines are cac:CreditNoteLine with cbc:CreditedQuantity.
Invoice MapUblInvoice(const XmlDocument &doc, std::vector<Diagnostic> &warnings, const ParseContext *cancel = nullptr);

} // namespace edi
