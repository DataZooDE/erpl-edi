// ADR 0005: writing XRechnung, Peppol, CII and UBL from SQL rows. The input is matched by name with the invoice
// model (bind time: unknown names and wrong shapes), every scalar arrives as text (no float noise), and the core
// (edi_complete, edi_write_*) computes, checks, writes and validates. This file turns rows into edi::Invoice, problems
// into messages, and owns the files of COPY.
#include "erpl_edi_functions.hpp"
#include "edi_files.hpp"
#include "edi_invoice_row.hpp"
#include "edi_types.hpp"

#include "edi_complete.hpp"
#include "edi_constant_args.hpp"
#include "edi_write_ksef.hpp"
#include "zugferd_pdf.hpp"
#include "edi_llm_sql.hpp"

#include "duckdb/common/file_system.hpp"
#include "duckdb/common/random_engine.hpp"
#include "duckdb/function/copy_function.hpp"
#include "duckdb/function/scalar_function.hpp"
#include "duckdb/main/client_context.hpp"
#include "duckdb/transaction/meta_transaction.hpp"
#include "duckdb/common/types/time.hpp"
#include "duckdb/common/types/timestamp.hpp"
#include "duckdb/main/extension/extension_loader.hpp"
#include "duckdb/parser/parser.hpp"
#include "duckdb/parser/statement/copy_statement.hpp"
#include "duckdb/planner/expression/bound_function_expression.hpp"

#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#include <algorithm>
#include <filesystem>
#include <mutex>
#include <stdexcept>
#include <variant>

#ifndef EXT_VERSION_ERPL_EDI
#define ERPL_EDI_WRITE_VERSION "dev"
#else
#define ERPL_EDI_WRITE_VERSION EXT_VERSION_ERPL_EDI
#endif

namespace duckdb {

namespace {

using edi::Diagnostic;
using edi::Severity;
using edi::WriteFormat;
using edi::WriteRequest;

//! A STRUCT child's name as text (an Identifier on DuckDB 2.0).
string N(const Identifier &name) {
	return name.GetIdentifierName();
}

const LogicalType &InvoiceType() {
	static const LogicalType type = ParseEdiType(EdiInvoiceTypeSql());
	return type;
}

// ---- input shape (bind time) ----------------------------------------------------------------------------------------

//! Columns of read_invoice that are not invoice fields: a row of read_invoice can be written as it is.
const char *const READER_COLUMNS[] = {"filename", "document_index", "status",  "format", "syntax", "container",
                                      "version",  "profile",        "raw",     "segments", "warnings", "error",
                                      nullptr};

bool IsReaderColumn(const string &name) {
	for (auto c = READER_COLUMNS; *c; c++) {
		if (StringUtil::CIEquals(name, *c)) {
			return true;
		}
	}
	return false;
}

//! Names people use for a model field, and where it is in the model.
const char *const ALIASES[][2] = {
    {"street", "address.lines (a list: ['Hauptstr. 1'])"},
    {"street_name", "address.lines (a list: ['Hauptstr. 1'])"},
    {"address_line", "address.lines (a list: ['Hauptstr. 1'])"},
    {"strasse", "address.lines (a list: ['Hauptstr. 1'])"},
    {"zip", "address.postcode"},
    {"zip_code", "address.postcode"},
    {"zipcode", "address.postcode"},
    {"postal_code", "address.postcode"},
    {"plz", "address.postcode"},
    {"town", "address.city"},
    {"ort", "address.city"},
    {"country_code", "address.country"},
    {"vat", "vat_id"},
    {"vat_number", "vat_id"},
    {"vat_no", "vat_id"},
    {"ust_id", "vat_id"},
    {"ustid", "vat_id"},
    {"email", "contact.email (or electronic_address: {'scheme': 'EM', 'id': ...})"},
    {"mail", "contact.email"},
    {"phone", "contact.phone"},
    {"telephone", "contact.phone"},
    {"qty", "quantity"},
    {"uom", "unit"},
    {"unit_code", "unit"},
    {"unit_of_measure", "unit"},
    {"unit_price", "price.net (write price: {'net': ...})"},
    {"net_price", "price.net (write price: {'net': ...})"},
    {"tax_rate", "vat.rate (write vat: {'category': 'S', 'rate': 19})"},
    {"vat_category", "vat.category (write vat: {'category': 'S', 'rate': 19})"},
    {"invoice_number", "number"},
    {"invoice_no", "number"},
    {"invoice_id", "number"},
    {"invoice_date", "issue_date"},
    {"date", "issue_date"},
    {"currency_code", "currency"},
    {"items", "lines"},
    {"positions", "lines"},
    {"line_items", "lines"},
    {"invoice_lines", "lines"},
    {"total", "totals.payable (computed when NULL)"},
    {"amount_due", "totals.payable (computed when NULL)"},
    {"grand_total", "totals.payable (computed when NULL)"},
    {"iban", "payment.accounts (write accounts: [{'iban': ...}])"},
    {"leitweg_id", "buyer_reference"},
    {"leitweg", "buyer_reference"},
};

string Hint(const string &name, const child_list_t<LogicalType> &known) {
	for (auto &a : ALIASES) {
		if (StringUtil::CIEquals(name, a[0])) {
			return "; it is " + string(a[1]);
		}
	}
	// the whole names, not DuckDB's prefix score: that offers 'tax_representative' for 'target'
	auto lower = StringUtil::Lower(name);
	idx_t limit = MaxValue<idx_t>(2, name.size() / 3), best_distance = limit + 1;
	string best;
	for (auto &k : known) {
		auto candidate = N(k.first);
		auto d = StringUtil::LevenshteinDistance(StringUtil::Lower(candidate), lower);
		if (d < best_distance) {
			best_distance = d;
			best = candidate;
		}
	}
	return best.empty() ? string() : "; did you mean '" + best + "'?";
}

bool IsNested(const LogicalType &t) {
	auto id = t.id();
	return id == LogicalTypeId::STRUCT || id == LogicalTypeId::LIST || id == LogicalTypeId::ARRAY ||
	       id == LogicalTypeId::MAP || id == LogicalTypeId::UNION;
}

const LogicalType &ListChild(const LogicalType &t) {
	return t.id() == LogicalTypeId::ARRAY ? ArrayType::GetChildType(t) : ListType::GetChildType(t);
}

//! Compares a given type with the model type at `path`, collecting every mismatch.
bool Skipped(const string &name, const vector<string> &skip) {
	for (auto &s : skip) {
		if (StringUtil::CIEquals(name, s)) {
			return true;
		}
	}
	return false;
}

void CheckShape(const LogicalType &given, const LogicalType &model, const string &path, vector<string> &errors,
                const vector<string> &skip_columns) {
	if (given.id() == LogicalTypeId::SQLNULL) {
		return;
	}
	const string at = path.empty() ? "the invoice" : path;
	switch (model.id()) {
	case LogicalTypeId::STRUCT: {
		if (given.id() != LogicalTypeId::STRUCT) {
			auto first = N(StructType::GetChildTypes(model)[0].first);
			errors.push_back(path.empty() ? "the invoice is a row or a STRUCT, got " + given.ToString() +
			                                    ": pass the row, as in SELECT to_xrechnung(b) FROM billing b"
			                              : at + " is a STRUCT, got " + given.ToString() + ": write {'" + first + "': ...}");
			return;
		}
		auto &known = StructType::GetChildTypes(model);
		for (auto &c : StructType::GetChildTypes(given)) {
			if (path.empty() && (IsReaderColumn(N(c.first)) || Skipped(N(c.first), skip_columns))) {
				continue;
			}
			const LogicalType *match = nullptr;
			for (auto &k : known) {
				if (StringUtil::CIEquals(N(k.first), N(c.first))) {
					match = &k.second;
					break;
				}
			}
			auto child_path = path.empty() ? N(c.first) : path + "." + N(c.first);
			if (!match) {
				auto msg = "'" + child_path + "' is not a field of the invoice model" + Hint(N(c.first), known);
				if (path.empty()) {
					msg += "; if it is not meant for the invoice, leave it out: SELECT * EXCLUDE (" + N(c.first) + ") ...";
				}
				errors.push_back(msg + " (erpl_edi_model() lists every field)");
				continue;
			}
			CheckShape(c.second, *match, child_path, errors, skip_columns);
		}
		return;
	}
	case LogicalTypeId::LIST:
		if (given.id() != LogicalTypeId::LIST && given.id() != LogicalTypeId::ARRAY) {
			errors.push_back(at + " is a list, got " + given.ToString() + ": write [x], or list(x) over the rows");
			return;
		}
		CheckShape(ListChild(given), ListType::GetChildType(model), path + "[]", errors, skip_columns);
		return;
	default:
		if (IsNested(given)) {
			errors.push_back(at + " is a single value (" + model.ToString() + "), got " + given.ToString());
		}
		return;
	}
}

void ThrowShape(const string &caller, const vector<string> &errors) {
	if (errors.empty()) {
		return;
	}
	string msg = caller + ": the input does not fit the invoice model:";
	for (idx_t i = 0; i < errors.size() && i < 10; i++) {
		msg += "\n  " + errors[i];
	}
	if (errors.size() > 10) {
		msg += "\n  ... and " + std::to_string(errors.size() - 10) + " more";
	}
	throw BinderException(msg);
}

// ---- rows into invoices -----------------------------------------------------------------------------------------------

//! A view of an input value, looked up by name case-insensitively. Absent = NULL or not given.
class In {
public:
	In() = default;
	explicit In(const Value *v) : v_(v && !v->IsNull() ? v : nullptr) {
	}
	In operator[](const char *name) const {
		if (!v_ || v_->type().id() != LogicalTypeId::STRUCT) {
			return In();
		}
		auto &types = StructType::GetChildTypes(v_->type());
		auto &children = StructValue::GetChildren(*v_);
		for (idx_t i = 0; i < types.size(); i++) {
			if (StringUtil::CIEquals(N(types[i].first), name)) {
				return In(&children[i]);
			}
		}
		return In();
	}
	bool Present() const {
		return v_ != nullptr;
	}
	//! The value as text: DECIMAL exactly, DOUBLE as its shortest text, DATE as YYYY-MM-DD, BLOB as its bytes.
	string Str() const {
		if (!v_ || IsNested(v_->type())) {
			return string();
		}
		if (v_->type().id() == LogicalTypeId::BLOB) {
			return StringValue::Get(*v_);
		}
		return v_->DefaultCastAs(LogicalType::VARCHAR).GetValue<string>();
	}
	vector<In> List() const {
		vector<In> out;
		if (!v_) {
			return out;
		}
		auto id = v_->type().id();
		auto &children = id == LogicalTypeId::LIST    ? ListValue::GetChildren(*v_)
		                 : id == LogicalTypeId::ARRAY ? ArrayValue::GetChildren(*v_)
		                                              : empty_;
		for (auto &c : children) {
			out.emplace_back(&c);
		}
		return out;
	}
	const Value *Raw() const {
		return v_;
	}

private:
	const Value *v_ = nullptr;
	static const vector<Value> empty_;
};
const vector<Value> In::empty_;

class Reader {
public:
	explicit Reader(std::vector<Diagnostic> &problems) : problems_(problems) {
	}

	bool Bool(const In &in, const string &at) {
		if (!in.Present()) {
			return false;
		}
		auto cast = in.Raw()->DefaultTryCastAs(LogicalType::BOOLEAN);
		if (!cast) {
			Diagnostic d;
			d.kind = edi::DiagKind::Write;
			d.rule = "write.value";
			d.location = at;
			d.message = at + ": '" + in.Str() + "' is not true or false";
			problems_.push_back(std::move(d));
			return false;
		}
		return cast->GetValue<bool>();
	}

	//! A tri-state flag of the ksef fields: "true", "false", or "" when NULL.
	string Flag(const In &in, const string &at) {
		if (!in.Present()) {
			return string();
		}
		return Bool(in, at) ? "true" : "false";
	}

	static std::vector<edi::KsefVatAmount> Buckets(const In &in) {
		std::vector<edi::KsefVatAmount> out;
		for (auto &b : in.List()) {
			out.push_back({b["category"].Str(), b["rate"].Str(), b["taxable"].Str(), b["tax"].Str()});
		}
		return out;
	}

	static std::vector<edi::KsefAmountReason> AmountReasons(const In &in) {
		std::vector<edi::KsefAmountReason> out;
		for (auto &e : in.List()) {
			out.push_back({e["amount"].Str(), e["reason"].Str()});
		}
		return out;
	}

	//! A timestamp column as UTC text "YYYY-MM-DD HH:MM:SS[.ffffff]": a TIMESTAMPTZ converted (its text would carry the
	//! session's offset, crew F6), a TIMESTAMP as it is (the model column is UTC), anything else as its text.
	static string Utc(const In &in) {
		auto *v = in.Raw();
		if (v && v->type().id() == LogicalTypeId::TIMESTAMP_TZ) {
			auto t = v->GetValue<timestamp_tz_t>();
			return Value::IsFinite(t) ? Timestamp::ToString(timestamp_t(t.value)) : in.Str();
		}
		return in.Str();
	}

	//! The `ksef` column (ADR 0009 decision 9).
	void Ksef(const In &k, edi::KsefInvoice &out) {
		out.kind = k["kind"].Str();
		out.generated_at = Utc(k["generated_at"]);
		out.system_info = k["system_info"].Str();
		out.issue_place = k["issue_place"].Str();
		auto a = k["annotations"];
		auto &an = out.annotations;
		an.cash_accounting = Flag(a["cash_accounting"], "ksef.annotations.cash_accounting");
		an.self_billing = Flag(a["self_billing"], "ksef.annotations.self_billing");
		an.reverse_charge = Flag(a["reverse_charge"], "ksef.annotations.reverse_charge");
		an.split_payment = Flag(a["split_payment"], "ksef.annotations.split_payment");
		an.triangular = Flag(a["triangular"], "ksef.annotations.triangular");
		an.new_transport = Flag(a["new_transport"], "ksef.annotations.new_transport");
		an.margin_scheme = a["margin_scheme"].Str();
		an.exemption_basis_act = a["exemption_basis_act"].Str();
		an.exemption_basis_directive = a["exemption_basis_directive"].Str();
		an.exemption_basis_other = a["exemption_basis_other"].Str();
		out.buyer_jst = Flag(k["buyer_jst"], "ksef.buyer_jst");
		out.buyer_vat_group = Flag(k["buyer_vat_group"], "ksef.buyer_vat_group");
		out.buyer_customer_number = k["buyer_customer_number"].Str();
		out.buyer_id = k["buyer_id"].Str();
		out.seller_status = k["seller_status"].Str();
		out.seller_eori = k["seller_eori"].Str();
		out.buyer_eori = k["buyer_eori"].Str();
		auto c = k["correction"];
		out.correction.reason = c["reason"].Str();
		out.correction.type = c["type"].Str();
		out.correction.period = c["period"].Str();
		auto adv = k["advance"];
		for (auto &r : adv["invoices"].List()) {
			out.advance.invoices.push_back({r["number"].Str(), r["ksef_number"].Str()});
		}
		for (auto &z : adv["partial"].List()) {
			out.advance.partial.push_back({z["date"].Str(), z["amount"].Str(), z["exchange_rate"].Str()});
		}
		out.advance.vat = Buckets(adv["vat"]);
		out.remaining = Buckets(k["remaining"]);
		auto pay = k["payment"];
		out.payment.paid = Flag(pay["paid"], "ksef.payment.paid");
		out.payment.paid_date = pay["paid_date"].Str();
		for (auto &z : pay["partial"].List()) {
			out.payment.partial.push_back({z["amount"].Str(), z["date"].Str(), z["means"].Str()});
		}
		out.payment.link = pay["link"].Str();
		out.payment.ipksef = pay["ipksef"].Str();
		for (auto &acc : pay["factor_accounts"].List()) {
			out.payment.factor_accounts.push_back(
			    {acc["iban"].Str(), acc["account_number"].Str(), acc["bic"].Str(), acc["name"].Str()});
		}
		out.payment.discount_terms = pay["discount_terms"].Str();
		out.payment.discount_amount = pay["discount_amount"].Str();
		out.settlement.charges = AmountReasons(k["settlement"]["charges"]);
		out.settlement.deductions = AmountReasons(k["settlement"]["deductions"]);
		out.exchange_rate = k["exchange_rate"].Str();
		for (auto &b : k["vat_pln"].List()) {
			out.vat_pln.push_back({b["category"].Str(), b["rate"].Str(), b["tax"].Str()});
		}
		out.fiscal_receipt = Flag(k["fiscal_receipt"], "ksef.fiscal_receipt");
		out.related_parties = Flag(k["related_parties"], "ksef.related_parties");
		out.excise_refund = Flag(k["excise_refund"], "ksef.excise_refund");
	}

	static edi::SchemeId Scheme(const In &in) {
		return {in["scheme"].Str(), in["id"].Str()};
	}

	static std::vector<edi::Note> Notes(const In &in) {
		std::vector<edi::Note> out;
		for (auto &n : in.List()) {
			out.push_back({n["subject_code"].Str(), n["text"].Str()});
		}
		return out;
	}

	static edi::Party Party(const In &in) {
		edi::Party p;
		p.name = in["name"].Str();
		p.trading_name = in["trading_name"].Str();
		for (auto &id : in["ids"].List()) {
			p.ids.push_back(Scheme(id));
		}
		p.legal_id = Scheme(in["legal_id"]);
		p.vat_id = in["vat_id"].Str();
		p.tax_number = in["tax_number"].Str();
		p.legal_info = in["legal_info"].Str();
		p.electronic_address = Scheme(in["electronic_address"]);
		auto a = in["address"];
		for (auto &l : a["lines"].List()) {
			p.address.lines.push_back(l.Str());
		}
		p.address.city = a["city"].Str();
		p.address.postcode = a["postcode"].Str();
		p.address.subdivision = a["subdivision"].Str();
		p.address.country = a["country"].Str();
		auto c = in["contact"];
		p.contact = {c["name"].Str(), c["phone"].Str(), c["email"].Str()};
		return p;
	}

	std::vector<edi::AllowanceCharge> Acs(const In &in, const string &at) {
		std::vector<edi::AllowanceCharge> out;
		auto list = in.List();
		for (idx_t i = 0; i < list.size(); i++) {
			auto &a = list[i];
			edi::AllowanceCharge ac;
			ac.is_charge = Bool(a["is_charge"], at + "[" + std::to_string(i + 1) + "].is_charge");
			ac.amount = a["amount"].Str();
			ac.base_amount = a["base_amount"].Str();
			ac.percent = a["percent"].Str();
			ac.reason = a["reason"].Str();
			ac.reason_code = a["reason_code"].Str();
			ac.vat_category = a["vat_category"].Str();
			ac.vat_rate = a["vat_rate"].Str();
			out.push_back(std::move(ac));
		}
		return out;
	}

	edi::Invoice Invoice(const In &v) {
		edi::Invoice inv;
		auto env = v["envelope"];
		inv.envelope.sender = Scheme(env["sender"]);
		inv.envelope.receiver = Scheme(env["receiver"]);
		inv.envelope.control_reference = env["control_reference"].Str();
		inv.envelope.prepared_at = env["prepared_at"].Str();
		inv.envelope.test = Bool(env["test"], "envelope.test");
		inv.type_code = v["type_code"].Str();
		inv.number = v["number"].Str();
		inv.issue_date = v["issue_date"].Str();
		inv.due_date = v["due_date"].Str();
		inv.currency = v["currency"].Str();
		inv.tax_currency = v["tax_currency"].Str();
		inv.buyer_reference = v["buyer_reference"].Str();
		inv.specification_id = v["specification_id"].Str();
		inv.business_process = v["business_process"].Str();
		inv.tax_point_date = v["tax_point_date"].Str();
		inv.tax_point_code = v["tax_point_code"].Str();
		inv.period_start = v["period_start"].Str();
		inv.period_end = v["period_end"].Str();
		inv.purchase_order_reference = v["purchase_order_reference"].Str();
		inv.sales_order_reference = v["sales_order_reference"].Str();
		inv.contract_reference = v["contract_reference"].Str();
		inv.project_reference = v["project_reference"].Str();
		inv.tender_reference = v["tender_reference"].Str();
		inv.despatch_advice_reference = v["despatch_advice_reference"].Str();
		inv.receiving_advice_reference = v["receiving_advice_reference"].Str();
		inv.buyer_accounting_reference = v["buyer_accounting_reference"].Str();
		inv.invoiced_object = Scheme(v["invoiced_object"]);
		for (auto &p : v["preceding_invoices"].List()) {
			inv.preceding_invoices.push_back({p["number"].Str(), p["issue_date"].Str(), p["ksef_number"].Str()});
		}
		inv.notes = Notes(v["notes"]);
		inv.seller = Party(v["seller"]);
		inv.buyer = Party(v["buyer"]);
		inv.payee = Party(v["payee"]);
		inv.tax_representative = Party(v["tax_representative"]);
		for (auto &o : v["other_parties"].List()) {
			edi::OtherParty other;
			other.role = o["role"].Str();
			other.party = Party(o["party"]);
			auto k = o["ksef"];
			other.ksef = {k["role_code"].Str(), k["role_text"].Str(), k["share"].Str(), k["customer_number"].Str(),
			              k["buyer_id"].Str()};
			inv.other_parties.push_back(std::move(other));
		}
		inv.delivery.party = Party(v["delivery"]["party"]);
		inv.delivery.date = v["delivery"]["date"].Str();
		auto pay = v["payment"];
		inv.payment.means_code = pay["means_code"].Str();
		inv.payment.means_text = pay["means_text"].Str();
		inv.payment.reference = pay["reference"].Str();
		for (auto &a : pay["accounts"].List()) {
			inv.payment.accounts.push_back({a["iban"].Str(), a["account_number"].Str(), a["bic"].Str(), a["name"].Str()});
		}
		inv.payment.card_number = pay["card"]["masked_number"].Str();
		inv.payment.card_holder = pay["card"]["holder"].Str();
		inv.payment.mandate_reference = pay["mandate"]["reference"].Str();
		inv.payment.creditor_id = pay["mandate"]["creditor_id"].Str();
		inv.payment.debtor_account = pay["mandate"]["debtor_account"].Str();
		inv.payment.terms = pay["terms"].Str();
		inv.allowances_charges = Acs(v["allowances_charges"], "allowances_charges");
		for (auto &b : v["vat_breakdown"].List()) {
			inv.vat_breakdown.push_back({b["category"].Str(), b["rate"].Str(), b["taxable"].Str(), b["tax"].Str(),
			                             b["exemption_reason"].Str(), b["exemption_code"].Str()});
		}
		auto t = v["totals"];
		inv.totals = {t["line_net"].Str(),      t["allowances"].Str(),          t["charges"].Str(),
		              t["tax_exclusive"].Str(), t["tax"].Str(),                 t["tax_in_tax_currency"].Str(),
		              t["tax_inclusive"].Str(), t["prepaid"].Str(),             t["rounding"].Str(),
		              t["payable"].Str()};
		auto lines = v["lines"].List();
		for (idx_t i = 0; i < lines.size(); i++) {
			auto &l = lines[i];
			edi::InvoiceLine line;
			line.id = l["id"].Str();
			line.parent_line_id = l["parent_line_id"].Str();
			line.notes = Notes(l["notes"]);
			line.quantity = l["quantity"].Str();
			line.unit = l["unit"].Str();
			line.net_amount = l["net_amount"].Str();
			line.purchase_order_reference = l["purchase_order_reference"].Str();
			line.purchase_order_line_reference = l["purchase_order_line_reference"].Str();
			line.despatch_advice_reference = l["despatch_advice_reference"].Str();
			line.buyer_accounting_reference = l["buyer_accounting_reference"].Str();
			line.invoiced_object = Scheme(l["invoiced_object"]);
			line.period_start = l["period_start"].Str();
			line.period_end = l["period_end"].Str();
			auto p = l["price"];
			line.price = {p["net"].Str(), p["gross"].Str(), p["discount"].Str(), p["base_quantity"].Str(),
			              p["base_unit"].Str()};
			line.vat = {l["vat"]["category"].Str(), l["vat"]["rate"].Str()};
			auto it = l["item"];
			line.item.name = it["name"].Str();
			line.item.description = it["description"].Str();
			line.item.seller_item_id = it["seller_item_id"].Str();
			line.item.buyer_item_id = it["buyer_item_id"].Str();
			line.item.standard_id = Scheme(it["standard_id"]);
			line.item.origin_country = it["origin_country"].Str();
			for (auto &c : it["classifications"].List()) {
				line.item.classifications.push_back({c["scheme"].Str(), c["version"].Str(), c["id"].Str()});
			}
			for (auto &a : it["attributes"].List()) {
				line.item.attributes.push_back({a["name"].Str(), a["value"].Str()});
			}
			line.allowances_charges =
			    Acs(l["allowances_charges"], "lines[" + std::to_string(i + 1) + "].allowances_charges");
			auto k = l["ksef"];
			auto at = "lines[" + std::to_string(i + 1) + "].ksef.";
			auto &lk = line.ksef;
			lk.gtu = k["gtu"].Str();
			lk.procedure = k["procedure"].Str();
			lk.annex15 = Flag(k["annex15"], at + "annex15");
			lk.supply = k["supply"].Str();
			lk.oss = Flag(k["oss"], at + "oss");
			lk.excise_amount = k["excise_amount"].Str();
			lk.vat_amount = k["vat_amount"].Str();
			lk.gross_price = k["gross_price"].Str();
			lk.gross_amount = k["gross_amount"].Str();
			lk.exchange_rate = k["exchange_rate"].Str();
			lk.before_correction = Flag(k["before_correction"], at + "before_correction");
			inv.lines.push_back(std::move(line));
		}
		for (auto &a : v["attachments"].List()) {
			inv.attachments.push_back({a["id"].Str(), a["description"].Str(), a["mime"].Str(), a["filename"].Str(),
			                           a["uri"].Str(), a["content"].Str()});
		}
		Ksef(v["ksef"], inv.ksef);
		return inv;
	}

	//! A row of read_invoice: not an invoice, or one the reader already lost something of (ADR 0005, decision 6).
	void ReaderLosses(const In &row, const WriteRequest &request) {
		auto status = row["status"].Str();
		if (!status.empty() && status != "ok" && status != "warning") {
			Add("write.value", "status", Severity::Error,
			    "this row is not an invoice: read_invoice gave it status '" + status +
			        "'; keep only invoices with WHERE status IN ('ok', 'warning')");
		}
		for (auto &w : row["warnings"].List()) {
			auto rule = w["rule"].Str();
			auto message = w["message"].Str();
			bool lost = rule == "map.repeated" || rule == "map.other_tax" || rule == "map.base64" ||
			            (rule == "map.value");
			if (!lost) {
				continue;
			}
			auto at = w["location"].Str();
			Add("write.not_carried", at, request.allow_lossy ? Severity::Warning : Severity::Error,
			    "the reader already lost part of " + (at.empty() ? string("this invoice") : at) + " (" + rule + ": " +
			        message + ")" +
			        (request.allow_lossy ? "; written without it (allow_lossy)"
			                             : "; pass allow_lossy := true to write it anyway"));
		}
	}

private:
	void Add(const char *rule, const string &at, Severity severity, string message) {
		Diagnostic d;
		d.kind = edi::DiagKind::Write;
		d.severity = severity;
		d.rule = rule;
		d.location = at;
		d.message = std::move(message);
		problems_.push_back(std::move(d));
	}
	std::vector<Diagnostic> &problems_;
};

struct Outcome {
	string number; // as given, for messages
	edi::WriteOutcome write;
	string pdf; // zugferd: the PDF around write.payload
	bool ok() const {
		return write.ok();
	}
	//! What goes into the file: the PDF for zugferd, else the XML.
	const string &Content() const {
		return pdf.empty() ? write.payload : pdf;
	}
};

//! check_invoice for EDI checks the invoice, not the interchange: any valid envelope does (ADR 0006 decision 10).
const edi::EdiWriteEnvelope &ContentOnlyEnvelope() {
	static const edi::EdiWriteEnvelope env = [] {
		edi::EdiWriteEnvelope e;
		e.sender = e.receiver = "CHECK";
		e.sender_scheme = e.receiver_scheme = "ZZ";
		e.control = "1";
		e.date = "20000101";
		e.time = "0000";
		return e;
	}();
	return env;
}

//! The zugferd PDF of a row: the options and this row's logo (logo_column), which overrides the options' logo.
struct PdfRender {
	const PdfOptions &options;
	string logo;
};
//! What a format needs besides the row (crew F17): nothing (the XML only, as check_invoice; EDI then writes the
//! content without an envelope), a PDF to render, an EDI envelope, or the KSeF options.
using FormatOptions = std::variant<std::monostate, PdfRender, std::reference_wrapper<const edi::EdiWriteEnvelope>,
                                   std::reference_wrapper<const edi::KsefOptions>>;

Outcome WriteRow(const Value &row, const WriteRequest &request, const FormatOptions &options = {}) {
	auto *pdf = std::get_if<PdfRender>(&options);
	auto *envelope = std::get_if<std::reference_wrapper<const edi::EdiWriteEnvelope>>(&options);
	auto *ksef = std::get_if<std::reference_wrapper<const edi::KsefOptions>>(&options);
	Outcome out;
	In in(&row);
	out.number = in["number"].Str();
	std::vector<Diagnostic> before;
	Reader reader(before);
	reader.ReaderLosses(in, request);
	auto invoice = reader.Invoice(in);
	if (request.format == WriteFormat::Ksef) {
		static const edi::KsefOptions none;
		out.write = edi::WriteKsefInvoice(std::move(invoice), request, ksef ? ksef->get() : none);
	} else if (edi::IsEdi(request.format)) {
		out.write = edi::WriteEdiInvoice(std::move(invoice), request, envelope ? envelope->get() : ContentOnlyEnvelope());
	} else {
		out.write = edi::WriteInvoice(std::move(invoice), request);
	}
	before.insert(before.end(), out.write.problems.begin(), out.write.problems.end());
	out.write.problems = std::move(before);
	if (out.write.ok() && request.zugferd && pdf != nullptr &&
	    !RenderZugferdPdf(out.write, request, pdf->options, pdf->logo, out.pdf, out.write.problems)) {
		out.pdf.clear();
	}
	if (!out.write.ok()) {
		out.write.payload.clear();
	}
	return out;
}

// ---- reporting --------------------------------------------------------------------------------------------------------

//! Up to ten problems of the failed invoices, the count, and where to see all of them.
class Report {
public:
	void Add(const Outcome &o, idx_t row) {
		total_++;
		if (o.ok()) {
			return;
		}
		failed_++;
		for (auto &d : o.write.problems) {
			if (d.severity != Severity::Error) {
				continue;
			}
			problems_++;
			content_ = content_ || d.rule != "write.envelope";
			// by rule and field, list positions removed: what a bulk job has to fix, with how many invoices it hits
			string field;
			for (size_t i = 0; i < d.location.size(); i++) {
				if (d.location[i] == '[') {
					field += "[]";
					i = d.location.find(']', i);
					if (i == string::npos) {
						break;
					}
				} else {
					field += d.location[i];
				}
			}
			auto key = d.rule + " " + field;
			auto g = groups_.find(key);
			if (g == groups_.end()) {
				order_.push_back(key);
				g = groups_.emplace(key, Group {d.rule, field, d.message, 0, idx_t(-1)}).first;
			}
			if (g->second.last_row != row) {
				g->second.invoices++;
				g->second.last_row = row;
			}
			if (lines_.size() < 10) {
				auto who = o.number.empty() ? "row " + std::to_string(row + 1) : "invoice '" + o.number + "'";
				lines_.push_back(who + ", " + (d.location.empty() ? string("") : d.location + ": ") + d.message + " [" +
				                 d.rule + "]");
			}
		}
	}
	bool Failed() const {
		return failed_ > 0;
	}
	//! Some failure is a problem of an invoice, which check_invoice shows; envelope problems (control numbers) are not.
	bool ContentProblems() const {
		return content_;
	}
	//! counted: the caller saw every row (COPY); a scalar function sees one batch and names no totals.
	string Message(const string &caller, const string &format, const string &tail, bool counted) const {
		string msg = counted ? caller + ": " + std::to_string(failed_) + " of " + std::to_string(total_) +
		                           (total_ == 1 ? " invoice" : " invoices") + " cannot be written as " + format + ":"
		                     : caller + ": " + (failed_ == 1 ? string("an invoice") : string("invoices")) +
		                           " cannot be written as " + format + ":";
		// several invoices: what to fix, by kind, with how many invoices each hits; then a few examples
		const bool grouped = failed_ > 1;
		if (grouped) {
			vector<const Group *> sorted;
			for (auto &k : order_) {
				sorted.push_back(&groups_.at(k));
			}
			std::stable_sort(sorted.begin(), sorted.end(),
			                 [](const Group *a, const Group *b) { return a->invoices > b->invoices; });
			for (size_t i = 0; i < sorted.size() && i < 10; i++) {
				auto &g = *sorted[i];
				msg += "\n  " + std::to_string(g.invoices) + " × " + (g.field.empty() ? string("(invoice)") : g.field) +
				       " [" + g.rule + "]: " + ValidUtf8(g.example.substr(0, 200));
			}
			if (sorted.size() > 10) {
				msg += "\n  ... and " + std::to_string(sorted.size() - 10) + " more kinds of problem";
			}
			msg += "\nFor example:";
		}
		size_t shown = grouped ? std::min<size_t>(3, lines_.size()) : lines_.size();
		for (size_t i = 0; i < shown; i++) {
			msg += "\n  " + ValidUtf8(lines_[i]);
		}
		if (!grouped && problems_ > lines_.size()) {
			msg += "\n  ... and " + std::to_string(problems_ - lines_.size()) + " more problems";
		}
		return msg + "\n" + tail;
	}

private:
	struct Group {
		string rule, field, example;
		idx_t invoices;
		idx_t last_row;
	};
	idx_t total_ = 0, failed_ = 0, problems_ = 0;
	bool content_ = false;
	vector<string> lines_;
	std::unordered_map<string, Group> groups_;
	vector<string> order_;
};

//! The KSeF options as check_invoice arguments, so the suggested query checks what the COPY wrote.
string KsefArgs(const edi::KsefOptions &k) {
	string args;
	if (!k.drop.empty()) {
		vector<string> quoted;
		for (auto &d : k.drop) {
			quoted.push_back("'" + d + "'");
		}
		args += ", drop := [" + StringUtil::Join(quoted, ", ") + "]";
	}
	for (auto &o : {std::make_pair("cash_accounting", &k.cash_accounting), std::make_pair("self_billing", &k.self_billing),
	                std::make_pair("split_payment", &k.split_payment), std::make_pair("triangular", &k.triangular)}) {
		if (!o.second->empty()) {
			args += string(", ") + o.first + " := " + *o.second;
		}
	}
	return args;
}

string CheckQuery(const WriteRequest &r, const string &from, const edi::KsefOptions *ksef = nullptr) {
	string args = "'" + edi::RequestName(r) + "'";
	if (ksef && r.format == WriteFormat::Ksef) {
		args += KsefArgs(*ksef);
	}
	if (r.zugferd) {
		if (r.profile != edi::ZugferdProfile::En16931) {
			args += ", profile := '" + string(edi::ProfileName(r.profile)) + "'";
		}
	} else if (r.format == WriteFormat::XRechnung && r.syntax == edi::WriteSyntax::Cii) {
		args += ", syntax := 'cii'";
	}
	return "Every problem: SELECT number, unnest(check_invoice(b, " + args + ")) AS problem FROM " + from +
	       " b;\nBy kind: SELECT p.rule, regexp_replace(p.location, '\\[\\d+\\]', '[]', 'g') AS field, count(DISTINCT number) "
	       "AS invoices FROM " + from + " b, unnest(check_invoice(b, " + args + ")) AS u(p) WHERE p.severity = 'error' "
	       "GROUP BY ALL ORDER BY invoices DESC;";
}

// ---- scalar functions -------------------------------------------------------------------------------------------------

struct WriteFunctionData : public FunctionData {
	WriteRequest request;
	string caller;
	PdfOptions pdf;         // to_zugferd_pdf
	edi::KsefOptions ksef;  // to_ksef, check_invoice(…, 'ksef')
	unique_ptr<FunctionData> Copy() const override {
		auto r = make_uniq<WriteFunctionData>();
		r->request = request;
		r->caller = caller;
		r->pdf = pdf;
		r->ksef = ksef;
		return std::move(r);
	}
	bool Equals(const FunctionData &other) const override {
		auto &o = other.Cast<WriteFunctionData>();
		return caller == o.caller && request.format == o.request.format && request.syntax == o.request.syntax &&
		       request.allow_lossy == o.request.allow_lossy && request.zugferd == o.request.zugferd &&
		       request.profile == o.request.profile && pdf == o.pdf && ksef == o.ksef;
	}
};

string ConstantString(BindScalarFunctionInput &input, idx_t i, const string &caller, const char *name) {
	auto v = ConstantArgument(input, i, caller, name);
	return v.IsNull() ? string() : StringUtil::Lower(v.ToString());
}

bool ConstantBool(BindScalarFunctionInput &input, idx_t i, const string &caller, const char *name) {
	auto v = ConstantArgument(input, i, caller, name);
	return !v.IsNull() && v.GetValue<bool>();
}

WriteRequest ParseRequest(const string &caller, const string &format, const string &syntax, bool allow_lossy,
                          const string &profile = string()) {
	try {
		return edi::ParseWriteRequest(format, syntax, allow_lossy, profile);
	} catch (edi::EdiError &e) {
		throw BinderException("%s: %s [%s]", caller, e.diag.message, e.diag.rule);
	}
}

//! A constant text argument as written (not lower-cased): footer, accent, paths.
string ConstantText(BindScalarFunctionInput &input, idx_t i, const string &caller, const char *name) {
	auto v = ConstantArgument(input, i, caller, name);
	return v.IsNull() ? string() : v.ToString();
}

// ---- KSeF options (ADR 0009 decisions 1, 6, 9) --------------------------------------------------------------------

//! drop: every entry must be a path FA(3) leaves out (decision 1); anything else is a usage mistake.
vector<string> KsefDrop(const Value &v, const string &caller) {
	vector<string> out;
	if (v.IsNull()) {
		return out;
	}
	auto list = v.DefaultCastAs(LogicalType::LIST(LogicalType::VARCHAR));
	for (auto &e : ListValue::GetChildren(list)) {
		if (e.IsNull()) {
			continue;
		}
		auto path = e.ToString();
		if (!edi::KsefDroppable(path)) {
			throw BinderException("%s: drop '%s' is not a path FA(3) leaves out; drop takes these: %s [write.usage]", caller,
			                      path,
			                      StringUtil::Join(vector<string>(edi::KsefDroppablePaths().begin(), edi::KsefDroppablePaths().end()),
			                                       ", "));
		}
		if (std::find(out.begin(), out.end(), path) == out.end()) {
			out.push_back(path);
		}
	}
	return out;
}

//! DataWytworzeniaFa (decision 9): a TIMESTAMPTZ as it is, a TIMESTAMP (or DATE, or text without an offset) as local
//! time in the session's TimeZone, all in UTC as "YYYY-MM-DD HH:MM:SS[.ffffff]".
string KsefTime(ClientContext &context, const Value &v, const string &caller) {
	auto bad = [&]() {
		return BinderException("%s: prepared_at '%s' is not a finite timestamp [write.usage]", caller, v.ToString());
	};
	switch (v.type().id()) {
	case LogicalTypeId::TIMESTAMP_TZ:
	case LogicalTypeId::TIMESTAMP:
	case LogicalTypeId::TIMESTAMP_SEC:
	case LogicalTypeId::TIMESTAMP_MS:
	case LogicalTypeId::TIMESTAMP_NS:
	case LogicalTypeId::DATE:
	case LogicalTypeId::VARCHAR:
		break;
	default:
		throw BinderException("%s: prepared_at is %s; give a TIMESTAMPTZ, a TIMESTAMP (local time) or a text [write.usage]",
		                      caller, v.type().ToString());
	}
	auto tz = v.type().id() == LogicalTypeId::TIMESTAMP_TZ ? optional_ptr<const Value>(&v) : nullptr;
	Value cast;
	if (!tz) {
		auto c = v.TryCastAs(context, LogicalType::TIMESTAMP_TZ);
		if (!c || c->IsNull()) {
			throw bad();
		}
		cast = *c;
		tz = &cast;
	}
	auto t = tz->GetValue<timestamp_tz_t>();
	if (!Value::IsFinite(t)) {
		throw bad();
	}
	return Timestamp::ToString(timestamp_t(t.value));
}

//! The transaction's start in UTC: the default of prepared_at, as current_timestamp.
string KsefNow(ClientContext &context) {
	return Timestamp::ToString(timestamp_t(MetaTransaction::Get(context).GetCurrentTransactionStartTimestamp().value));
}

//! The KSeF options of one execution: without prepared_at, DataWytworzeniaFa is the start of the transaction that runs
//! the statement, not of the one that bound or prepared it (crew F3).
edi::KsefOptions KsefAtRun(const edi::KsefOptions &bound, ClientContext &context) {
	auto o = bound;
	if (o.generated_at.empty()) {
		o.generated_at = KsefNow(context);
	}
	return o;
}

string KsefSystemInfo() {
	return string("erpl_edi ") + ERPL_EDI_WRITE_VERSION;
}

//! A tri-state constant: "" when NULL or not given.
string ConstantFlag(BindScalarFunctionInput &input, idx_t i, const string &caller, const char *name) {
	auto v = ConstantArgument(input, i, caller, name);
	if (v.IsNull()) {
		return string();
	}
	return v.DefaultCastAs(LogicalType::BOOLEAN).GetValue<bool>() ? "true" : "false";
}

Value ConstantValue(BindScalarFunctionInput &input, idx_t i, const string &caller, const char *name) {
	return ConstantArgument(input, i, caller, name);
}

//! The KSeF arguments from index `first` on: drop, cash_accounting, self_billing, split_payment, triangular,
//! prepared_at, system_info. `ksef` false: each must be NULL (they are for format ksef only).
edi::KsefOptions KsefOptionsAt(BindScalarFunctionInput &input, idx_t first, const string &caller, bool ksef) {
	static const char *const NAMES[] = {"drop",       "cash_accounting", "self_billing", "split_payment",
	                                    "triangular", "prepared_at",     "system_info"};
	edi::KsefOptions o;
	if (!ksef) {
		for (idx_t i = 0; i < 7; i++) {
			if (!ConstantValue(input, first + i, caller, NAMES[i]).IsNull()) {
				throw BinderException("%s: %s is an option of format ksef only [write.usage]", caller, NAMES[i]);
			}
		}
		return o;
	}
	o.drop = KsefDrop(ConstantValue(input, first, caller, "drop"), caller);
	o.cash_accounting = ConstantFlag(input, first + 1, caller, "cash_accounting");
	o.self_billing = ConstantFlag(input, first + 2, caller, "self_billing");
	o.split_payment = ConstantFlag(input, first + 3, caller, "split_payment");
	o.triangular = ConstantFlag(input, first + 4, caller, "triangular");
	auto &context = input.GetClientContext();
	auto at = ConstantValue(input, first + 5, caller, "prepared_at");
	o.generated_at = at.IsNull() ? string() : KsefTime(context, at, caller); // "": the start of each run (KsefAtRun)
	auto info = ConstantValue(input, first + 6, caller, "system_info");
	o.system_info = info.IsNull() ? KsefSystemInfo() : info.ToString();
	return o;
}

// to_ksef(invoice, drop, cash_accounting, self_billing, split_payment, triangular, prepared_at, system_info, allow_lossy)
unique_ptr<FunctionData> KsefToBind(BindScalarFunctionInput &input) {
	auto result = make_uniq<WriteFunctionData>();
	result->caller = "to_ksef";
	result->request = ParseRequest(result->caller, "ksef", "", ConstantBool(input, 8, result->caller, "allow_lossy"));
	result->ksef = KsefOptionsAt(input, 1, result->caller, true);
	CheckInvoiceColumns(result->caller, input.GetArguments()[0]->GetReturnType());
	return std::move(result);
}

//! An asset (logo, template) through DuckDB's file system, so enable_external_access and remote paths behave as for
//! any read; at most `cap` bytes.
string ReadAsset(ClientContext &context, const string &path, idx_t cap, const string &caller, const char *what) {
	auto &fs = FileSystem::GetFileSystem(context);
	unique_ptr<FileHandle> handle;
	try {
		handle = fs.OpenFile(path, FileFlags::FILE_FLAGS_READ);
	} catch (std::exception &e) {
		throw BinderException("%s: the %s '%s' cannot be read: %s [write.file]", caller, what, path, e.what());
	}
	auto size = handle->GetFileSize();
	if (size > cap) {
		auto kb = [](idx_t n) { return n >= 1024 * 1024 ? std::to_string(n / (1024 * 1024)) + " MB"
		                                                 : std::to_string((n + 1023) / 1024) + " KB"; };
		throw BinderException("%s: the %s '%s' has %s; a %s may have at most %s [write.limit]", caller, what, path,
		                      kb(size), what, kb(cap));
	}
	string content(size, '\0');
	handle->Read(QueryContext(), (void *)content.data(), size, 0);
	return content;
}

//! Where the guarded template helper is written once: the setting erpl_edi_helper_dir, else the per-user cache
//! directory of the platform. Never a directory other users share: the helper is started from there, and the renderer
//! refuses a directory that is not private (ADR 0007 decision 5).
} // namespace

string HelperDir(ClientContext &context, const string &caller) {
	Value setting;
	if (context.TryGetCurrentSetting(HELPER_DIR_SETTING, setting) && !setting.IsNull() &&
	    !setting.ToString().empty()) {
		std::error_code ec; // the helper is started by this path: relative to the process, not to a later cwd
		auto abs = std::filesystem::absolute(setting.ToString(), ec);
		return ec ? setting.ToString() : abs.string();
	}
	auto env = [](const char *name) {
		auto v = std::getenv(name);
		return string(v ? v : "");
	};
	std::filesystem::path base;
#if defined(_WIN32)
	base = env("LOCALAPPDATA");
#elif defined(__APPLE__)
	auto home = FileSystem::GetFileSystem(context).GetHomeDirectory();
	if (!home.empty()) {
		base = std::filesystem::path(home) / "Library" / "Caches";
	}
#else
	auto xdg = env("XDG_CACHE_HOME");
	if (!xdg.empty() && xdg[0] == '/') {
		base = xdg;
	} else {
		auto home = FileSystem::GetFileSystem(context).GetHomeDirectory();
		if (!home.empty()) {
			base = std::filesystem::path(home) / ".cache";
		}
	}
#endif
	if (base.empty()) {
		throw BinderException("%s: an own template needs a private directory for its helper, and this user has no "
		                      "cache directory: SET %s = '<a directory only you can write>' [write.template]",
		                      caller, HELPER_DIR_SETTING);
	}
	return (base / "erpl_edi").string();
}

namespace {

//! language, accent, footer, template: the same checks for to_zugferd_pdf and COPY (FORMAT zugferd).
void FinishPdfOptions(ClientContext &context, PdfOptions &pdf, const string &template_path, const string &caller) {
	if (!template_path.empty()) {
#ifdef __EMSCRIPTEN__
		throw BinderException("%s: an own template runs in a guarded helper process, which DuckDB-Wasm cannot start; "
		                      "leave template out to use the bundled one [write.template]",
		                      caller);
#endif
		pdf.template_src = ReadAsset(context, template_path, 256 * 1024, caller, "template");
		pdf.helper_dir = HelperDir(context, caller);
	}
	try {
		CheckPdfOptions(pdf);
	} catch (std::invalid_argument &e) {
		throw BinderException("%s: %s [write.usage]", caller, e.what());
	}
}

template <WriteFormat F>
unique_ptr<FunctionData> ToBind(BindScalarFunctionInput &input) {
	auto result = make_uniq<WriteFunctionData>();
	auto format = string(edi::FormatName(F));
	result->caller = "to_" + format;
	result->request = ParseRequest(result->caller, format, ConstantString(input, 1, result->caller, "syntax"),
	                               ConstantBool(input, 2, result->caller, "allow_lossy"));
	CheckInvoiceColumns(result->caller, input.GetArguments()[0]->GetReturnType());
	return std::move(result);
}

// to_zugferd_pdf(invoice, profile, language, logo, accent, footer, template, allow_lossy)
unique_ptr<FunctionData> PdfBind(BindScalarFunctionInput &input) {
	auto result = make_uniq<WriteFunctionData>();
	result->caller = "to_zugferd_pdf";
	auto &caller = result->caller;
	result->request = ParseRequest(caller, "zugferd", "", ConstantBool(input, 7, caller, "allow_lossy"),
	                               ConstantString(input, 1, caller, "profile"));
	auto language = ConstantString(input, 2, caller, "language");
	result->pdf.language = language.empty() ? "de" : language;
	result->pdf.accent = ConstantText(input, 4, caller, "accent");
	result->pdf.footer = ConstantText(input, 5, caller, "footer");
	FinishPdfOptions(input.GetClientContext(), result->pdf, ConstantText(input, 6, caller, "template"), caller);
	CheckInvoiceColumns(caller, input.GetArguments()[0]->GetReturnType());
	return std::move(result);
}

void PdfFunction(DataChunk &args, ExpressionState &state, Vector &result) {
	auto &func = state.expr.Cast<BoundFunctionExpression>();
	auto &bind = func.BindInfo()->Cast<WriteFunctionData>();
	auto count = args.size();
	Report report;
	vector<Value> out(count);
	for (idx_t i = 0; i < count; i++) {
		auto row = args.data[0].GetValue(i);
		if (row.IsNull()) {
			out[i] = Value(LogicalType::BLOB);
			continue;
		}
		auto logo = args.data[3].GetValue(i);
		auto o = WriteRow(row, bind.request, PdfRender {bind.pdf, logo.IsNull() ? string() : StringValue::Get(logo)});
		report.Add(o, i);
		out[i] = o.ok() ? Value::BLOB_RAW(o.pdf) : Value(LogicalType::BLOB);
	}
	if (report.Failed()) {
		throw InvalidInputException(
		    report.Message(bind.caller, edi::RequestName(bind.request), CheckQuery(bind.request, "<your query>"), false));
	}
	for (idx_t i = 0; i < count; i++) {
		result.SetValue(i, out[i]);
	}
	if (args.AllConstant()) {
		result.SetVectorType(VectorType::CONSTANT_VECTOR);
	}
}

unique_ptr<FunctionData> CheckBind(BindScalarFunctionInput &input) {
	auto result = make_uniq<WriteFunctionData>();
	result->caller = "check_invoice";
	auto &args = input.GetArguments();
	if (args.size() >= 2 && !args[1]->IsFoldable()) {
		throw BinderException("check_invoice(invoice, format): format must be a constant such as 'xrechnung', not a "
		                      "column or expression; for several formats, run one check per format and combine them with "
		                      "UNION ALL");
	}
	if (args.size() < 2 || input.GetConstant(1).IsNull()) {
		throw BinderException(
		    "check_invoice(invoice, format): format is one of 'xrechnung', 'peppol', 'ubl', 'cii', 'zugferd', 'edifact', "
		    "'x12', 'ksef'");
	}
	result->request = ParseRequest(result->caller, ConstantString(input, 1, result->caller, "format"),
	                               ConstantString(input, 2, result->caller, "syntax"),
	                               ConstantBool(input, 3, result->caller, "allow_lossy"),
	                               ConstantString(input, 4, result->caller, "profile"));
	result->ksef = KsefOptionsAt(input, 5, result->caller, result->request.format == WriteFormat::Ksef);
	CheckInvoiceColumns(result->caller, args[0]->GetReturnType());
	return std::move(result);
}

void ToFunction(DataChunk &args, ExpressionState &state, Vector &result) {
	auto &func = state.expr.Cast<BoundFunctionExpression>();
	auto &bind = func.BindInfo()->Cast<WriteFunctionData>();
	auto ksef = KsefAtRun(bind.ksef, state.GetContext());
	auto count = args.size();
	Report report;
	vector<Value> out(count);
	for (idx_t i = 0; i < count; i++) {
		auto row = args.data[0].GetValue(i);
		if (row.IsNull()) {
			out[i] = Value(LogicalType::VARCHAR);
			continue;
		}
		auto o = WriteRow(row, bind.request, std::cref(ksef));
		report.Add(o, i);
		out[i] = o.ok() ? Value(o.write.payload) : Value(LogicalType::VARCHAR);
	}
	if (report.Failed()) {
		throw InvalidInputException(report.Message(bind.caller, edi::RequestName(bind.request),
		                                           CheckQuery(bind.request, "<your query>", &bind.ksef), false));
	}
	for (idx_t i = 0; i < count; i++) {
		result.SetValue(i, out[i]);
	}
	if (args.AllConstant()) {
		result.SetVectorType(VectorType::CONSTANT_VECTOR);
	}
}

void CheckFunction(DataChunk &args, ExpressionState &state, Vector &result) {
	auto &func = state.expr.Cast<BoundFunctionExpression>();
	auto &bind = func.BindInfo()->Cast<WriteFunctionData>();
	auto ksef = KsefAtRun(bind.ksef, state.GetContext());
	for (idx_t i = 0; i < args.size(); i++) {
		auto row = args.data[0].GetValue(i);
		vector<Value> problems;
		if (row.IsNull()) {
			Diagnostic d;
			d.kind = edi::DiagKind::Write;
			d.rule = "write.missing";
			d.message = "the invoice is NULL";
			problems.push_back(DiagnosticValue(d));
		} else {
			for (auto &d : WriteRow(row, bind.request, std::cref(ksef)).write.problems) {
				problems.push_back(DiagnosticValue(d));
			}
		}
		result.SetValue(i, Value::LIST(DiagnosticType(), std::move(problems)));
	}
	if (args.AllConstant()) {
		result.SetVectorType(VectorType::CONSTANT_VECTOR);
	}
}

// ---- COPY -------------------------------------------------------------------------------------------------------------

enum class Existing { Refuse, Replace };

struct StatementOptions {
	bool read = false;
	Existing existing = Existing::Refuse;
};

//! OVERWRITE and OVERWRITE_OR_IGNORE are consumed by DuckDB's binder; read them from the statement (as erpl_idoc does).
StatementOptions ReadStatementOptions(ClientContext &context, const string &format) {
	StatementOptions result;
	try {
		Parser parser(context);
		parser.ParseQuery(context.GetCurrentQuery());
		for (auto &stmt : parser.statements) {
			if (stmt->type != StatementType::COPY_STATEMENT) {
				continue;
			}
			auto &info = *stmt->Cast<CopyStatement>().info;
			string f = info.format;
			for (auto &opt : info.parsed_options) {
				if (StringUtil::CIEquals(opt.first.GetIdentifierName(), "format") && opt.second) {
					f = StringUtil::Replace(StringUtil::Replace(opt.second->ToString(), "'", ""), "\"", "");
				}
			}
			if (info.is_from || !StringUtil::CIEquals(f, format)) {
				continue;
			}
			result.read = true;
			auto on = [](const vector<Value> &values) {
				return values.empty() ||
				       (!values[0].IsNull() && values[0].DefaultCastAs(LogicalType::BOOLEAN).GetValue<bool>());
			};
			for (auto &opt : info.options) {
				auto key = StringUtil::Lower(opt.first.GetIdentifierName());
				if ((key == "overwrite" || key == "overwrite_or_ignore") && on(opt.second)) {
					result.existing = Existing::Replace;
				}
			}
			for (auto &opt : info.parsed_options) {
				auto key = StringUtil::Lower(opt.first.GetIdentifierName());
				if (key != "overwrite" && key != "overwrite_or_ignore") {
					continue;
				}
				bool flag = true;
				if (opt.second) {
					auto text = StringUtil::Lower(StringUtil::Replace(opt.second->ToString(), "'", ""));
					StringUtil::Trim(text);
					flag = !(text == "false" || text == "0" || text == "off" || text == "null");
				}
				if (flag) {
					result.existing = Existing::Replace;
				}
			}
			return result;
		}
	} catch (std::exception &) {
	}
	return result;
}

struct CopyBindData : public TableFunctionData {
	WriteRequest request;
	string caller;
	string target;
	string ext = ".xml"; // of the files written: .xml, or .pdf for zugferd
	bool single = false; // a file ending in ext for one invoice, else a directory
	vector<string> names;
	vector<LogicalType> types;
	optional_idx file_col;
	optional_idx logo_col; // zugferd: a BLOB column with each invoice's logo
	PdfOptions pdf;        // zugferd
	edi::EdiWriteEnvelope envelope; // edifact, x12: control is set per row
	edi::KsefOptions ksef;          // ksef
	optional_idx control_col;       // edifact, x12: the interchange's control number
	optional_idx number_col;        // edifact: the default control number is the invoice number
	Existing existing = Existing::Refuse;
	bool existing_known = false;
};

bool EndsWith(const string &path, const string &ext) {
	return path.size() >= ext.size() && StringUtil::CIEquals(path.substr(path.size() - ext.size()), ext);
}

string ParentDir(const string &path) {
	auto pos = path.find_last_of("/\\");
	if (pos == string::npos) {
		return ".";
	}
	return pos == 0 ? path.substr(0, 1) : path.substr(0, pos);
}

//! mkdir -p for a local directory: 'out/2026/12' works when 'out' does not exist yet, as 'out' alone does.
void CreateDirectories(FileSystem &fs, const string &dir) {
	if (dir.empty() || dir == "." || fs.DirectoryExists(dir)) {
		return;
	}
	auto parent = ParentDir(dir);
	if (parent != dir) {
		CreateDirectories(fs, parent);
	}
	fs.CreateDirectory(dir);
}

//! Every COPY option with the formats it belongs to (ADR 0006 decision 10): parsing, the "option of another format"
//! errors and the options declared to DuckDB come from this one table.
//! The formats an option is for, as bits: zugferd is both an XML format (its syntax) and the PDF.
enum CopyFormats : uint8_t {
	XML_FORMATS = 1,
	PDF_FORMAT = 2,
	EDIFACT_FORMAT = 4,
	X12_FORMAT = 8,
	KSEF_FORMAT = 16,
	ALL_FORMATS = 31
};
const uint8_t EDI_FORMATS = EDIFACT_FORMAT | X12_FORMAT;

uint8_t FormatBits(const string &format) {
	if (format == "zugferd") {
		return XML_FORMATS | PDF_FORMAT;
	}
	return format == "edifact" ? EDIFACT_FORMAT : format == "x12" ? X12_FORMAT : format == "ksef" ? KSEF_FORMAT : XML_FORMATS;
}

//! The formats of an option, as a user reads them.
const char *FormatsText(uint8_t formats) {
	switch (formats) {
	case XML_FORMATS:
		return "xrechnung, peppol, ubl, cii and zugferd";
	case PDF_FORMAT:
		return "zugferd (the PDF)";
	case EDI_FORMATS:
		return "edifact and x12";
	case X12_FORMAT:
		return "x12";
	case KSEF_FORMAT:
		return "ksef";
	case EDI_FORMATS | KSEF_FORMAT:
		return "edifact, x12 and ksef";
	default:
		return "every format";
	}
}

struct CopyOptionSpec {
	const char *name;
	uint8_t formats;
	LogicalTypeId type;
};
const CopyOptionSpec COPY_OPTIONS[] = {
    {"syntax", XML_FORMATS, LogicalTypeId::VARCHAR},         {"profile", PDF_FORMAT, LogicalTypeId::VARCHAR},
    {"language", PDF_FORMAT, LogicalTypeId::VARCHAR},         {"logo", PDF_FORMAT, LogicalTypeId::VARCHAR},
    {"logo_column", PDF_FORMAT, LogicalTypeId::VARCHAR},      {"accent", PDF_FORMAT, LogicalTypeId::VARCHAR},
    {"footer", PDF_FORMAT, LogicalTypeId::VARCHAR},           {"template", PDF_FORMAT, LogicalTypeId::VARCHAR},
    {"sender", EDI_FORMATS, LogicalTypeId::VARCHAR},         {"sender_scheme", EDI_FORMATS, LogicalTypeId::VARCHAR},
    {"receiver", EDI_FORMATS, LogicalTypeId::VARCHAR},       {"receiver_scheme", EDI_FORMATS, LogicalTypeId::VARCHAR},
    {"group_sender", X12_FORMAT, LogicalTypeId::VARCHAR},    {"group_receiver", X12_FORMAT, LogicalTypeId::VARCHAR},
    {"control_column", EDI_FORMATS, LogicalTypeId::VARCHAR}, {"version", EDI_FORMATS, LogicalTypeId::VARCHAR},
    {"test_indicator", EDI_FORMATS, LogicalTypeId::BOOLEAN}, {"acknowledgement", EDI_FORMATS, LogicalTypeId::BOOLEAN},
    {"prepared_at", EDI_FORMATS | KSEF_FORMAT, LogicalTypeId::ANY}, {"allow_lossy", ALL_FORMATS, LogicalTypeId::BOOLEAN},
    {"file_column", ALL_FORMATS, LogicalTypeId::VARCHAR},
    {"drop", KSEF_FORMAT, LogicalTypeId::LIST},              {"cash_accounting", KSEF_FORMAT, LogicalTypeId::BOOLEAN},
    {"self_billing", KSEF_FORMAT, LogicalTypeId::BOOLEAN},   {"split_payment", KSEF_FORMAT, LogicalTypeId::BOOLEAN},
    {"triangular", KSEF_FORMAT, LogicalTypeId::BOOLEAN},     {"system_info", KSEF_FORMAT, LogicalTypeId::VARCHAR},
};

bool OptionFor(const CopyOptionSpec &o, const string &format) {
	return (o.formats & FormatBits(format)) != 0;
}

//! prepared_at, written to the minute (CCYYMMDD, HHMM) in local time, as UNB S004 and ISA09/10, GS04/05 carry it
//! without a zone: a TIMESTAMP or DATE as given; a TIMESTAMPTZ, and a text (with or without an offset), in the session's
//! TimeZone. The conversion is the cast to VARCHAR, which ICU makes zone-aware when it is loaded (UTC without it).
void SetPreparedAt(ClientContext &context, edi::EdiWriteEnvelope &env, const Value &v, const string &caller) {
	auto bad = [&]() {
		return BinderException("%s: prepared_at '%s' is not a finite timestamp from year 1 to 9999", caller,
		                       v.ToString());
	};
	string local; // "YYYY-MM-DD HH:MM..."
	switch (v.type().id()) {
	case LogicalTypeId::TIMESTAMP:
	case LogicalTypeId::TIMESTAMP_SEC:
	case LogicalTypeId::TIMESTAMP_MS:
	case LogicalTypeId::TIMESTAMP_NS:
	case LogicalTypeId::DATE: {
		auto cast = v.DefaultTryCastAs(LogicalType::TIMESTAMP);
		if (!cast || cast->IsNull() || !cast->GetValue<timestamp_t>().IsFinite()) {
			throw bad();
		}
		local = cast->ToString();
		break;
	}
	case LogicalTypeId::TIMESTAMP_TZ:
	case LogicalTypeId::VARCHAR: {
		auto tz = v.TryCastAs(context, LogicalType::TIMESTAMP_TZ);
		if (!tz || tz->IsNull()) {
			throw bad();
		}
		auto text = tz->TryCastAs(context, LogicalType::VARCHAR);
		if (!text) {
			throw bad();
		}
		local = text->ToString();
		break;
	}
	default:
		throw BinderException("%s: prepared_at is %s; give a TIMESTAMP (local time), a TIMESTAMPTZ or a text", caller,
		                      v.type().ToString());
	}
	auto digits = [&](size_t at, size_t n) {
		return local.size() >= at + n && local.substr(at, n).find_first_not_of("0123456789") == string::npos;
	};
	// infinity, BC and years past 9999 do not have this shape
	if (local.find("BC") != string::npos || !digits(0, 4) || local[4] != '-' || !digits(5, 2) || local[7] != '-' || !digits(8, 2) || local[10] != ' ' ||
	    !digits(11, 2) || local[13] != ':' || !digits(14, 2)) {
		throw bad();
	}
	env.date = local.substr(0, 4) + local.substr(5, 2) + local.substr(8, 2);
	env.time = local.substr(11, 2) + local.substr(14, 2);
}

unique_ptr<FunctionData> CopyBindFor(ClientContext &context, CopyFunctionBindInput &input, const vector<Identifier> &names,
                                     const vector<LogicalType> &sql_types, const string &format) {
	auto result = make_uniq<CopyBindData>();
	result->caller = "COPY (FORMAT " + format + ")";
	const bool zugferd = format == "zugferd";
	const bool edi_format = format == "edifact" || format == "x12";
	std::unordered_map<string, Value> given;
	for (auto &opt : input.info.options) {
		auto key = StringUtil::Lower(opt.first.GetIdentifierName());
		const CopyOptionSpec *spec = nullptr;
		for (auto &o : COPY_OPTIONS) {
			spec = key == o.name ? &o : spec;
		}
		if (spec == nullptr) {
			throw BinderException("%s: unknown option %s", result->caller, key); // DuckDB rejects it first
		}
		if (!OptionFor(*spec, format)) {
			throw BinderException("%s: option %s is for FORMAT %s, not for %s", result->caller, key,
			                      FormatsText(spec->formats), format);
		}
		if (spec->type == LogicalTypeId::BOOLEAN && opt.second.empty()) {
			given[key] = Value::BOOLEAN(true); // (allow_lossy) alone means true
			continue;
		}
		if (opt.second.size() != 1 || opt.second[0].IsNull()) {
			throw BinderException("%s: option %s takes one value", result->caller, key);
		}
		given[key] = opt.second[0];
	}
	auto text = [&](const char *key, bool lower = false) {
		auto it = given.find(key);
		if (it == given.end()) {
			return string();
		}
		return lower ? StringUtil::Lower(it->second.ToString()) : it->second.ToString();
	};
	auto flag = [&](const char *key) { // DuckDB has cast it to BOOLEAN (CopyOptions), with its own error
		auto it = given.find(key);
		return it != given.end() && BooleanValue::Get(it->second.DefaultCastAs(LogicalType::BOOLEAN));
	};
	string syntax = text("syntax", true), file_column = text("file_column"), profile = text("profile");
	string logo_path = text("logo"), logo_column = text("logo_column"), template_path = text("template");
	string control_column = text("control_column");
	bool allow_lossy = flag("allow_lossy");
	if (given.count("language")) {
		result->pdf.language = text("language", true);
	}
	result->pdf.accent = text("accent");
	result->pdf.footer = text("footer");
	if (edi_format) {
		const auto target = format == "x12" ? edi::EdiTarget::X12 : edi::EdiTarget::Edifact;
		auto &env = result->envelope;
		env.sender = text("sender");
		env.sender_scheme = text("sender_scheme");
		env.receiver = text("receiver");
		env.receiver_scheme = text("receiver_scheme");
		env.version = StringUtil::Upper(text("version"));
		env.test = flag("test_indicator");
		env.acknowledgement = flag("acknowledgement");
		env.group_sender = text("group_sender");
		env.group_receiver = text("group_receiver");
		auto prepared = given.find("prepared_at");
		if (prepared != given.end()) {
			SetPreparedAt(context, env, prepared->second, result->caller);
		} else { // the transaction's start, as current_timestamp, in the session's zone
			auto start = MetaTransaction::Get(context).GetCurrentTransactionStartTimestamp();
			SetPreparedAt(context, env, Value::TIMESTAMPTZ(timestamp_tz_t(start)), result->caller);
		}
		auto problems = edi::CheckEnvelope(target, env);
		if (!problems.empty()) {
			vector<string> list(problems.begin(), problems.end());
			throw BinderException("%s: %s [write.envelope]", result->caller, StringUtil::Join(list, "; "));
		}
		if (target == edi::EdiTarget::X12 && control_column.empty()) {
			throw BinderException(
			    "%s: option control_column is required: X12 control numbers (ISA13, GS06) are whole numbers from 1 to "
			    "999999999, unique per trading partner, and an invoice number rarely is one. Number the interchanges "
			    "with a sequence: CREATE SEQUENCE isa_control; COPY (SELECT *, nextval('isa_control') AS ctl FROM "
			    "<your query>) TO '<dir>' (FORMAT x12, control_column 'ctl', ...) [write.envelope]",
			    result->caller);
		}
		result->ext = target == edi::EdiTarget::X12 ? ".x12" : ".edi";
	}
	if (format == "ksef") {
		auto &k = result->ksef;
		auto drop = given.find("drop");
		if (drop != given.end()) {
			k.drop = KsefDrop(drop->second, result->caller);
		}
		auto tri = [&](const char *key) {
			return given.count(key) ? string(flag(key) ? "true" : "false") : string();
		};
		k.cash_accounting = tri("cash_accounting");
		k.self_billing = tri("self_billing");
		k.split_payment = tri("split_payment");
		k.triangular = tri("triangular");
		auto prepared = given.find("prepared_at");
		k.generated_at = prepared != given.end() ? KsefTime(context, prepared->second, result->caller) : string(); // "": the run's start
		k.system_info = given.count("system_info") ? text("system_info") : KsefSystemInfo();
	}
	result->request = ParseRequest(result->caller, format, syntax, allow_lossy, profile);
	if (zugferd) {
		result->ext = ".pdf";
		if (!logo_path.empty() && !logo_column.empty()) {
			throw BinderException("%s: logo and logo_column both name a logo; give one", result->caller);
		}
		if (!logo_path.empty()) {
			result->pdf.logo = ReadAsset(context, logo_path, 5 * 1024 * 1024, result->caller, "logo");
		}
		FinishPdfOptions(context, result->pdf, template_path, result->caller);
	}
	child_list_t<LogicalType> row;
	for (idx_t i = 0; i < names.size(); i++) {
		auto name = names[i].GetIdentifierName();
		if (!file_column.empty() && StringUtil::CIEquals(name, file_column)) {
			result->file_col = i;
		}
		if (!control_column.empty() && StringUtil::CIEquals(name, control_column)) {
			result->control_col = i;
		}
		if (StringUtil::CIEquals(name, "number")) {
			result->number_col = i;
		}
		if (!logo_column.empty() && StringUtil::CIEquals(name, logo_column)) {
			if (sql_types[i].id() != LogicalTypeId::BLOB && sql_types[i].id() != LogicalTypeId::SQLNULL) {
				throw BinderException("%s: logo_column '%s' is %s; it holds the image bytes as BLOB, e.g. "
				                      "read_blob(path).content",
				                      result->caller, logo_column, sql_types[i].ToString());
			}
			result->logo_col = i;
		}
		result->names.push_back(name);
		row.emplace_back(Identifier(name), sql_types[i]);
	}
	if (!control_column.empty() && !result->control_col.IsValid()) {
		throw BinderException("%s: control_column '%s' is not a column of the query", result->caller, control_column);
	}
	if (!file_column.empty() && !result->file_col.IsValid()) {
		throw BinderException("%s: file_column '%s' is not a column of the query", result->caller, file_column);
	}
	if (!logo_column.empty() && !result->logo_col.IsValid()) {
		throw BinderException("%s: logo_column '%s' is not a column of the query", result->caller, logo_column);
	}
	result->types = sql_types;
	vector<string> errors;
	CheckShape(LogicalType::STRUCT(row), InvoiceType(), "", errors, {file_column, logo_column, control_column});
	ThrowShape(result->caller, errors);

	result->target = input.info.file_path;
	auto &fs = FileSystem::GetFileSystem(context);
	const auto &ext = result->ext;
	result->single = EndsWith(result->target, ext);
	if (!result->single) {
		if (!FileSystem::IsRemoteFile(result->target) && fs.FileExists(result->target)) {
			throw BinderException("%s: '%s' is a file; the target is a directory, or a file ending in %s for one "
			                      "invoice [write.file]",
			                      result->caller, result->target, ext);
		}
		// 'out/2026.12' is a directory; 'out.json' is a file of another format, most likely a mistake
		auto base = StringUtil::GetFileName(result->target);
		auto dot = base.find_last_of('.');
		static const char *const FILE_EXTENSIONS[] = {"json", "jsonl", "ndjson", "csv", "tsv", "txt", "parquet", "pdf",
		                                              "zip", "gz", "zst", "xlsx", "xls", "html", "edi", "idoc"};
		if (dot != string::npos && dot > 0 && (FileSystem::IsRemoteFile(result->target) || !fs.DirectoryExists(result->target))) {
			auto given = StringUtil::Lower(base.substr(dot + 1));
			for (auto e : FILE_EXTENSIONS) {
				if (given == e || given == "xml") {
					throw BinderException("%s: '%s' is a .%s file; the target is a directory, or a file ending in %s "
					                      "for one invoice [write.file]",
					                      result->caller, result->target, given, ext);
				}
			}
		}
	}
	if (!file_column.empty() && result->single) {
		throw BinderException("%s: file_column names the files in a directory; '%s' is one file. Write into a directory, "
		                      "or leave file_column out [write.file]",
		                      result->caller, result->target);
	}
	auto statement = ReadStatementOptions(context, format);
	result->existing = statement.existing;
	result->existing_known = statement.read;
	return std::move(result);
}

struct Staged {
	string name;  // final file name
	string path;  // staged file
};

struct CopyGlobalState : public GlobalFunctionData {
	explicit CopyGlobalState(FileSystem &fs_p) : fs(fs_p) {
	}
	~CopyGlobalState() override { // a sink that threw (disk full, interrupt) leaves no stage behind
		Cleanup();
	}
	void Cleanup() {
		if (stage_dir.empty()) {
			return;
		}
		try {
			fs.RemoveDirectory(stage_dir);
		} catch (...) {
		}
		stage_dir.clear();
	}

	std::mutex lock;
	FileSystem &fs;
	string given_path; // what DuckDB writes to: the target, or its tmp_ file when the target exists
	string stage_dir;
	idx_t rows = 0;
	Report report;
	vector<Staged> staged;
	string single_content;
	std::unordered_map<string, string> taken; // lower-case name -> invoice number
	edi::KsefOptions ksef;                    // ksef: the bind's, with the default prepared_at of this run
	std::unordered_map<string, string> controls; // EDI control number -> invoice number (decision 11)
};

struct CopyLocalState : public LocalFunctionData {};

unique_ptr<GlobalFunctionData> CopyInitGlobal(ClientContext &context, FunctionData &bind_data, const string &file_path) {
	auto state = make_uniq<CopyGlobalState>(FileSystem::GetFileSystem(context));
	state->given_path = file_path;
	state->ksef = KsefAtRun(bind_data.Cast<CopyBindData>().ksef, context);
	return std::move(state);
}

unique_ptr<LocalFunctionData> CopyInitLocal(ExecutionContext &, FunctionData &) {
	return make_uniq<CopyLocalState>();
}

//! Letters, digits, '.', '-', '_'; everything else '_'. Windows device names, trailing dots and long names get a '_'.
string SafeName(const string &number) {
	string s;
	for (unsigned char c : number) {
		s += (std::isalnum(c) || c == '.' || c == '-' || c == '_') ? static_cast<char>(c) : '_';
	}
	if (s.size() > 196) {
		s = s.substr(0, 196) + "_";
	}
	if (!s.empty() && s.back() == '.') {
		s += '_';
	}
	auto stem = StringUtil::Upper(s.substr(0, s.find('.')));
	static const char *const DEVICES[] = {"CON",  "PRN",  "AUX",  "NUL",  "COM1", "COM2", "COM3", "COM4",
	                                      "COM5", "COM6", "COM7", "COM8", "COM9", "LPT1", "LPT2", "LPT3",
	                                      "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9", nullptr};
	for (auto d = DEVICES; *d; d++) {
		if (stem == *d) {
			s = "_" + s;
		}
	}
	return s;
}

void FileProblem(Outcome &o, const string &message) {
	Diagnostic d;
	d.kind = edi::DiagKind::Write;
	d.rule = "write.file";
	d.message = message;
	o.write.problems.push_back(std::move(d));
	o.write.payload.clear();
}

//! Where the files wait until every invoice is checked: inside an existing target directory (so a read-only parent
//! does not matter and the rename stays on one file system), else next to the target, else (remote) in the temp dir.
string StageDirFor(FileSystem &fs, const CopyBindData &bind) {
	char suffix[17];
	std::snprintf(suffix, sizeof(suffix), "%016llx", static_cast<unsigned long long>(RandomEngine().NextRandomInteger64()));
	if (FileSystem::IsRemoteFile(bind.target)) {
		return (std::filesystem::temp_directory_path() / (string(".erpl_edi_stage_") + suffix)).string();
	}
	if (fs.DirectoryExists(bind.target)) {
		return fs.JoinPath(bind.target, string(".erpl_edi_stage_") + suffix);
	}
	return ParentDir(bind.target) + "/.erpl_edi_stage_" + suffix;
}

void WriteFile(FileSystem &fs, const string &path, const string &content) {
	auto handle = fs.OpenFile(path, FileFlags::FILE_FLAGS_WRITE | FileFlags::FILE_FLAGS_FILE_CREATE_NEW);
	handle->Write(QueryContext(), (void *)content.data(), content.size(), 0);
	handle->Sync();
	handle->Close();
}

//! The control number of one interchange (decision 11): "" when it can be used; else why not. With `reserve` (the
//! row's content is fine) a usable number is also taken, so a later row with it fails. X12 numbers are compared as
//! numbers (042 is 42), EDIFACT references as written.
string ControlProblem(const CopyBindData &bind, CopyGlobalState &state, const string &control, bool control_null,
                      const string &number, bool reserve) {
	const bool x12 = bind.request.format == WriteFormat::X12;
	const auto target = x12 ? edi::EdiTarget::X12 : edi::EdiTarget::Edifact;
	if (control.empty()) {
		return control_null || bind.control_col.IsValid()
		           ? "control_column is NULL; every interchange needs its control number"
		           : "the invoice has no number to be the interchange reference; give one, or name control_column";
	}
	if (!edi::IsControlNumber(target, control)) {
		return x12 ? "the control number '" + control + "' must be a whole number from 1 to 999999999 (ISA13, GS06)"
		           : "the interchange reference '" + control + "' must have 1 to 14 printable characters without spaces "
		             "and + : ' ? (UNB 0020)" + (bind.control_col.IsValid() ? "" : "; the invoice number is used unless "
		                                                                            "you name control_column");
	}
	if (!reserve) {
		return string();
	}
	auto key = x12 ? control.substr(std::min(control.find_first_not_of('0'), control.size())) : control;
	std::lock_guard<std::mutex> guard(state.lock);
	auto taken = state.controls.find(key);
	if (taken != state.controls.end()) {
		return "the control number '" + control + "' is already used by invoice '" + taken->second +
		       "'; each interchange needs its own";
	}
	state.controls.emplace(key, number);
	return string();
}

void CopySink(ExecutionContext &context, FunctionData &bind_data, GlobalFunctionData &gstate, LocalFunctionData &,
              DataChunk &input) {
	auto &bind = bind_data.Cast<CopyBindData>();
	auto &state = gstate.Cast<CopyGlobalState>();
	auto &fs = state.fs;
	for (idx_t r = 0; r < input.size(); r++) {
		if (context.client.IsInterrupted()) {
			throw InterruptException();
		}
		child_list_t<Value> fields;
		string file_name, logo, control, number;
		bool control_null = false;
		for (idx_t c = 0; c < input.ColumnCount(); c++) {
			auto v = input.data[c].GetValue(r);
			if (bind.control_col.IsValid() && c == bind.control_col.GetIndex()) {
				control_null = v.IsNull();
				control = v.IsNull() ? string() : v.ToString();
				continue;
			}
			if (bind.number_col.IsValid() && c == bind.number_col.GetIndex() && !v.IsNull()) {
				number = v.ToString();
			}
			if (bind.file_col.IsValid() && c == bind.file_col.GetIndex()) {
				file_name = v.IsNull() ? string() : v.ToString();
				continue;
			}
			if (bind.logo_col.IsValid() && c == bind.logo_col.GetIndex()) {
				logo = v.IsNull() ? string() : StringValue::Get(v);
				continue;
			}
			fields.emplace_back(Identifier(bind.names[c]), std::move(v));
		}
		Outcome o;
		if (edi::IsEdi(bind.request.format)) {
			auto envelope = bind.envelope;
			auto given = bind.control_col.IsValid() ? control : number;
			const auto target = bind.request.format == WriteFormat::X12 ? edi::EdiTarget::X12 : edi::EdiTarget::Edifact;
			// the content first: a row's own problems are named whatever its control number, and only a row that
			// is written takes its number. A number that cannot be one fails the row; the writer gets a stand-in.
			envelope.control = edi::IsControlNumber(target, given) ? given : string("1");
			o = WriteRow(Value::STRUCT(std::move(fields)), bind.request, std::cref(envelope));
			auto problem = ControlProblem(bind, state, given, control_null, number, o.ok());
			if (!problem.empty()) {
				if (o.number.empty()) {
					o.number = number;
				}
				Diagnostic d;
				d.kind = edi::DiagKind::Write;
				d.rule = "write.envelope";
				d.location = bind.control_col.IsValid() ? "control_column" : "number";
				d.message = problem;
				o.write.problems.push_back(std::move(d));
				o.write.payload.clear();
			}
		} else {
			FormatOptions options;
			if (bind.request.zugferd) {
				options.emplace<PdfRender>(PdfRender {bind.pdf, logo});
			} else if (bind.request.format == WriteFormat::Ksef) {
				options = std::cref(state.ksef);
			}
			o = WriteRow(Value::STRUCT(std::move(fields)), bind.request, options);
		}

		std::unique_lock<std::mutex> guard(state.lock);
		auto row = state.rows++;
		string stage_path; // written after the lock is released: the fsync of one file does not hold up the others
		if (o.ok()) {
			if (bind.single) {
				if (row > 0) {
					FileProblem(o, "'" + bind.target + "' takes one invoice, the query gives more; write into a directory");
				} else if (bind.existing == Existing::Refuse && fs.FileExists(bind.target)) {
					FileProblem(o, "'" + bind.target + "' exists; pass OVERWRITE to replace it");
				}
			} else {
				string name;
				if (bind.file_col.IsValid()) {
					name = file_name;
					if (!EndsWith(name, bind.ext)) {
						name += bind.ext;
					}
					if (file_name.empty() || SafeName(name) != name) {
						FileProblem(o, "file_column gives '" + file_name +
						                   "', a file name may hold letters, digits, '.', '-' and '_' only (at most 200 "
						                   "bytes, no device name like CON, no trailing '.')");
						name.clear();
					}
				} else {
					name = SafeName(o.number) + bind.ext;
				}
				if (!name.empty()) {
					auto key = StringUtil::Lower(name);
					auto taken = state.taken.find(key);
					if (taken != state.taken.end()) {
						FileProblem(o, "the file name '" + name + "' is already used by invoice '" + taken->second +
						                   "' (names are compared without case); give each invoice its own name with "
						                   "file_column");
					} else {
						state.taken.emplace(key, o.number);
						auto final_path = fs.JoinPath(bind.target, name);
						// remote targets too (one HEAD request per file): publishing would overwrite without a word
						if (bind.existing == Existing::Refuse && fs.FileExists(final_path)) {
							FileProblem(o, "'" + final_path + "' exists; pass OVERWRITE to replace files of the same name");
						}
					}
				}
				if (o.ok() && !state.report.Failed()) { // after the first problem nothing more is staged
					if (state.stage_dir.empty()) {
						auto dir = StageDirFor(fs, bind);
						if (!FileSystem::IsRemoteFile(bind.target)) {
							CreateDirectories(fs, ParentDir(bind.target)); // the stage sits next to the target
						}
						fs.CreateDirectory(dir);
						state.stage_dir = dir;
					}
					stage_path = fs.JoinPath(state.stage_dir, std::to_string(state.staged.size()) + bind.ext);
					state.staged.push_back({name, stage_path});
				}
			}
		}
		state.report.Add(o, row);
		if (o.ok() && bind.single) {
			state.single_content = o.Content();
		}
		guard.unlock();
		if (!stage_path.empty()) {
			WriteFile(fs, stage_path, o.Content());
		}
	}
}

void CopyCombine(ExecutionContext &, FunctionData &, GlobalFunctionData &, LocalFunctionData &) {
}

void CopyFinalize(ClientContext &context, FunctionData &bind_data, GlobalFunctionData &gstate) {
	auto &bind = bind_data.Cast<CopyBindData>();
	auto &state = gstate.Cast<CopyGlobalState>();
	auto &fs = state.fs;
	std::lock_guard<std::mutex> guard(state.lock);
	if (state.report.Failed()) {
		state.Cleanup();
		auto msg = state.report.Message(bind.caller, edi::RequestName(bind.request),
		                                state.report.ContentProblems()
		                                    ? "Nothing was written. " + CheckQuery(bind.request, "(<your query>)", &bind.ksef)
		                                    : string("Nothing was written."),
		                                true);
		if (!bind.existing_known) {
			msg += "\n(The statement's options could not be read, so existing files are refused; run the COPY as plain SQL "
			       "to use OVERWRITE.)";
		}
		throw InvalidInputException(msg);
	}
	if (bind.single) {
		if (state.rows == 0) {
			// Zero rows write nothing. DuckDB moves its tmp_ file onto an existing target afterwards: let it move the
			// target onto itself.
			if (state.given_path != bind.target && fs.FileExists(bind.target)) {
				fs.MoveFile(bind.target, state.given_path);
			}
			return;
		}
		if (fs.FileExists(state.given_path)) {
			fs.RemoveFile(state.given_path);
		}
		WriteFile(fs, state.given_path, state.single_content);
		return;
	}
	if (state.staged.empty()) {
		return;
	}
	const bool remote = FileSystem::IsRemoteFile(bind.target);
	if (!remote && !fs.DirectoryExists(bind.target)) {
		fs.CreateDirectory(bind.target);
	}
	idx_t published = 0;
	try {
		for (auto &s : state.staged) {
			auto final_path = fs.JoinPath(bind.target, s.name);
			if (remote) {
				auto handle = fs.OpenFile(s.path, FileFlags::FILE_FLAGS_READ);
				string content(handle->GetFileSize(), '\0');
				handle->Read(QueryContext(), (void *)content.data(), content.size(), 0);
				WriteFile(fs, final_path, content);
			} else {
				if (fs.FileExists(final_path)) {
					fs.RemoveFile(final_path);
				}
				fs.MoveFile(s.path, final_path);
			}
			published++;
		}
	} catch (std::exception &e) {
		state.Cleanup();
		throw IOException("%s: publishing stopped after %llu of %llu files in '%s' [write.file]: %s", bind.caller,
		                  (unsigned long long)published, (unsigned long long)state.staged.size(), bind.target,
		                  e.what());
	}
	state.Cleanup();
}

//! Every format declares every option of COPY_OPTIONS: the bind then says "option language is for FORMAT zugferd"
//! instead of DuckDB's bare "unrecognized option".
void CopyOptions(ClientContext &, CopyOptionsInput &input) {
	for (auto &o : COPY_OPTIONS) {
		auto type = o.type == LogicalTypeId::LIST ? LogicalType::LIST(LogicalType::VARCHAR) : LogicalType(o.type);
		input.options[Identifier(o.name)] = CopyOption(type, CopyOptionMode::WRITE_ONLY);
	}
}

template <WriteFormat F>
unique_ptr<FunctionData> CopyBind(ClientContext &context, CopyFunctionBindInput &input, const vector<Identifier> &names,
                                  const vector<LogicalType> &sql_types) {
	return CopyBindFor(context, input, names, sql_types, edi::FormatName(F));
}

unique_ptr<FunctionData> PdfCopyBind(ClientContext &context, CopyFunctionBindInput &input, const vector<Identifier> &names,
                                     const vector<LogicalType> &sql_types) {
	return CopyBindFor(context, input, names, sql_types, "zugferd");
}

CopyFunction MakeCopy(const string &format, copy_to_bind_t bind, copy_options_t options, const char *extension) {
	CopyFunction copy {Identifier(format)};
	copy.copy_options = options;
	copy.copy_to_bind = bind;
	copy.copy_to_initialize_global = CopyInitGlobal;
	copy.copy_to_initialize_local = CopyInitLocal;
	copy.copy_to_sink = CopySink;
	copy.copy_to_combine = CopyCombine;
	copy.copy_to_finalize = CopyFinalize;
	copy.extension = extension;
	return copy;
}

//! COPY (FORMAT zugferd) and to_zugferd_pdf: the CII of W1 in a PDF/A-3b (ADR 0007).
void RegisterZugferd(ExtensionLoader &loader) {
	loader.RegisterFunction(MakeCopy("zugferd", PdfCopyBind, CopyOptions, "pdf"));
	ScalarFunction pdf(Identifier("to_zugferd_pdf"),
	                   {FunctionParameter(Identifier("invoice"), LogicalType::ANY),
	                    FunctionParameter(Identifier("profile"), LogicalType::VARCHAR, Value(LogicalType::VARCHAR)),
	                    FunctionParameter(Identifier("language"), LogicalType::VARCHAR, Value(LogicalType::VARCHAR)),
	                    FunctionParameter(Identifier("logo"), LogicalType::BLOB, Value(LogicalType::BLOB)),
	                    FunctionParameter(Identifier("accent"), LogicalType::VARCHAR, Value(LogicalType::VARCHAR)),
	                    FunctionParameter(Identifier("footer"), LogicalType::VARCHAR, Value(LogicalType::VARCHAR)),
	                    FunctionParameter(Identifier("template"), LogicalType::VARCHAR, Value(LogicalType::VARCHAR)),
	                    FunctionParameter(Identifier("allow_lossy"), LogicalType::BOOLEAN, Value::BOOLEAN(false))},
	                   LogicalType::BLOB, PdfFunction, PdfBind);
	pdf.SetNullHandling(FunctionNullHandling::SPECIAL_HANDLING);
	pdf.SetFallible();
	pdf.SetStability(FunctionStability::CONSISTENT);
	loader.RegisterFunction(pdf);
}

template <WriteFormat F>
void RegisterFormat(ExtensionLoader &loader) {
	string format = edi::FormatName(F);
	loader.RegisterFunction(MakeCopy(format, CopyBind<F>, CopyOptions, "xml"));

	ScalarFunction to(Identifier("to_" + format),
	                  {FunctionParameter(Identifier("invoice"), LogicalType::ANY),
	                   FunctionParameter(Identifier("syntax"), LogicalType::VARCHAR, Value(LogicalType::VARCHAR)),
	                   FunctionParameter(Identifier("allow_lossy"), LogicalType::BOOLEAN, Value::BOOLEAN(false))},
	                  LogicalType::VARCHAR, ToFunction, ToBind<F>);
	to.SetNullHandling(FunctionNullHandling::SPECIAL_HANDLING);
	to.SetFallible(); // an invoice that cannot be written is an error
	to.SetStability(FunctionStability::CONSISTENT);
	loader.RegisterFunction(to);
}

//! An amount for the totals check. DOUBLE through DECIMAL, because its text can have an exponent (5.55e-17).
string AmountText(const In &in) {
	auto *v = in.Raw();
	if (v && (v->type().id() == LogicalTypeId::DOUBLE || v->type().id() == LogicalTypeId::FLOAT)) {
		auto exact = v->DefaultTryCastAs(LogicalType::DECIMAL(38, 4));
		return exact ? exact->ToString() : in.Str();
	}
	auto text = in.Str();
	edi::Decimal d;
	return edi::Decimal::Parse(text, d) ? d.Round(4).ToString() : text;
}

} // namespace

void CheckInvoiceColumns(const string &caller, const LogicalType &given) {
	vector<string> errors;
	CheckShape(given, InvoiceType(), "", errors, {});
	ThrowShape(caller, errors);
}

edi::Invoice InvoiceAmounts(const Value &row) {
	const In v(&row);
	edi::Invoice inv;
	auto t = v["totals"];
	inv.totals.line_net = AmountText(t["line_net"]);
	inv.totals.allowances = AmountText(t["allowances"]);
	inv.totals.charges = AmountText(t["charges"]);
	inv.totals.tax = AmountText(t["tax"]);
	inv.totals.tax_inclusive = AmountText(t["tax_inclusive"]);
	inv.totals.prepaid = AmountText(t["prepaid"]);
	inv.totals.rounding = AmountText(t["rounding"]);
	inv.totals.payable = AmountText(t["payable"]);
	for (auto &l : v["lines"].List()) {
		edi::InvoiceLine line;
		line.id = l["id"].Str();
		line.net_amount = AmountText(l["net_amount"]);
		inv.lines.push_back(std::move(line));
	}
	for (auto &b : v["vat_breakdown"].List()) {
		edi::VatBreakdown breakdown;
		breakdown.tax = AmountText(b["tax"]);
		inv.vat_breakdown.push_back(std::move(breakdown));
	}
	for (auto &a : v["allowances_charges"].List()) {
		edi::AllowanceCharge ac;
		auto *flag = a["is_charge"].Raw();
		auto is_charge = flag ? flag->DefaultTryCastAs(LogicalType::BOOLEAN) : optional<Value>();
		ac.is_charge_unknown = !is_charge || is_charge->IsNull();
		ac.is_charge = !ac.is_charge_unknown && is_charge->GetValue<bool>();
		ac.amount = AmountText(a["amount"]);
		inv.allowances_charges.push_back(std::move(ac));
	}
	return inv;
}

void RegisterWriteFunctions(ExtensionLoader &loader) {
	RegisterFormat<WriteFormat::XRechnung>(loader);
	RegisterFormat<WriteFormat::Peppol>(loader);
	RegisterFormat<WriteFormat::Ubl>(loader);
	RegisterFormat<WriteFormat::Cii>(loader);

	RegisterZugferd(loader);
	// EDIFACT INVOIC and X12 810 (ADR 0006, E1b): COPY only; scalars may follow
	loader.RegisterFunction(MakeCopy("edifact", CopyBind<WriteFormat::Edifact>, CopyOptions, "edi"));
	loader.RegisterFunction(MakeCopy("x12", CopyBind<WriteFormat::X12>, CopyOptions, "x12"));
	// KSeF FA(3) (ADR 0009 track D)
	loader.RegisterFunction(MakeCopy("ksef", CopyBind<WriteFormat::Ksef>, CopyOptions, "xml"));
	// the KSeF options (drop … system_info) have NULL defaults: not given; check_invoice takes the same ones
	ScalarFunction to_ksef(
	    Identifier("to_ksef"),
	    {FunctionParameter(Identifier("invoice"), LogicalType::ANY),
	     FunctionParameter(Identifier("drop"), LogicalType::LIST(LogicalType::VARCHAR), Value(LogicalType::LIST(LogicalType::VARCHAR))),
	     FunctionParameter(Identifier("cash_accounting"), LogicalType::BOOLEAN, Value(LogicalType::BOOLEAN)),
	     FunctionParameter(Identifier("self_billing"), LogicalType::BOOLEAN, Value(LogicalType::BOOLEAN)),
	     FunctionParameter(Identifier("split_payment"), LogicalType::BOOLEAN, Value(LogicalType::BOOLEAN)),
	     FunctionParameter(Identifier("triangular"), LogicalType::BOOLEAN, Value(LogicalType::BOOLEAN)),
	     FunctionParameter(Identifier("prepared_at"), LogicalType::TIMESTAMP_TZ, Value(LogicalType::TIMESTAMP_TZ)),
	     FunctionParameter(Identifier("system_info"), LogicalType::VARCHAR, Value(LogicalType::VARCHAR)),
	     FunctionParameter(Identifier("allow_lossy"), LogicalType::BOOLEAN, Value::BOOLEAN(false))},
	    LogicalType::VARCHAR, ToFunction, KsefToBind);
	to_ksef.SetNullHandling(FunctionNullHandling::SPECIAL_HANDLING);
	to_ksef.SetFallible();
	// the default prepared_at is the start of the running transaction: never folded into a prepared plan
	to_ksef.SetStability(FunctionStability::CONSISTENT_WITHIN_QUERY);
	loader.RegisterFunction(to_ksef);

	ScalarFunction check(
	    Identifier("check_invoice"),
	    {FunctionParameter(Identifier("invoice"), LogicalType::ANY), FunctionParameter(Identifier("format"), LogicalType::VARCHAR),
	     FunctionParameter(Identifier("syntax"), LogicalType::VARCHAR, Value(LogicalType::VARCHAR)),
	     FunctionParameter(Identifier("allow_lossy"), LogicalType::BOOLEAN, Value::BOOLEAN(false)),
	     FunctionParameter(Identifier("profile"), LogicalType::VARCHAR, Value(LogicalType::VARCHAR)),
	     // format ksef only
	     FunctionParameter(Identifier("drop"), LogicalType::LIST(LogicalType::VARCHAR), Value(LogicalType::LIST(LogicalType::VARCHAR))),
	     FunctionParameter(Identifier("cash_accounting"), LogicalType::BOOLEAN, Value(LogicalType::BOOLEAN)),
	     FunctionParameter(Identifier("self_billing"), LogicalType::BOOLEAN, Value(LogicalType::BOOLEAN)),
	     FunctionParameter(Identifier("split_payment"), LogicalType::BOOLEAN, Value(LogicalType::BOOLEAN)),
	     FunctionParameter(Identifier("triangular"), LogicalType::BOOLEAN, Value(LogicalType::BOOLEAN)),
	     FunctionParameter(Identifier("prepared_at"), LogicalType::TIMESTAMP_TZ, Value(LogicalType::TIMESTAMP_TZ)),
	     FunctionParameter(Identifier("system_info"), LogicalType::VARCHAR, Value(LogicalType::VARCHAR))},
	    LogicalType::LIST(DiagnosticType()), CheckFunction, CheckBind);
	check.SetNullHandling(FunctionNullHandling::SPECIAL_HANDLING);
	check.SetStability(FunctionStability::CONSISTENT_WITHIN_QUERY); // as to_ksef: the default prepared_at is per run
	loader.RegisterFunction(check);
}

} // namespace duckdb
