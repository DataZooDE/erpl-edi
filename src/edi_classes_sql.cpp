// One ClassSpec per reader (ADR 0008, decision 1).
#include "edi_classes_sql.hpp"
#include "edi_invoice_value.hpp"
#include "edi_types.hpp"

namespace duckdb {

namespace {

// ---- invoice: the hand-written model (read_invoice) ---------------------------------------------------------------

LogicalType InvoiceType() {
	static const LogicalType type = ParseEdiType(EdiInvoiceTypeSql());
	return type;
}

Value InvoiceValue(const edi::ParsedDocument &doc, const LogicalType &type, std::vector<edi::Diagnostic> &warnings,
                   ClientContext *context) {
	return InvoiceToValue(*doc.invoice, type, warnings, context); // with its core fields (map.missing)
}

void InvoiceMinimum(const edi::ParsedDocument &, std::vector<edi::Diagnostic> &) {
	// checked in InvoiceToValue (MissingCoreFields), on the converted values
}

idx_t InvoiceRowBytes(const edi::ParsedDocument &doc) {
	return 4096 + 1024 * (doc.invoice ? doc.invoice->lines.size() : 0);
}

} // namespace

const vector<ClassSpec> &ClassSpecs() {
	static const vector<ClassSpec> SPECS = {
	    {edi::FindClass("invoice"), "read_invoice", "not_an_invoice", "read.not_an_invoice", InvoiceType, InvoiceValue,
	     InvoiceMinimum, InvoiceRowBytes, false,
	     "Read e-invoices into the canonical EN 16931 invoice model: one row per document with status (ok, "
	     "warning, unmapped, not_an_invoice, unrecognised, error) and typed columns (number, issue_date, seller, "
	     "buyer, totals, lines, ...) of the edi_invoice type, from ZUGFeRD/Factur-X PDFs and XML, XRechnung CII "
	     "and UBL, and Peppol BIS Billing 3 alike. Same arguments as read_document; include_raw := true adds the "
	     "raw column (the source tree as VARIANT).",
	     "SELECT filename, status, number, seller.name, totals.payable FROM read_invoice('inbox/**', "
	     "ignore_errors := true)"},
	};
	return SPECS;
}

const ClassSpec *FindClassSpec(const string &cls) {
	for (auto &s : ClassSpecs()) {
		if (cls == s.info->name) {
			return &s;
		}
	}
	return nullptr;
}

bool HasModel(const edi::ParsedDocument &doc) {
	return doc.invoice != nullptr || doc.model != nullptr;
}

} // namespace duckdb
