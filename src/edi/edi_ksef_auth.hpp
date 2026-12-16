#pragma once
// The KSeF login request (ADR 0009 decision 15): an AuthTokenRequest for xades_sign. No DuckDB, no network: the
// challenge comes from the caller, who got it from the KSeF API.

#include <string>

namespace edi {

//! AuthTokenRequest in namespace http://ksef.mf.gov.pl/auth/token/2.0, as both official clients write it.
//!  challenge     36 characters (the API's challenge);
//!  context_type  nip | internal_id | nip_vat_ue, case-insensitive, or the element names Nip | InternalId | NipVatUe;
//!  context_value a NIP is checked with its check digit; the others must be printable, at most 64 characters;
//!  subject_type  certificateSubject | certificateFingerprint, case-insensitive.
//! Throws xades::XadesError with code bad_option; the message names the argument.
std::string KsefAuthTokenRequest(const std::string &challenge, const std::string &context_type,
                                 const std::string &context_value,
                                 const std::string &subject_type = "certificateSubject");

} // namespace edi
