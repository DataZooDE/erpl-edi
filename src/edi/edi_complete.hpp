#pragma once
// Before an invoice is written (ADR 0005): absent values, defaults, computed amounts and the checks a portal would
// reject. The writers (edi_write.hpp) only serialise what this has prepared. No DuckDB.

#include "edi_core.hpp"
#include "edi_model.hpp"

#include <string>
#include <vector>

namespace edi {

enum class WriteFormat { XRechnung, Peppol, Ubl, Cii };
enum class WriteSyntax { Ubl, Cii };

struct WriteRequest {
	WriteFormat format = WriteFormat::Ubl;
	WriteSyntax syntax = WriteSyntax::Ubl;
	bool allow_lossy = false;
};

//! Parses "xrechnung", "peppol", "ubl", "cii" with an optional syntax ("" = the format's default). Throws EdiError
//! write.usage for anything else, naming what is possible.
WriteRequest ParseWriteRequest(const std::string &format, const std::string &syntax, bool allow_lossy);
const char *FormatName(WriteFormat format);

//! Problems are DiagKind::Write diagnostics: location is the model path with 1-based list positions
//! ("lines[2].unit"), rule one of write.missing / write.total / write.value / write.code / write.not_carried, the
//! message says what is wrong and what to do. Severity Error stops the invoice; Warning does not.
//! `inv` is brought into the form the writers expect: blank values cleared, absent list entries removed, numbers in
//! canonical text, defaults and computed amounts filled in, specification_id and business_process set for the format.
std::vector<Diagnostic> CompleteInvoice(Invoice &inv, const WriteRequest &request);

//! Whether the (completed) invoice is written with the extension (UBL: XRechnung extension; CII: EXTENDED profile).
bool UsesExtension(const Invoice &inv, const WriteRequest &request);

struct WriteOutcome {
	std::string xml;                       // empty when an error stopped it
	std::vector<Diagnostic> problems;      // errors and warnings, in the order found
	bool ok() const;
};

//! CompleteInvoice, then the writer, then the XSD check of the result. Never throws for a problem of the invoice.
WriteOutcome WriteInvoice(Invoice inv, const WriteRequest &request);

} // namespace edi
