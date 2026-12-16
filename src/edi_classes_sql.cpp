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

// ---- despatch advice: from its descriptor table (ADR 0008, decision 3) ---------------------------------------------

LogicalType DespatchAdviceType() {
	static const LogicalType type = ParseEdiType(edi::SqlType(edi::DespatchAdviceFields()));
	return type;
}

//! The class columns of any descriptor class, walked from its table.
Value ModelValue(const edi::ParsedDocument &doc, const LogicalType &type, std::vector<edi::Diagnostic> &warnings,
                 ClientContext *context) {
	auto info = edi::FindClass(doc.detection.document_class);
	return FieldsToValue(info->fields(), edi::ModelObject(*doc.model), type, warnings, context);
}

void MissingField(std::vector<edi::Diagnostic> &warnings, const char *path, const string &what) {
	for (auto &w : warnings) {
		if (w.location == path) {
			return; // a map.value warning already says why it is NULL
		}
	}
	edi::Diagnostic d;
	d.kind = edi::DiagKind::Mapping;
	d.severity = edi::Severity::Warning;
	d.rule = "map.missing";
	d.location = path;
	d.message = what + "; " + path + " is NULL";
	warnings.push_back(std::move(d));
}

//! number and one line (ADR 0008, Surface).
void DespatchMinimum(const edi::ParsedDocument &doc, std::vector<edi::Diagnostic> &warnings) {
	auto &d = std::get<edi::DespatchAdvice>(*doc.model);
	if (d.number.empty()) {
		MissingField(warnings, "number", "the despatch advice has no number");
	}
	if (d.lines.empty()) {
		MissingField(warnings, "lines", "the despatch advice has no line");
	}
}

idx_t DespatchRowBytes(const edi::ParsedDocument &doc) {
	auto &d = std::get<edi::DespatchAdvice>(*doc.model);
	return 4096 + 1024 * (d.lines.size() + d.packages.size());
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
	    {edi::FindClass("despatch_advice"), "read_despatch_advice", "not_a_despatch_advice", "read.not_a_despatch_advice",
	     DespatchAdviceType, ModelValue, DespatchMinimum, DespatchRowBytes, false,
	     "Read despatch advices (ASN, advance ship notice: EDIFACT DESADV, X12 856, Peppol BIS / UBL DespatchAdvice) "
	     "into the despatch advice model (preview: fields may still be renamed): one row per document with status "
	     "(ok, warning, unmapped, not_a_despatch_advice, unrecognised, error) and typed columns (number, supplier, "
	     "customer, shipment, packages with their SSCCs, lines with order reference, article, quantity and unit). "
	     "Same arguments as read_document; include_raw := true adds the raw column.",
	     "SELECT number, l.package_id, l.ssccs, l.quantity FROM read_despatch_advice('asn/**', ignore_errors := true), "
	     "unnest(lines) AS u(l)"},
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
