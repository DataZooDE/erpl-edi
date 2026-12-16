#pragma once

// Despatch advice (ASN) mappers (ADR 0008, mapping table "DespatchAdvice"): UBL DespatchAdvice, EDIFACT DESADV and
// X12 856 onto one model. Packages are a flat list; a line points at its innermost package, or at none when its
// quantity cannot be split (decision 8). Problems are warnings (map.value, map.not_carried), never exceptions.

#include "edi_core.hpp"
#include "edi_model_classes.hpp"
#include "edi_segments.hpp"
#include "edi_xml.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace edi {

//! An SSCC as the GS1 label carries it (ADR 0008, decision 7): 18 digits, or 20 digits that start with the application
//! identifier `00`, which is dropped. `is_sscc` is false for anything else (other length, letters).
struct SsccResult {
	bool is_sscc = false;
	std::string sscc;         // the 18 digits
	bool stripped_ai = false; // a leading 00 was removed
	bool check_ok = false;    // the GS1 mod-10 check digit is right
};
SsccResult NormaliseSscc(std::string_view value);

DespatchAdvice MapEdifactDesadv(const EdiInterchange &interchange, const EdiMessage &message,
                                std::vector<Diagnostic> &warnings);
DespatchAdvice MapX12Ship856(const EdiInterchange &interchange, const EdiMessage &message,
                             std::vector<Diagnostic> &warnings);
//! UBL 2.1 DespatchAdvice (Peppol BIS Despatch Advice 3).
DespatchAdvice MapUblDespatchAdvice(const XmlDocument &doc, std::vector<Diagnostic> &warnings);

} // namespace edi
