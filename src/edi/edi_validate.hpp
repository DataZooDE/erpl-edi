#pragma once
// Document-level structural validation (validate_document / document_valid): picks the XSD rule
// table for each business document from its detection (or an explicit schema id), runs
// xsd::Validate, and turns input that cannot be parsed into findings instead of failures.

#include "edi_core.hpp"
#include "edi_detect.hpp"
#include "edi_xml.hpp"

#include <string>
#include <vector>

namespace edi {

struct ValidationRow {
	std::string kind;     // "xsd", "syntax" (unreadable XML/PDF/unknown), "limit", "pdf", "edi-syntax"
	std::string severity; // "error"; EDI quirks read through: "warning"; not checked: "info"
	std::string location; // XPath, or the parser's location
	std::string rule;     // "xsd.*", or the parse rule ("xml.malformed", "limit.nodes", ...)
	std::string message;
};

struct DocumentValidation {
	size_t document_index = 0;
	bool file_level = false; // a row without a document (document_index NULL in SQL): the file could not be read,
	                         // or an EDI interchange's own findings (UNZ/IEA counts, charset), once per interchange
	std::string schema; // schema id used, "" if none applied
	std::vector<ValidationRow> rows;
};

//! The schema id for a detected document: CII invoices by profile (XRECHNUNG -> cii-en16931, its
//! extension and EXTENDED(-CTC-FR) -> cii-extended, an unknown CII profile -> cii-extended),
//! UBL by root (Invoice, CreditNote). "" when no schema applies.
std::string SchemaFor(const Detection &detection, const XmlDocument &doc);

//! Validate every business document in `bytes`. Never throws for invalid or unreadable input
//! (a row with kind syntax/limit/pdf instead); rethrows cancellation. `schema` overrides the
//! choice for every document ("" = by detection); an unknown id throws EdiError
//! rule validate.schema (a usage error).
std::vector<DocumentValidation> ValidateDocuments(ByteView bytes, ParseContext &ctx, const std::string &schema = "",
                                                  size_t max_violations = 1000);

//! Comma-separated ids of all schemas, in registry order (for messages and docs).
std::string KnownSchemas();

//! The row for a diagnostic raised before validation (parse error, a limit): kind syntax/limit/pdf.
ValidationRow FindingFor(const Diagnostic &d);

} // namespace edi
