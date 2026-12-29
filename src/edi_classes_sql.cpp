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

Value InvoiceValue(const ClassSpec &, const edi::ParsedDocument &doc, const LogicalType &type,
                   std::vector<edi::Diagnostic> &warnings, ClientContext *context) {
	return InvoiceToValue(*doc.invoice, type, warnings, context); // with its core fields (map.missing)
}

void InvoiceMinimum(const ClassSpec &, const edi::ParsedDocument &, std::vector<edi::Diagnostic> &) {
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
Value ModelValue(const ClassSpec &spec, const edi::ParsedDocument &doc, const LogicalType &type,
                 std::vector<edi::Diagnostic> &warnings, ClientContext *context) {
	return FieldsToValue(spec.info->fields(), edi::ModelObject(*doc.model), type, warnings, context);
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
void DespatchMinimum(const ClassSpec &, const edi::ParsedDocument &doc, std::vector<edi::Diagnostic> &warnings) {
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

// ---- orders, order changes, order responses, delivery schedules ----------------------------------------------------

LogicalType OrderSqlType() {
	static const LogicalType type = ParseEdiType(edi::SqlType(edi::OrderFields()));
	return type;
}

LogicalType OrderChangeType() {
	static const LogicalType type = ParseEdiType(edi::SqlType(edi::OrderChangeFields()));
	return type;
}

LogicalType OrderResponseType() {
	static const LogicalType type = ParseEdiType(edi::SqlType(edi::OrderResponseFields()));
	return type;
}

LogicalType DeliveryScheduleType() {
	static const LogicalType type = ParseEdiType(edi::SqlType(edi::DeliveryScheduleFields()));
	return type;
}

//! number, issue date and one line, for an order and an order change (ADR 0008, Surface).
void OrderMinimum(const ClassSpec &spec, const edi::ParsedDocument &doc, std::vector<edi::Diagnostic> &warnings) {
	auto &o = std::get<edi::Order>(*doc.model);
	auto the = string("the ") + spec.info->noun;
	if (o.number.empty()) {
		MissingField(warnings, "number", the + " has no number");
	}
	if (o.issue_date.empty()) {
		MissingField(warnings, "issue_date", the + " has no issue date");
	}
	if (o.lines.empty()) {
		MissingField(warnings, "lines", the + " has no line");
	}
}

idx_t OrderRowBytes(const edi::ParsedDocument &doc) {
	return 4096 + 1024 * std::get<edi::Order>(*doc.model).lines.size();
}

//! order reference and response code (ADR 0008, Surface).
void OrderResponseMinimum(const ClassSpec &, const edi::ParsedDocument &doc, std::vector<edi::Diagnostic> &warnings) {
	auto &r = std::get<edi::OrderResponse>(*doc.model);
	if (r.order_reference.empty()) {
		MissingField(warnings, "order_reference", "the order response names no order");
	}
	if (r.response_code.empty()) {
		MissingField(warnings, "response_code", "the order response has no response code the reader maps");
	}
}

idx_t OrderResponseRowBytes(const edi::ParsedDocument &doc) {
	return 4096 + 1024 * std::get<edi::OrderResponse>(*doc.model).lines.size();
}

//! number and one item (ADR 0008, Surface).
void DeliveryScheduleMinimum(const ClassSpec &, const edi::ParsedDocument &doc, std::vector<edi::Diagnostic> &warnings) {
	auto &d = std::get<edi::DeliverySchedule>(*doc.model);
	if (d.number.empty()) {
		MissingField(warnings, "number", "the delivery schedule has no number");
	}
	if (d.items.empty()) {
		MissingField(warnings, "items", "the delivery schedule has no item");
	}
}

idx_t DeliveryScheduleRowBytes(const edi::ParsedDocument &doc) {
	auto &d = std::get<edi::DeliverySchedule>(*doc.model);
	idx_t n = d.items.size();
	for (auto &it : d.items) {
		n += it.schedule.size() / 4;
	}
	return 4096 + 1024 * n;
}

} // namespace

const vector<ClassSpec> &ClassSpecs() {
	static const vector<ClassSpec> SPECS = {
	    {edi::FindClass("invoice"), "read_invoice", "not_an_invoice", "read.not_an_invoice", InvoiceType, InvoiceValue,
	     InvoiceMinimum, InvoiceRowBytes,
	     "Read e-invoices into the canonical EN 16931 invoice model: one row per document with status (ok, "
	     "warning, unmapped, not_an_invoice, unrecognised, error) and typed columns (number, issue_date, seller, "
	     "buyer, totals, lines, ...) of the edi_invoice type, from ZUGFeRD/Factur-X PDFs and XML, XRechnung CII "
	     "and UBL, and Peppol BIS Billing 3 alike. Same arguments as read_document; include_raw := true adds the "
	     "raw column (the source tree as VARIANT), include_segments := true the segments column.",
	     "SELECT filename, status, number, seller.name, totals.payable FROM read_invoice('inbox/**', "
	     "ignore_errors := true)"},
	    {edi::FindClass("despatch_advice"), "read_despatch_advice", "not_a_despatch_advice", "read.not_a_despatch_advice",
	     DespatchAdviceType, ModelValue, DespatchMinimum, DespatchRowBytes,
	     "Read despatch advices (ASN, advance ship notice: EDIFACT DESADV, X12 856, Peppol BIS / UBL DespatchAdvice) "
	     "into the despatch advice model (preview: fields may still be renamed): one row per document with status "
	     "(ok, warning, unmapped, not_a_despatch_advice, unrecognised, error) and typed columns (number, supplier, "
	     "customer, shipment, packages with their SSCCs, lines with order reference, article, quantity and unit). "
	     "Same arguments as read_document; include_raw := true adds the raw column, include_segments := true the "
	     "segments column.",
	     "SELECT number, l.package_id, l.ssccs, l.quantity FROM read_despatch_advice('asn/**', ignore_errors := true), "
	     "unnest(lines) AS u(l)"},
	    {edi::FindClass("order"), "read_order", "not_an_order", "read.not_an_order", OrderSqlType, ModelValue, OrderMinimum,
	     OrderRowBytes,
	     "Read purchase orders (EDIFACT ORDERS, X12 850, Peppol BIS / UBL Order) into the order model (preview: "
	     "fields may still be renamed): one row per document with status (ok, warning, unmapped, not_an_order, "
	     "unrecognised, error) and typed columns (number, issue_date, buyer, seller, delivery_party, totals, lines "
	     "with article, quantity, unit and price). Order changes have their own reader, read_order_change. Same "
	     "arguments as read_document; include_raw := true adds the raw column, include_segments := true the "
	     "segments column.",
	     "SELECT number, buyer.name, l.item.standard_id.id, l.quantity, l.unit FROM read_order('orders/**', "
	     "ignore_errors := true), unnest(lines) AS u(l)"},
	    {edi::FindClass("order_change"), "read_order_change", "not_an_order_change", "read.not_an_order_change",
	     OrderChangeType, ModelValue, OrderMinimum, OrderRowBytes,
	     "Read order changes (Peppol BIS / UBL OrderChange; EDIFACT ORDCHG and X12 860 are not mapped yet) into the "
	     "order model plus the change fields (preview: fields may still be renamed): one row per document with "
	     "status (ok, warning, unmapped, not_an_order_change, unrecognised, error), sequence_number, "
	     "order_reference and lines with status_code and line_status (added, deleted, changed, unchanged). Same "
	     "arguments as read_document; include_raw := true adds the raw column, include_segments := true the "
	     "segments column.",
	     "SELECT order_reference, sequence_number, l.id, l.line_status, l.quantity FROM "
	     "read_order_change('orders/**', ignore_errors := true), unnest(lines) AS u(l)"},
	    {edi::FindClass("order_response"), "read_order_response", "not_an_order_response", "read.not_an_order_response",
	     OrderResponseType, ModelValue, OrderResponseMinimum, OrderResponseRowBytes,
	     "Read order responses (order confirmations, purchase order acknowledgements: X12 855, Peppol BIS / UBL "
	     "OrderResponse; EDIFACT ORDRSP is not mapped yet) into the order response model (preview: fields may still "
	     "be renamed): one row per document with status (ok, warning, unmapped, not_an_order_response, "
	     "unrecognised, error), response_code and response (accepted, rejected, conditionally_accepted), "
	     "order_reference and lines with line_status, status_detail (the X12 ACK codes) and quantity. Same "
	     "arguments as read_document; include_raw := true adds the raw column, include_segments := true the "
	     "segments column.",
	     "SELECT order_reference, response, l.order_line_id, l.line_status FROM read_order_response('inbox/**', "
	     "ignore_errors := true), unnest(lines) AS u(l) WHERE l.line_status IS DISTINCT FROM 'accepted'"},
	    {edi::FindClass("delivery_schedule"), "read_delivery_schedule", "not_a_delivery_schedule",
	     "read.not_a_delivery_schedule", DeliveryScheduleType, ModelValue, DeliveryScheduleMinimum,
	     DeliveryScheduleRowBytes,
	     "Read delivery schedules (forecast, planning schedule, release: X12 830; X12 862, EDIFACT DELFOR and DELJIT "
	     "are not mapped yet) into the delivery schedule model (preview: fields may still be renamed): one row per "
	     "document with status (ok, warning, unmapped, not_a_delivery_schedule, unrecognised, error), horizon, "
	     "buyer and items with their schedule lines (period, period_type, commitment, quantity and unit as written; "
	     "never spread over weeks). Same arguments as read_document; include_raw := true adds the raw column, "
	     "include_segments := true the segments column.",
	     "SELECT it.item.standard_id.id, sl.period.start_date, sl.quantity, sl.unit FROM "
	     "read_delivery_schedule('forecast/**', ignore_errors := true), unnest(items) AS u(it), "
	     "unnest(it.schedule) AS v(sl)"},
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
