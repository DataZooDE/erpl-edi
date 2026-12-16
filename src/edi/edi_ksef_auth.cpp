#include "edi_ksef_auth.hpp"

#include "edi_write_ksef.hpp"
#include "edi_xades.hpp"

#include <cctype>

namespace edi {

namespace {

std::string Lower(const std::string &s) {
	std::string r = s;
	for (auto &c : r) {
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	}
	return r;
}

[[noreturn]] void Bad(const std::string &message) {
	throw xades::XadesError("bad_option", message);
}

//! Printable: no control characters (UTF-8 above 0x7F is fine).
bool Printable(const std::string &s) {
	for (unsigned char c : s) {
		if (c < 0x20 || c == 0x7F) {
			return false;
		}
	}
	return true;
}

//! The number of characters of valid UTF-8, or -1 when it is not UTF-8.
long Utf8Chars(const std::string &s) {
	long n = 0;
	for (size_t i = 0; i < s.size(); n++) {
		unsigned char c = s[i];
		size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
		if (len == 0 || i + len > s.size()) {
			return -1;
		}
		for (size_t k = 1; k < len; k++) {
			if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) {
				return -1;
			}
		}
		i += len;
	}
	return n;
}

std::string Escape(const std::string &s) {
	std::string r;
	for (char c : s) {
		switch (c) {
		case '<':
			r += "&lt;";
			break;
		case '>':
			r += "&gt;";
			break;
		case '&':
			r += "&amp;";
			break;
		default:
			r += c;
		}
	}
	return r;
}

} // namespace

std::string KsefAuthTokenRequest(const std::string &challenge, const std::string &context_type,
                                 const std::string &context_value, const std::string &subject_type) {
	if (challenge.size() != 36 || !Printable(challenge) || challenge.find_first_of("<>&\"' ") != std::string::npos) {
		Bad("challenge must be the 36 characters the KSeF API returned (" + std::to_string(challenge.size()) +
		    " given)");
	}
	auto type = Lower(context_type);
	const char *element = type == "nip"                                   ? "Nip"
	                      : type == "internal_id" || type == "internalid" ? "InternalId"
	                      : type == "nip_vat_ue" || type == "nipvatue"    ? "NipVatUe"
	                                                                      : nullptr;
	if (!element) {
		Bad("context_type must be nip, internal_id or nip_vat_ue (the elements Nip, InternalId, NipVatUe)");
	}
	if (std::string(element) == "Nip") {
		if (!ValidNip(context_value)) {
			Bad("context_value is not a NIP: ten digits, not starting with 0 or with 00 after the first, with the check digit "
			    "(weights 6 5 7 2 3 4 5 6 7)");
		}
	} else {
		auto chars = Utf8Chars(context_value);
		if (chars < 1 || chars > 64 || !Printable(context_value) || context_value.front() == ' ' ||
		    context_value.back() == ' ') {
			Bad(std::string("context_value for ") + element +
			    " must be 1 to 64 printable characters (UTF-8) without spaces around them");
		}
	}
	auto subject = Lower(subject_type);
	const char *subject_out = subject == "certificatesubject"       ? "certificateSubject"
	                          : subject == "certificatefingerprint" ? "certificateFingerprint"
	                                                                : nullptr;
	if (!subject_out) {
		Bad("subject_type must be certificateSubject or certificateFingerprint");
	}
	// as test/data/xades/src/auth.xml, the request both official clients sign
	return std::string("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
	                   "<AuthTokenRequest xmlns=\"http://ksef.mf.gov.pl/auth/token/2.0\">\n"
	                   "  <Challenge>") +
	       challenge + "</Challenge>\n  <ContextIdentifier>\n    <" + element + ">" + Escape(context_value) + "</" +
	       element + ">\n  </ContextIdentifier>\n  <SubjectIdentifierType>" + subject_out +
	       "</SubjectIdentifierType>\n</AuthTokenRequest>\n";
}

} // namespace edi
