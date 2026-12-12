#pragma once

// Mappings from a parsed business document to the canonical invoice model.
// One function per (syntax, class). Each reads only from the ordered XmlDocument.

#include "edi_core.hpp"
#include "edi_model.hpp"
#include "edi_xml.hpp"

#include <vector>

namespace edi {

//! CII (rsm:CrossIndustryInvoice; ZUGFeRD 2.x / Factur-X / XRechnung CII, all profiles)
//! -> Invoice. Fields absent in a profile stay empty. Non-fatal issues (e.g. an
//! unparseable date) go to `warnings` with an XPath location, not an exception.
Invoice MapCiiInvoice(const XmlDocument &doc, std::vector<Diagnostic> &warnings, const ParseContext *cancel = nullptr);

//! UBL 2.1 Invoice or CreditNote (XRechnung UBL, Peppol BIS Billing 3) -> Invoice.
//! A CreditNote's lines are cac:CreditNoteLine with cbc:CreditedQuantity.
Invoice MapUblInvoice(const XmlDocument &doc, std::vector<Diagnostic> &warnings, const ParseContext *cancel = nullptr);

} // namespace edi
