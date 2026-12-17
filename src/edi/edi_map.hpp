#pragma once

// Mappings from a parsed business document to the canonical invoice model.
// One function per (syntax, class). Each reads only from the ordered XmlDocument.

#include "edi_core.hpp"
#include "edi_model.hpp"
#include "edi_segments.hpp"
#include "edi_xml.hpp"

#include <vector>

namespace edi {

//! BT-87 is a masked card number (EN 16931: the last 4 to 6 digits) and kept as written. Card standards show at
//! most the first 6 and last 4 digits; a value with more, or with characters that are not ASCII (other digits hide
//! there), is cut to its last four, so that a card number never ends up in a table. Returns true when it was cut.
inline bool MaskCardNumber(std::string &pan) {
	std::string digits;
	bool ascii = true;
	for (char c : pan) {
		if (c >= '0' && c <= '9') {
			digits += c;
		}
		ascii = ascii && static_cast<unsigned char>(c) < 0x80;
	}
	if (ascii && digits.size() <= 10) {
		return false;
	}
	pan = digits.size() > 4 ? digits.substr(digits.size() - 4) : digits;
	return true;
}

//! Does it look like an IBAN (country, check digits, account)? Spaces (also no-break ones) and hyphens between the
//! groups are allowed. Check digits are not verified.
inline bool LooksLikeIban(const std::string &s) {
	size_t n = 0;
	for (size_t i = 0; i < s.size(); i++) {
		char c = s[i];
		if (c == ' ' || c == '-') {
			continue;
		}
		if (s.compare(i, 2, "\xC2\xA0") == 0) { // U+00A0
			i += 1;
			continue;
		}
		if (s.compare(i, 3, "\xE2\x80\xAF") == 0) { // U+202F
			i += 2;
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

//! EN 16931 knows only VAT, so a missing tax type means VAT. Any other tax must not look like VAT (ADR 0004).
inline bool IsVat(const std::string &type) {
	if (type.empty()) {
		return true;
	}
	return type.size() == 3 && (type[0] | 0x20) == 'v' && (type[1] | 0x20) == 'a' && (type[2] | 0x20) == 't';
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
constexpr const char *FULL_CARD_NUMBER = "the card number is not masked as it must be (at most the first six and last four digits, the rest as * or x); "
                                         "only the last four digits are kept";
constexpr const char *OTHER_TAX = " is a tax other than VAT and is left out of the VAT fields; read it from raw";

//! Strict base64: alphabet, padding only at the end, complete groups of four. Whitespace is skipped.
bool DecodeBase64(const std::string &in, std::string &out);

//! CII (rsm:CrossIndustryInvoice; ZUGFeRD 2.x / Factur-X / XRechnung CII, all profiles; ZUGFeRD 1.0 read only)
//! -> Invoice. Fields absent in a profile stay empty. Non-fatal issues (e.g. an
//! unparseable date) go to `warnings` with an XPath location, not an exception.
//! The dialect is chosen by the root (rsm:CrossIndustryInvoice D16B, rsm:CrossIndustryDocument ZUGFeRD 1.0, ADR 0009
//! decision 11); naming one that the root does not match is map.root.
enum class CiiDialect { Auto, D16B, ZUGFeRD1 };
Invoice MapCiiInvoice(const XmlDocument &doc, std::vector<Diagnostic> &warnings, const ParseContext *cancel = nullptr,
                      CiiDialect dialect = CiiDialect::Auto);

//! UBL 2.1 Invoice or CreditNote (XRechnung UBL, Peppol BIS Billing 3) -> Invoice.
//! A CreditNote's lines are cac:CreditNoteLine with cbc:CreditedQuantity.
Invoice MapUblInvoice(const XmlDocument &doc, std::vector<Diagnostic> &warnings, const ParseContext *cancel = nullptr);

//! KSeF FA(3) (Faktura, namespace http://crd.gov.pl/wzor/2025/06/25/13775/) -> Invoice (ADR 0009 decisions 1-4, 7-9).
//! FA(3) data without an EN 16931 term goes to Invoice::ksef and the nested ksef fields. Another root is map.root.
Invoice MapKsefInvoice(const XmlDocument &doc, std::vector<Diagnostic> &warnings, const ParseContext *cancel = nullptr);

//! EDIFACT INVOIC (any directory D93A..D20B, EANCOM) and X12 810 (ADR 0006, decision 8). Values by segment group and
//! qualifier; segments present and not read are reported once per tag and qualifier (map.not_carried).
Invoice MapEdifactInvoic(const EdiInterchange &interchange, const EdiMessage &message, std::vector<Diagnostic> &warnings);
Invoice MapX12Invoice(const EdiInterchange &interchange, const EdiMessage &message, std::vector<Diagnostic> &warnings);

} // namespace edi
