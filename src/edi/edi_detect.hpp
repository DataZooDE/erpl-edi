#pragma once

// Format detection from content, never from file extension (BRD FR-R2).

#include "edi_core.hpp"
#include "edi_xml.hpp"

#include <string>

namespace edi {

struct Detection {
	// Standard family: "zugferd" (ZUGFeRD 2.x / Factur-X, XML or PDF), "xrechnung",
	// "peppol", "cii" (other CII), "ubl" (other UBL), "ksef", "edifact", "x12", "vda",
	// "none" (a PDF without an e-invoice attachment), "unknown".
	std::string format;
	// Concrete syntax of the business document: "cii", "ubl", "ksef", "edifact",
	// "x12", "vda", "" for none/unknown.
	std::string syntax;
	// Container: "pdf", "xml", "edi", "" for unknown.
	std::string container;
	// Version of the standard, e.g. "2.3", "1.0", "3.0", "3.0" (Peppol BIS 3); "" if unknown.
	std::string version;
	// Profile: "MINIMUM", "BASIC WL", "BASIC", "EN16931", "EXTENDED", "XRECHNUNG",
	// "EXTENDED-CTC-FR"; Peppol: "BIS Billing 3.0"; "" if none.
	std::string profile;
	// Canonical class: "invoice" (incl. credit note), "order", "order_response",
	// "order_change", "despatch_advice", "receiving_advice", "delivery_schedule",
	// "engineering_data", "" if no class mapping (syntax-level only).
	std::string document_class;
	// The CII/UBL guideline or customization id as found (BT-24), "" if none.
	std::string specification_id;
	// The root element of an XML document as "{namespace-uri}LocalName", or "LocalName" without a
	// namespace; bounded (at most ~100 characters, printable ASCII). EDI: the message type (INVOIC, 810). "" for PDF
	// and unknown input.
	std::string root;
};

//! Detect an XML business document from its parsed tree.
Detection DetectXml(const XmlDocument &doc);

//! For format "unknown" (well-formed XML that is not a supported business document): the sentence
//! the user sees, e.g. "well-formed XML, but not a supported business document (root element <html>)".
std::string DescribeUnknownXml(const Detection &detection);

//! Map a CII guideline id (BT-24) to format/version/profile (exposed for tests).
void ClassifyCiiGuideline(const std::string &guideline, Detection &d);

//! Map a UBL CustomizationID (BT-24) to format/version/profile (exposed for tests).
void ClassifyUblCustomization(const std::string &customization, Detection &d);

} // namespace edi
