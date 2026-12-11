#pragma once

// The document pipeline: bytes -> detection -> parse -> canonical document (JSON) +
// raw view (JSON). One entry point for the DuckDB layer and for tests.

#include "edi_core.hpp"
#include "edi_detect.hpp"
#include "edi_model.hpp"

#include <string>
#include <vector>

namespace edi {

struct ParseOptions {
	std::string format = "auto"; // "auto" or a Detection::format / syntax to insist on
	bool include_raw = true;
};

struct ParsedDocument {
	Detection detection;
	std::string document_json;   // canonical class as JSON ("" if the class has no mapping)
	std::string raw_json;        // grouped raw view ("" if not requested or not available)
	std::vector<Diagnostic> warnings;
};

//! Parse every business document in `bytes` (one for XML and PDF; EDI interchanges
//! will give one per message). Throws EdiError for input that cannot be read at all.
std::vector<ParsedDocument> ParseDocuments(ByteView bytes, ParseContext &ctx, const ParseOptions &options);

//! Serialise an invoice as JSON for the edi_invoice SQL type. Empty strings and
//! empty lists are omitted (they become SQL NULL); binary attachment content is
//! written with \xHH escapes so a VARCHAR -> BLOB cast restores the bytes.
std::string InvoiceToJson(const Invoice &invoice);

//! File names under which e-invoices are embedded in PDF/A-3 (lower case), in order
//! of preference: factur-x.xml, zugferd-invoice.xml, xrechnung.xml, order-x.xml.
bool IsEinvoiceAttachmentName(const std::string &name);

} // namespace edi
