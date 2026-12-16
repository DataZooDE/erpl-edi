#pragma once
// Before an invoice is written (ADR 0005): absent values, defaults, computed amounts and the checks a portal would
// reject. The writers (edi_write.hpp) only serialise what this has prepared. No DuckDB.

#include "edi_core.hpp"
#include "edi_model.hpp"
#include "edi_write_edi.hpp"

#include <functional>
#include <string>
#include <vector>

namespace edi {

enum class WriteFormat { XRechnung, Peppol, Ubl, Cii, Edifact, X12, Ksef };
//! EDIFACT INVOIC or X12 810 (ADR 0006): no EN 16931 business rules, an envelope around the message.
inline bool IsEdi(WriteFormat f) {
	return f == WriteFormat::Edifact || f == WriteFormat::X12;
}
enum class WriteSyntax { Ubl, Cii };
//! ZUGFeRD / Factur-X profiles a PDF is written in (ADR 0007). MINIMUM and BASIC WL are not invoices in Germany.
enum class ZugferdProfile { En16931, XRechnung, Extended };

struct WriteRequest {
	WriteFormat format = WriteFormat::Ubl;
	WriteSyntax syntax = WriteSyntax::Ubl;
	bool allow_lossy = false;
	//! zugferd: the XML of a ZUGFeRD / Factur-X PDF. It is CII (format Cii, or XRechnung for that profile) with the
	//! profile's BT-24; the PDF around it is the caller's (rust/erpl-edi-rs).
	bool zugferd = false;
	ZugferdProfile profile = ZugferdProfile::En16931;
};

//! Parses "xrechnung", "peppol", "ubl", "cii", "zugferd", "edifact", "x12", "ksef" with an optional syntax ("" = the format's default) and, for
//! zugferd only, a profile ("" = en16931). Throws EdiError write.usage for anything else, naming what is possible.
WriteRequest ParseWriteRequest(const std::string &format, const std::string &syntax, bool allow_lossy,
                               const std::string &profile = "");
const char *FormatName(WriteFormat format);
//! The name a user wrote: "zugferd" for a ZUGFeRD request, else FormatName(format).
std::string RequestName(const WriteRequest &request);
const char *ProfileName(ZugferdProfile profile);

//! Problems are DiagKind::Write diagnostics: location is the model path with 1-based list positions
//! ("lines[2].unit"), rule one of write.missing / write.total / write.value / write.code / write.not_carried, the
//! message says what is wrong and what to do. Severity Error stops the invoice; Warning does not.
//! `inv` is brought into the form the writers expect: blank values cleared, absent list entries removed, numbers in
//! canonical text, defaults and computed amounts filled in, specification_id and business_process set for the format.
std::vector<Diagnostic> CompleteInvoice(Invoice &inv, const WriteRequest &request);

//! Whether the (completed) invoice is written with the extension (UBL: XRechnung extension; CII: EXTENDED profile).
bool UsesExtension(const Invoice &inv, const WriteRequest &request);

struct WriteOutcome {
	std::string payload;                   // the document's bytes; empty when an error stopped it
	std::vector<Diagnostic> problems;      // errors and warnings, in the order found
	Invoice invoice;                       // the completed invoice the XML was written from (when ok)
	std::vector<std::string> dropped;      // model paths the XML could not hold (only under allow_lossy, when ok)
	bool ok() const;
};

//! Every text field of the invoice with its model path ("lines[2].item.name", lists 1-based), in model order.
void VisitInvoiceStrings(Invoice &inv, const std::function<void(const std::string &, std::string &)> &visit);

//! CompleteInvoice, then the writer, then the XSD check of the result. Never throws for a problem of the invoice.
WriteOutcome WriteInvoice(Invoice inv, const WriteRequest &request);

//! CompleteInvoice, then the EDIFACT or X12 writer with this envelope (request.format Edifact or X12), then the
//! self-check: the interchange is read back with the E1a reader and compared with the completed invoice on every path
//! it carries (ADR 0006 decision 17); a difference is write.internal.
WriteOutcome WriteEdiInvoice(Invoice inv, const WriteRequest &request, const EdiWriteEnvelope &envelope);

} // namespace edi
