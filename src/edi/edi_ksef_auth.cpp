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
			Bad("context_value is not a NIP: ten digits with the check digit (weights 6 5 7 2 3 4 5 6 7)");
		}
	} else if (context_value.empty() || context_value.size() > 64 || !Printable(context_value)) {
		Bad(std::string("context_value for ") + element + " must be 1 to 64 printable characters");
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
