#pragma once

// The document pipeline: bytes -> detection -> parse -> canonical document (JSON) +
// raw view (JSON). One entry point for the DuckDB layer and for tests.

#include "edi_classes.hpp"
#include "edi_core.hpp"
#include "edi_detect.hpp"
#include "edi_model.hpp"
#include "edi_scope.hpp"
#include "edi_xml.hpp"

#include <memory>

#include <string>
#include <vector>

namespace edi {

struct ParseOptions {
	std::string format = "auto"; // "auto" or a Detection::format / syntax to insist on
	bool include_raw = true;
	bool keep_xml = false;      // keep the parsed XML tree in ParsedDocument::xml (validation)
	bool map = true;            // map to the canonical class (off: detection, raw and xml only)
	bool document_json = true;  // also serialise the canonical document as JSON (read_document)
	//! The class a class reader wants (read_invoice: "invoice"); "" maps every class (read_document). A document of
	//! another class is not mapped and carries no mapping finding, only a map.not_yet note when its class has no
	//! mapping at all, as released (ADR 0008, crew F6).
	std::string wanted_class;
	//! EDI: keep each message's segments and where they stand (ParsedDocument::segments).
	bool include_segments = false;
};

struct ParsedDocument {
	Detection detection;
	std::string document_json;   // canonical class as JSON ("" if not mapped or not requested)
	std::shared_ptr<const Invoice> invoice; // the mapped invoice (class "invoice" with a mapping), when options.map
	//! Any other mapped class (ADR 0008, decision 2), through the (class, syntax) table of edi_classes. The invoice
	//! moves into it when E2 writing lands.
	std::shared_ptr<const ClassModel> model;
	std::string raw_json;        // grouped raw view ("" if not requested or not available)
	//! EDI with options.include_segments, for every message that could be read (ADR 0012); null otherwise.
	std::shared_ptr<const EdiSegments> segments;
	std::vector<Diagnostic> warnings;
	std::shared_ptr<const XmlDocument> xml; // the business document's XML tree, when keep_xml
	//! One message of an EDI file that cannot be read (ADR 0006, decision 6): detection and the position in the file
	//! are kept, the other messages are read. XML and PDF documents fail as a whole (EdiError) instead.
	bool failed = false;
	Diagnostic error;
	//! EDI: the first `envelope_warnings` entries of `warnings` are the interchange's (UNZ/IEA counts, charset), copied
	//! onto every message so that each row's status shows them. `first_of_interchange` marks the one message that
	//! validate_document reports them for, once, as an envelope row.
	size_t envelope_warnings = 0;
	bool first_of_interchange = false;
	//! Findings of interchanges that hold no message (UNB..UNZ with UNZ+1): validate_document reports them as envelope
	//! rows with the next message, or the last one of the file.
	std::vector<Diagnostic> orphan_envelope_warnings;
};

//! Parse every business document in `bytes` (one for XML and PDF; one per message for EDIFACT and X12, across all
//! interchanges of the file). Throws EdiError for input that cannot be read at all.
std::vector<ParsedDocument> ParseDocuments(ByteView bytes, ParseContext &ctx, const ParseOptions &options);

//! Serialise an invoice as JSON for the edi_invoice SQL type. Empty strings and
//! empty lists are omitted (they become SQL NULL); binary attachment content is
//! written with \xHH escapes so a VARCHAR -> BLOB cast restores the bytes.
std::string InvoiceToJson(const Invoice &invoice);

//! File names under which e-invoices are embedded in PDF/A-3 (lower case), in order
//! of preference: factur-x.xml, zugferd-invoice.xml, xrechnung.xml, order-x.xml.
bool IsEinvoiceAttachmentName(const std::string &name);

} // namespace edi
