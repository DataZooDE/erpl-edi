#include "edi_invoice_value.hpp"

#include "duckdb/main/client_context.hpp"
#include "edi_files.hpp"
#include "edi_fields.hpp"

namespace duckdb {

namespace {

using edi::Diagnostic;

//! Builds STRUCT and LIST values against the edi_invoice type, by field name, so the C++ code
//! below and the SQL type text in edi_types.cpp cannot drift apart silently.
class Builder {
public:
	explicit Builder(std::vector<Diagnostic> &warnings) : warnings_(warnings) {
	}

	using Fields = std::vector<std::pair<const char *, Value>>;

	//! A STRUCT of `type` from named fields; NULL when every field is NULL. An unknown name is a bug.
	static Value Struct(const LogicalType &type, Fields fields) {
		auto &children = StructType::GetChildTypes(type);
		vector<Value> values;
		values.reserve(children.size());
		for (auto &c : children) {
			values.emplace_back(c.second);
		}
		bool any = false;
		for (auto &f : fields) {
			bool found = false;
			for (idx_t i = 0; i < children.size(); i++) {
				if (children[i].first == f.first) {
					any |= !f.second.IsNull();
					values[i] = std::move(f.second);
					found = true;
					break;
				}
			}
			if (!found) {
				throw InternalException("edi_invoice has no field '%s'", f.first);
			}
		}
		if (!any) {
			return Value(type);
		}
		return Value::STRUCT(type, std::move(values));
	}

	static const LogicalType &Child(const LogicalType &struct_type, const char *name) {
		for (auto &c : StructType::GetChildTypes(struct_type)) {
			if (c.first == name) {
				return c.second;
			}
		}
		throw InternalException("edi_invoice has no field '%s'", name);
	}

	static Value List(const LogicalType &list_type, vector<Value> items) {
		if (items.empty()) {
			return Value(list_type);
		}
		return Value::LIST(ListType::GetChildType(list_type), std::move(items));
	}

	static Value Str(const std::string &s) {
		return s.empty() ? Value(LogicalType::VARCHAR) : Value(ValidUtf8(s));
	}

	//! A tri-state flag of the model: "true", "false", or "" (NULL).
	static Value Bool(const std::string &s) {
		return s == "true" ? Value::BOOLEAN(true) : s == "false" ? Value::BOOLEAN(false) : Value(LogicalType::BOOLEAN);
	}

	static Value Strings(const std::vector<std::string> &items) {
		vector<Value> v;
		for (auto &s : items) {
			v.push_back(Str(s));
		}
		return List(LogicalType::LIST(LogicalType::VARCHAR), std::move(v));
	}

	//! An exact decimal string into DECIMAL(w,s): shape and range are checked here so a bad value is
	//! a warning naming the column, never a silent NULL.
	Value Dec(const std::string &text, const LogicalType &type, const std::string &path) {
		if (text.empty()) {
			return Value(type);
		}
		size_t i = 0;
		if (text[i] == '+' || text[i] == '-') {
			i++;
		}
		size_t int_digits = 0, frac_digits = 0, significant_int = 0;
		bool dot = false, ok = i < text.size(), leading = true, dropped_nonzero = false;
		const auto max_frac = DecimalType::GetScale(type);
		for (; i < text.size() && ok; i++) {
			char c = text[i];
			if (c >= '0' && c <= '9') {
				if (dot) {
					frac_digits++;
					if (frac_digits > max_frac && c != '0') {
						dropped_nonzero = true; // 10.000000 fits exactly; 336.90005 is rounded
					}
				} else {
					int_digits++;
					if (c != '0' || !leading) {
						leading = false;
						significant_int++;
					}
				}
			} else if (c == '.' && !dot) {
				dot = true;
			} else {
				ok = false;
			}
		}
		ok = ok && (int_digits + frac_digits) > 0;
		if (!ok) {
			Warn(path, "'" + Snippet(text) + "' is not a decimal number (expected digits with a '.' as decimal "
			                                 "separator); " + path + " is NULL");
			return Value(type);
		}
		auto width = DecimalType::GetWidth(type);
		auto scale = DecimalType::GetScale(type);
		if (significant_int > static_cast<size_t>(width - scale)) {
			Warn(path, "'" + Snippet(text) + "' is too large for " + path + " (at most " +
			               std::to_string(width - scale) + " digits before the decimal point); " + path +
			               " is NULL");
			return Value(type);
		}
		auto cast = Value(text).DefaultTryCastAs(type);
		if (!cast) {
			Warn(path, "'" + Snippet(text) + "' cannot be converted to " + type.ToString() + "; " + path + " is NULL");
			return Value(type);
		}
		if (dropped_nonzero) {
			Warn(path, "'" + Snippet(text) + "' has more than " + std::to_string(scale) + " decimal places; " + path +
			               " is rounded to " + cast->ToString());
		}
		return std::move(*cast);
	}

	//! "YYYY-MM-DD" (the mappers' canonical form) into DATE; an impossible date (2024-02-30) warns.
	Value Date(const std::string &text, const std::string &path) {
		if (text.empty()) {
			return Value(LogicalType::DATE);
		}
		bool shape = text.size() == 10 && text[4] == '-' && text[7] == '-';
		for (size_t i = 0; shape && i < text.size(); i++) {
			shape = (i == 4 || i == 7) || (text[i] >= '0' && text[i] <= '9');
		}
		optional<Value> cast;
		if (shape) {
			cast = Value(text).DefaultTryCastAs(LogicalType::DATE);
		}
		if (!cast) {
			Warn(path, "'" + Snippet(text) + "' is not a valid calendar date; " + path + " is NULL");
			return Value(LogicalType::DATE);
		}
		// A real calendar date can still be no invoice date: year 0000 would become 1 BC.
		auto year = duckdb::Date::ExtractYear(cast->GetValue<date_t>());
		if (year < 1900 || year > 2999) {
			Warn(path, "'" + Snippet(text) + "' is not a plausible date (the year is outside 1900-2999); " + path +
			               " is NULL");
			return Value(LogicalType::DATE);
		}
		return std::move(*cast);
	}

	//! Decimal digits (an optional sign) into BIGINT: a count, a depth.
	Value Int(const std::string &text, const std::string &path) {
		if (text.empty()) {
			return Value(LogicalType::BIGINT);
		}
		size_t start = text[0] == '-' || text[0] == '+' ? 1 : 0;
		bool ok = text.size() > start && text.size() - start <= 18;
		for (size_t i = start; ok && i < text.size(); i++) {
			ok = text[i] >= '0' && text[i] <= '9';
		}
		if (!ok) {
			Warn(path, "'" + Snippet(text) + "' is not a whole number; " + path + " is NULL");
			return Value(LogicalType::BIGINT);
		}
		return Value::BIGINT(std::stoll(text));
	}

	Value Timestamp(const std::string &text, const std::string &path) {
		if (text.empty()) {
			return Value(LogicalType::TIMESTAMP);
		}
		auto cast = Value(text).DefaultTryCastAs(LogicalType::TIMESTAMP);
		if (!cast) {
			Warn(path, "'" + Snippet(text) + "' is not a valid timestamp; " + path + " is NULL");
			return Value(LogicalType::TIMESTAMP);
		}
		return std::move(*cast);
	}

private:
	static std::string Snippet(const std::string &text) {
		auto s = ValidUtf8(text.size() > 40 ? text.substr(0, 40) + "..." : text);
		return s;
	}

	void Warn(const std::string &path, std::string message) {
		Diagnostic d;
		d.kind = edi::DiagKind::Mapping;
		d.severity = edi::Severity::Warning;
		d.rule = "map.value";
		d.location = path;
		d.message = std::move(message);
		warnings_.push_back(std::move(d));
	}

	std::vector<Diagnostic> &warnings_;
};

std::string Idx(const std::string &path, size_t i) {
	return path + "[" + std::to_string(i + 1) + "]";
}

Value SchemeValue(const LogicalType &type, const edi::SchemeId &s) {
	return Builder::Struct(type, {{"scheme", Builder::Str(s.scheme)}, {"id", Builder::Str(s.id)}});
}

Value NoteList(const LogicalType &list_type, const std::vector<edi::Note> &items) {
	vector<Value> v;
	for (auto &n : items) {
		v.push_back(Builder::Struct(ListType::GetChildType(list_type),
		                            {{"subject_code", Builder::Str(n.subject_code)}, {"text", Builder::Str(n.text)}}));
	}
	return Builder::List(list_type, std::move(v));
}

Value SchemeList(const LogicalType &list_type, const std::vector<edi::SchemeId> &items) {
	vector<Value> v;
	for (auto &s : items) {
		v.push_back(SchemeValue(ListType::GetChildType(list_type), s));
	}
	return Builder::List(list_type, std::move(v));
}

Value PartyValue(const LogicalType &t, const edi::Party &p) {
	using B = Builder;
	auto &addr = B::Child(t, "address");
	auto &contact = B::Child(t, "contact");
	return B::Struct(
	    t, {{"name", B::Str(p.name)},
	        {"trading_name", B::Str(p.trading_name)},
	        {"ids", SchemeList(B::Child(t, "ids"), p.ids)},
	        {"legal_id", SchemeValue(B::Child(t, "legal_id"), p.legal_id)},
	        {"vat_id", B::Str(p.vat_id)},
	        {"tax_number", B::Str(p.tax_number)},
	        {"legal_info", B::Str(p.legal_info)},
	        {"electronic_address", SchemeValue(B::Child(t, "electronic_address"), p.electronic_address)},
	        {"address", B::Struct(addr, {{"lines", B::Strings(p.address.lines)},
	                                     {"city", B::Str(p.address.city)},
	                                     {"postcode", B::Str(p.address.postcode)},
	                                     {"subdivision", B::Str(p.address.subdivision)},
	                                     {"country", B::Str(p.address.country)}})},
	        {"contact", B::Struct(contact, {{"name", B::Str(p.contact.name)},
	                                        {"phone", B::Str(p.contact.phone)},
	                                        {"email", B::Str(p.contact.email)}})}});
}

Value AllowanceCharges(Builder &b, const LogicalType &list_type, const std::vector<edi::AllowanceCharge> &acs,
                       const std::string &path) {
	auto &t = ListType::GetChildType(list_type);
	vector<Value> v;
	for (size_t i = 0; i < acs.size(); i++) {
		auto &a = acs[i];
		auto p = Idx(path, i);
		v.push_back(Builder::Struct(
		    t, {{"is_charge", Value::BOOLEAN(a.is_charge)},
		        {"amount", b.Dec(a.amount, Builder::Child(t, "amount"), p + ".amount")},
		        {"base_amount", b.Dec(a.base_amount, Builder::Child(t, "base_amount"), p + ".base_amount")},
		        {"percent", b.Dec(a.percent, Builder::Child(t, "percent"), p + ".percent")},
		        {"reason", Builder::Str(a.reason)},
		        {"reason_code", Builder::Str(a.reason_code)},
		        {"vat_category", Builder::Str(a.vat_category)},
		        {"vat_rate", b.Dec(a.vat_rate, Builder::Child(t, "vat_rate"), p + ".vat_rate")}}));
	}
	return Builder::List(list_type, std::move(v));
}

Value VatAmounts(Builder &b, const LogicalType &list_type, const std::vector<edi::KsefVatAmount> &items,
                 const std::string &path) {
	auto &t = ListType::GetChildType(list_type);
	vector<Value> v;
	for (size_t i = 0; i < items.size(); i++) {
		auto p = Idx(path, i);
		v.push_back(Builder::Struct(t, {{"category", Builder::Str(items[i].category)},
		                                {"rate", b.Dec(items[i].rate, Builder::Child(t, "rate"), p + ".rate")},
		                                {"taxable", b.Dec(items[i].taxable, Builder::Child(t, "taxable"), p + ".taxable")},
		                                {"tax", b.Dec(items[i].tax, Builder::Child(t, "tax"), p + ".tax")}}));
	}
	return Builder::List(list_type, std::move(v));
}

Value AmountReasons(Builder &b, const LogicalType &list_type, const std::vector<edi::KsefAmountReason> &items,
                    const std::string &path) {
	auto &t = ListType::GetChildType(list_type);
	vector<Value> v;
	for (size_t i = 0; i < items.size(); i++) {
		v.push_back(Builder::Struct(t, {{"amount", b.Dec(items[i].amount, Builder::Child(t, "amount"), Idx(path, i) + ".amount")},
		                                {"reason", Builder::Str(items[i].reason)}}));
	}
	return Builder::List(list_type, std::move(v));
}

//! The ksef column (ADR 0009 decision 9); NULL when every field is (every format but KSeF).
Value KsefValue(Builder &b, const LogicalType &T, const edi::KsefInvoice &k) {
	using B = Builder;
	auto &an_t = B::Child(T, "annotations");
	auto &a = k.annotations;
	auto annotations = B::Struct(an_t, {{"cash_accounting", B::Bool(a.cash_accounting)},
	                                    {"self_billing", B::Bool(a.self_billing)},
	                                    {"reverse_charge", B::Bool(a.reverse_charge)},
	                                    {"split_payment", B::Bool(a.split_payment)},
	                                    {"triangular", B::Bool(a.triangular)},
	                                    {"new_transport", B::Bool(a.new_transport)},
	                                    {"margin_scheme", B::Str(a.margin_scheme)},
	                                    {"exemption_basis_act", B::Str(a.exemption_basis_act)},
	                                    {"exemption_basis_directive", B::Str(a.exemption_basis_directive)},
	                                    {"exemption_basis_other", B::Str(a.exemption_basis_other)}});
	auto &adv_t = B::Child(T, "advance");
	auto &inv_t = B::Child(adv_t, "invoices");
	vector<Value> invoices;
	for (auto &r : k.advance.invoices) {
		invoices.push_back(B::Struct(ListType::GetChildType(inv_t), {{"number", B::Str(r.number)}, {"ksef_number", B::Str(r.ksef_number)}}));
	}
	auto &part_t = B::Child(adv_t, "partial");
	auto &part_e = ListType::GetChildType(part_t);
	vector<Value> partial;
	for (size_t i = 0; i < k.advance.partial.size(); i++) {
		auto &z = k.advance.partial[i];
		auto p = Idx("ksef.advance.partial", i);
		partial.push_back(B::Struct(part_e, {{"date", b.Date(z.date, p + ".date")},
		                                     {"amount", b.Dec(z.amount, B::Child(part_e, "amount"), p + ".amount")},
		                                     {"exchange_rate", b.Dec(z.exchange_rate, B::Child(part_e, "exchange_rate"), p + ".exchange_rate")}}));
	}
	auto advance = B::Struct(adv_t, {{"invoices", B::List(inv_t, std::move(invoices))},
	                                 {"partial", B::List(part_t, std::move(partial))},
	                                 {"vat", VatAmounts(b, B::Child(adv_t, "vat"), k.advance.vat, "ksef.advance.vat")}});
	auto &pay_t = B::Child(T, "payment");
	auto &pp_t = B::Child(pay_t, "partial");
	auto &pp_e = ListType::GetChildType(pp_t);
	vector<Value> paid_parts;
	for (size_t i = 0; i < k.payment.partial.size(); i++) {
		auto &z = k.payment.partial[i];
		auto p = Idx("ksef.payment.partial", i);
		paid_parts.push_back(B::Struct(pp_e, {{"amount", b.Dec(z.amount, B::Child(pp_e, "amount"), p + ".amount")},
		                                      {"date", b.Date(z.date, p + ".date")},
		                                      {"means", B::Str(z.means)}}));
	}
	auto &fa_t = B::Child(pay_t, "factor_accounts");
	vector<Value> factor;
	for (auto &acc : k.payment.factor_accounts) {
		factor.push_back(B::Struct(ListType::GetChildType(fa_t), {{"iban", B::Str(acc.iban)},
		                                                          {"account_number", B::Str(acc.account_number)},
		                                                          {"bic", B::Str(acc.bic)},
		                                                          {"name", B::Str(acc.name)}}));
	}
	auto payment = B::Struct(pay_t, {{"paid", B::Bool(k.payment.paid)},
	                                 {"paid_date", b.Date(k.payment.paid_date, "ksef.payment.paid_date")},
	                                 {"partial", B::List(pp_t, std::move(paid_parts))},
	                                 {"link", B::Str(k.payment.link)},
	                                 {"ipksef", B::Str(k.payment.ipksef)},
	                                 {"factor_accounts", B::List(fa_t, std::move(factor))},
	                                 {"discount_terms", B::Str(k.payment.discount_terms)},
	                                 {"discount_amount", B::Str(k.payment.discount_amount)}});
	auto &set_t = B::Child(T, "settlement");
	auto settlement = B::Struct(set_t, {{"charges", AmountReasons(b, B::Child(set_t, "charges"), k.settlement.charges, "ksef.settlement.charges")},
	                                    {"deductions", AmountReasons(b, B::Child(set_t, "deductions"), k.settlement.deductions,
	                                                                 "ksef.settlement.deductions")}});
	auto &pln_t = B::Child(T, "vat_pln");
	auto &pln_e = ListType::GetChildType(pln_t);
	vector<Value> pln;
	for (size_t i = 0; i < k.vat_pln.size(); i++) {
		auto p = Idx("ksef.vat_pln", i);
		pln.push_back(B::Struct(pln_e, {{"category", B::Str(k.vat_pln[i].category)},
		                                {"rate", b.Dec(k.vat_pln[i].rate, B::Child(pln_e, "rate"), p + ".rate")},
		                                {"tax", b.Dec(k.vat_pln[i].tax, B::Child(pln_e, "tax"), p + ".tax")}}));
	}
	return B::Struct(
	    T, {{"kind", B::Str(k.kind)},
	        {"generated_at", b.Timestamp(k.generated_at, "ksef.generated_at")},
	        {"system_info", B::Str(k.system_info)},
	        {"issue_place", B::Str(k.issue_place)},
	        {"annotations", std::move(annotations)},
	        {"buyer_jst", B::Bool(k.buyer_jst)},
	        {"buyer_vat_group", B::Bool(k.buyer_vat_group)},
	        {"buyer_customer_number", B::Str(k.buyer_customer_number)},
	        {"buyer_id", B::Str(k.buyer_id)},
	        {"seller_status", B::Str(k.seller_status)},
	        {"seller_eori", B::Str(k.seller_eori)},
	        {"buyer_eori", B::Str(k.buyer_eori)},
	        {"correction", B::Struct(B::Child(T, "correction"), {{"reason", B::Str(k.correction.reason)},
	                                                             {"type", B::Str(k.correction.type)},
	                                                             {"period", B::Str(k.correction.period)}})},
	        {"advance", std::move(advance)},
	        {"remaining", VatAmounts(b, B::Child(T, "remaining"), k.remaining, "ksef.remaining")},
	        {"payment", std::move(payment)},
	        {"settlement", std::move(settlement)},
	        {"exchange_rate", b.Dec(k.exchange_rate, B::Child(T, "exchange_rate"), "ksef.exchange_rate")},
	        {"vat_pln", B::List(pln_t, std::move(pln))},
	        {"fiscal_receipt", B::Bool(k.fiscal_receipt)},
	        {"related_parties", B::Bool(k.related_parties)},
	        {"excise_refund", B::Bool(k.excise_refund)}});
}

} // namespace

//! The core fields an invoice cannot be booked without. A NULL one is a map.missing warning (unless a
//! map.value warning already explains why it is NULL), so status 'ok' means: read, mapped, bookable minimum.
static void MissingCoreFields(const Value &invoice, const LogicalType &T, std::vector<edi::Diagnostic> &warnings) {
	struct Core {
		const char *path, *label;
	};
	static const Core CORE[] = {{"number", "number (BT-1)"},
	                            {"issue_date", "issue date (BT-2)"},
	                            {"currency", "currency (BT-5)"},
	                            {"totals.payable", "amount due for payment (BT-115)"}};
	auto field = [&](const string &path) -> Value {
		if (invoice.IsNull()) {
			return Value();
		}
		auto dot = path.find('.');
		auto &children = StructValue::GetChildren(invoice);
		auto &types = StructType::GetChildTypes(T);
		for (idx_t i = 0; i < types.size(); i++) {
			if (types[i].first == path.substr(0, dot)) {
				if (dot == string::npos || children[i].IsNull()) {
					return children[i];
				}
				auto &sub = StructValue::GetChildren(children[i]);
				auto &sub_types = StructType::GetChildTypes(types[i].second);
				for (idx_t j = 0; j < sub_types.size(); j++) {
					if (sub_types[j].first == path.substr(dot + 1)) {
						return sub[j];
					}
				}
			}
		}
		throw InternalException("MissingCoreFields: no field %s in edi_invoice", path);
	};
	for (auto &c : CORE) {
		if (!field(c.path).IsNull()) {
			continue;
		}
		bool explained = false;
		for (auto &w : warnings) {
			explained |= w.location == c.path;
		}
		if (explained) {
			continue;
		}
		Diagnostic d;
		d.kind = edi::DiagKind::Mapping;
		d.severity = edi::Severity::Warning;
		d.rule = "map.missing";
		d.location = c.path;
		d.message = string("the invoice has no ") + c.label + "; " + c.path + " is NULL";
		warnings.push_back(std::move(d));
	}
}

Value InvoiceToValue(const edi::Invoice &inv, const LogicalType &T, std::vector<edi::Diagnostic> &warnings,
                     ClientContext *context) {
	using B = Builder;
	Builder b(warnings);

	auto &env_t = B::Child(T, "envelope");
	auto envelope = B::Struct(env_t, {{"sender", SchemeValue(B::Child(env_t, "sender"), inv.envelope.sender)},
	                               {"receiver", SchemeValue(B::Child(env_t, "receiver"), inv.envelope.receiver)},
	                               {"control_reference", B::Str(inv.envelope.control_reference)},
	                               {"prepared_at", b.Timestamp(inv.envelope.prepared_at, "envelope.prepared_at")},
	                               {"test", inv.envelope.test ? Value::BOOLEAN(true) : Value(LogicalType::BOOLEAN)}});

	auto &prec_t = B::Child(T, "preceding_invoices");
	vector<Value> preceding;
	for (size_t i = 0; i < inv.preceding_invoices.size(); i++) {
		auto &p = inv.preceding_invoices[i];
		preceding.push_back(B::Struct(ListType::GetChildType(prec_t),
		                              {{"number", B::Str(p.number)},
		                               {"issue_date", b.Date(p.issue_date, Idx("preceding_invoices", i) + ".issue_date")},
		                               {"ksef_number", B::Str(p.ksef_number)}}));
	}

	auto &notes_t = B::Child(T, "notes");


	auto &del_t = B::Child(T, "delivery");
	auto delivery = B::Struct(del_t, {{"party", PartyValue(B::Child(del_t, "party"), inv.delivery.party)},
	                                  {"date", b.Date(inv.delivery.date, "delivery.date")}});

	auto &other_t = B::Child(T, "other_parties");
	vector<Value> others;
	for (size_t i = 0; i < inv.other_parties.size(); i++) {
		auto &o = inv.other_parties[i];
		auto &t = ListType::GetChildType(other_t);
		auto &kt = B::Child(t, "ksef");
		auto ksef = B::Struct(kt, {{"role_code", B::Str(o.ksef.role_code)},
		                           {"role_text", B::Str(o.ksef.role_text)},
		                           {"share", b.Dec(o.ksef.share, B::Child(kt, "share"), Idx("other_parties", i) + ".ksef.share")},
		                           {"customer_number", B::Str(o.ksef.customer_number)},
		                           {"buyer_id", B::Str(o.ksef.buyer_id)}});
		others.push_back(B::Struct(t, {{"role", B::Str(o.role)},
		                               {"party", PartyValue(B::Child(t, "party"), o.party)},
		                               {"ksef", std::move(ksef)}}));
	}

	auto &pay_t = B::Child(T, "payment");
	auto &acc_t = B::Child(pay_t, "accounts");
	vector<Value> accounts;
	for (auto &a : inv.payment.accounts) {
		accounts.push_back(B::Struct(ListType::GetChildType(acc_t),
		                             {{"iban", B::Str(a.iban)}, {"account_number", B::Str(a.account_number)}, {"bic", B::Str(a.bic)}, {"name", B::Str(a.name)}}));
	}
	auto payment = B::Struct(
	    pay_t, {{"means_code", B::Str(inv.payment.means_code)},
	            {"means_text", B::Str(inv.payment.means_text)},
	            {"reference", B::Str(inv.payment.reference)},
	            {"accounts", B::List(acc_t, std::move(accounts))},
	            {"card", B::Struct(B::Child(pay_t, "card"), {{"masked_number", B::Str(inv.payment.card_number)},
	                                                         {"holder", B::Str(inv.payment.card_holder)}})},
	            {"mandate", B::Struct(B::Child(pay_t, "mandate"),
	                                  {{"reference", B::Str(inv.payment.mandate_reference)},
	                                   {"creditor_id", B::Str(inv.payment.creditor_id)},
	                                   {"debtor_account", B::Str(inv.payment.debtor_account)}})},
	            {"terms", B::Str(inv.payment.terms)}});

	auto &vat_t = B::Child(T, "vat_breakdown");
	auto &vat_e = ListType::GetChildType(vat_t);
	vector<Value> vat;
	for (size_t i = 0; i < inv.vat_breakdown.size(); i++) {
		auto &v = inv.vat_breakdown[i];
		auto p = Idx("vat_breakdown", i);
		vat.push_back(B::Struct(vat_e, {{"category", B::Str(v.category)},
		                                {"rate", b.Dec(v.rate, B::Child(vat_e, "rate"), p + ".rate")},
		                                {"taxable", b.Dec(v.taxable, B::Child(vat_e, "taxable"), p + ".taxable")},
		                                {"tax", b.Dec(v.tax, B::Child(vat_e, "tax"), p + ".tax")},
		                                {"exemption_reason", B::Str(v.exemption_reason)},
		                                {"exemption_code", B::Str(v.exemption_code)}}));
	}

	auto &tot_t = B::Child(T, "totals");
	auto &tt = inv.totals;
	auto dec_total = [&](const std::string &s, const char *name) {
		return b.Dec(s, B::Child(tot_t, name), std::string("totals.") + name);
	};
	auto totals = B::Struct(tot_t, {{"line_net", dec_total(tt.line_net, "line_net")},
	                                {"allowances", dec_total(tt.allowances, "allowances")},
	                                {"charges", dec_total(tt.charges, "charges")},
	                                {"tax_exclusive", dec_total(tt.tax_exclusive, "tax_exclusive")},
	                                {"tax", dec_total(tt.tax, "tax")},
	                                {"tax_in_tax_currency", dec_total(tt.tax_in_tax_currency, "tax_in_tax_currency")},
	                                {"tax_inclusive", dec_total(tt.tax_inclusive, "tax_inclusive")},
	                                {"prepaid", dec_total(tt.prepaid, "prepaid")},
	                                {"rounding", dec_total(tt.rounding, "rounding")},
	                                {"payable", dec_total(tt.payable, "payable")}});

	auto &lines_t = B::Child(T, "lines");
	auto &line_t = ListType::GetChildType(lines_t);
	auto &price_t = B::Child(line_t, "price");
	auto &lvat_t = B::Child(line_t, "vat");
	auto &item_t = B::Child(line_t, "item");
	auto &attr_t = B::Child(item_t, "attributes");
	vector<Value> lines;
	for (size_t i = 0; i < inv.lines.size(); i++) {
		if (context && (i & 0xFF) == 0xFF && context->IsInterrupted()) {
			throw InterruptException();
		}
		auto &l = inv.lines[i];
		auto p = Idx("lines", i);
		auto &lk_t = B::Child(line_t, "ksef");
		auto lk_dec = [&](const std::string &v, const char *name) {
			return b.Dec(v, B::Child(lk_t, name), p + ".ksef." + name);
		};
		auto line_ksef = B::Struct(lk_t, {{"gtu", B::Str(l.ksef.gtu)},
		                                  {"procedure", B::Str(l.ksef.procedure)},
		                                  {"annex15", B::Bool(l.ksef.annex15)},
		                                  {"supply", B::Str(l.ksef.supply)},
		                                  {"oss", B::Bool(l.ksef.oss)},
		                                  {"excise_amount", lk_dec(l.ksef.excise_amount, "excise_amount")},
		                                  {"vat_amount", lk_dec(l.ksef.vat_amount, "vat_amount")},
		                                  {"gross_price", lk_dec(l.ksef.gross_price, "gross_price")},
		                                  {"gross_amount", lk_dec(l.ksef.gross_amount, "gross_amount")},
		                                  {"exchange_rate", lk_dec(l.ksef.exchange_rate, "exchange_rate")},
		                                  {"before_correction", B::Bool(l.ksef.before_correction)}});
		vector<Value> attrs;
		for (auto &a : l.item.attributes) {
			attrs.push_back(B::Struct(ListType::GetChildType(attr_t), {{"name", B::Str(a.name)}, {"value", B::Str(a.value)}}));
		}
		auto &class_t = B::Child(item_t, "classifications");
		vector<Value> classes;
		for (auto &c : l.item.classifications) {
			classes.push_back(B::Struct(ListType::GetChildType(class_t),
			                            {{"scheme", B::Str(c.scheme)}, {"version", B::Str(c.version)}, {"id", B::Str(c.id)}}));
		}
		lines.push_back(B::Struct(
		    line_t,
		    {{"id", B::Str(l.id)},
		     {"parent_line_id", B::Str(l.parent_line_id)},
		     {"notes", NoteList(B::Child(line_t, "notes"), l.notes)},
		     {"quantity", b.Dec(l.quantity, B::Child(line_t, "quantity"), p + ".quantity")},
		     {"unit", B::Str(l.unit)},
		     {"net_amount", b.Dec(l.net_amount, B::Child(line_t, "net_amount"), p + ".net_amount")},
		     {"purchase_order_reference", B::Str(l.purchase_order_reference)},
		     {"despatch_advice_reference", B::Str(l.despatch_advice_reference)},
		     {"purchase_order_line_reference", B::Str(l.purchase_order_line_reference)},
		     {"buyer_accounting_reference", B::Str(l.buyer_accounting_reference)},
		     {"invoiced_object", SchemeValue(B::Child(line_t, "invoiced_object"), l.invoiced_object)},
		     {"period_start", b.Date(l.period_start, p + ".period_start")},
		     {"period_end", b.Date(l.period_end, p + ".period_end")},
		     {"price", B::Struct(price_t, {{"net", b.Dec(l.price.net, B::Child(price_t, "net"), p + ".price.net")},
		                                   {"gross", b.Dec(l.price.gross, B::Child(price_t, "gross"), p + ".price.gross")},
		                                   {"discount", b.Dec(l.price.discount, B::Child(price_t, "discount"), p + ".price.discount")},
		                                   {"base_quantity", b.Dec(l.price.base_quantity, B::Child(price_t, "base_quantity"),
		                                                           p + ".price.base_quantity")},
		                                   {"base_unit", B::Str(l.price.base_unit)}})},
		     {"vat", B::Struct(lvat_t, {{"category", B::Str(l.vat.category)},
		                                {"rate", b.Dec(l.vat.rate, B::Child(lvat_t, "rate"), p + ".vat.rate")}})},
		     {"item", B::Struct(item_t, {{"name", B::Str(l.item.name)},
		                                 {"description", B::Str(l.item.description)},
		                                 {"seller_item_id", B::Str(l.item.seller_item_id)},
		                                 {"buyer_item_id", B::Str(l.item.buyer_item_id)},
		                                 {"standard_id", SchemeValue(B::Child(item_t, "standard_id"), l.item.standard_id)},
		                                 {"origin_country", B::Str(l.item.origin_country)},
		                                 {"classifications", B::List(class_t, std::move(classes))},
		                                 {"attributes", B::List(attr_t, std::move(attrs))}})},
		     {"allowances_charges", AllowanceCharges(b, B::Child(line_t, "allowances_charges"), l.allowances_charges,
		                                             p + ".allowances_charges")},
		     {"ksef", std::move(line_ksef)}}));
	}

	auto &att_t = B::Child(T, "attachments");
	vector<Value> attachments;
	for (auto &a : inv.attachments) {
		attachments.push_back(B::Struct(
		    ListType::GetChildType(att_t),
		    {{"id", B::Str(a.id)},
		     {"description", B::Str(a.description)},
		     {"mime", B::Str(a.mime)},
		     {"filename", B::Str(a.filename)},
		     {"uri", B::Str(a.uri)},
		     {"content", a.content.empty() ? Value(LogicalType::BLOB)
		                                   : Value::BLOB(const_data_ptr_cast(a.content.data()), a.content.size())}}));
	}

	auto result = B::Struct(
	    T, {{"envelope", std::move(envelope)},
	        {"specification_id", B::Str(inv.specification_id)},
	        {"business_process", B::Str(inv.business_process)},
	        {"type_code", B::Str(inv.type_code)},
	        {"number", B::Str(inv.number)},
	        {"issue_date", b.Date(inv.issue_date, "issue_date")},
	        {"due_date", b.Date(inv.due_date, "due_date")},
	        {"tax_point_date", b.Date(inv.tax_point_date, "tax_point_date")},
	        {"tax_point_code", B::Str(inv.tax_point_code)},
	        {"period_start", b.Date(inv.period_start, "period_start")},
	        {"period_end", b.Date(inv.period_end, "period_end")},
	        {"currency", B::Str(inv.currency)},
	        {"tax_currency", B::Str(inv.tax_currency)},
	        {"buyer_reference", B::Str(inv.buyer_reference)},
	        {"purchase_order_reference", B::Str(inv.purchase_order_reference)},
	        {"sales_order_reference", B::Str(inv.sales_order_reference)},
	        {"contract_reference", B::Str(inv.contract_reference)},
	        {"project_reference", B::Str(inv.project_reference)},
	        {"tender_reference", B::Str(inv.tender_reference)},
	        {"despatch_advice_reference", B::Str(inv.despatch_advice_reference)},
	        {"receiving_advice_reference", B::Str(inv.receiving_advice_reference)},
	        {"buyer_accounting_reference", B::Str(inv.buyer_accounting_reference)},
	        {"invoiced_object", SchemeValue(B::Child(T, "invoiced_object"), inv.invoiced_object)},
	        {"preceding_invoices", B::List(prec_t, std::move(preceding))},
	        {"notes", NoteList(notes_t, inv.notes)},
	        {"seller", PartyValue(B::Child(T, "seller"), inv.seller)},
	        {"buyer", PartyValue(B::Child(T, "buyer"), inv.buyer)},
	        {"payee", PartyValue(B::Child(T, "payee"), inv.payee)},
	        {"tax_representative", PartyValue(B::Child(T, "tax_representative"), inv.tax_representative)},
	        {"other_parties", B::List(other_t, std::move(others))},
	        {"delivery", std::move(delivery)},
	        {"payment", std::move(payment)},
	        {"allowances_charges", AllowanceCharges(b, B::Child(T, "allowances_charges"), inv.allowances_charges,
	                                                "allowances_charges")},
	        {"vat_breakdown", B::List(vat_t, std::move(vat))},
	        {"totals", std::move(totals)},
	        {"lines", B::List(lines_t, std::move(lines))},
	        {"attachments", B::List(att_t, std::move(attachments))},
	        {"ksef", KsefValue(b, B::Child(T, "ksef"), inv.ksef)}});
	MissingCoreFields(result, T, warnings);
	if (result.IsNull()) {
		// An invoice row always has its columns; an all-empty invoice is a struct of NULLs.
		vector<Value> nulls;
		for (auto &c : StructType::GetChildTypes(T)) {
			nulls.emplace_back(c.second);
		}
		return Value::STRUCT(T, std::move(nulls));
	}
	return result;
}

namespace {

//! One struct from its descriptor table (ADR 0008, decision 3); the type was generated from the same table, so the
//! children line up by index. Values are converted as for the invoice (map.value with the path).
Value FieldsValue(Builder &b, const edi::FieldTable &table, const void *p, const LogicalType &type,
                  const std::string &prefix, ClientContext *context) {
	auto &children = StructType::GetChildTypes(type);
	if (children.size() != table.fields.size()) {
		throw InternalException("erpl_edi: descriptor table and type differ at '%s'", prefix);
	}
	vector<Value> values;
	values.reserve(children.size());
	bool any = false;
	for (idx_t i = 0; i < children.size(); i++) {
		auto &f = table.fields[i];
		auto &t = children[i].second;
		auto path = prefix + f.name;
		Value v;
		switch (f.type) {
		case edi::FieldType::Text:
			v = Builder::Str(f.text(p));
			break;
		case edi::FieldType::Decimal:
			v = b.Dec(f.text(p), t, path);
			break;
		case edi::FieldType::Date:
			v = b.Date(f.text(p), path);
			break;
		case edi::FieldType::Timestamp:
			v = b.Timestamp(f.text(p), path);
			break;
		case edi::FieldType::Integer:
			v = b.Int(f.text(p), path);
			break;
		case edi::FieldType::Boolean: {
			auto s = f.text(p);
			v = s.empty() ? Value(LogicalType::BOOLEAN) : Value::BOOLEAN(s == "true");
			break;
		}
		case edi::FieldType::TextList:
			v = Builder::Strings(f.texts(p));
			break;
		case edi::FieldType::Struct:
			v = FieldsValue(b, *f.table, f.child(p), t, path + ".", context);
			break;
		case edi::FieldType::StructList: {
			auto n = f.size(p);
			vector<Value> items;
			items.reserve(n);
			for (size_t k = 0; k < n; k++) {
				if (context && (k & 0xFF) == 0xFF && context->IsInterrupted()) {
					throw InterruptException();
				}
				auto item = FieldsValue(b, *f.table, f.at(p, k), ListType::GetChildType(t), Idx(path, k) + ".", context);
				items.push_back(std::move(item));
			}
			v = Builder::List(t, std::move(items));
			break;
		}
		}
		any |= !v.IsNull();
		values.push_back(std::move(v));
	}
	return any ? Value::STRUCT(type, std::move(values)) : Value(type);
}

} // namespace

Value FieldsToValue(const edi::FieldTable &table, const void *object, const LogicalType &type,
                    std::vector<edi::Diagnostic> &warnings, ClientContext *context) {
	Builder b(warnings);
	auto result = FieldsValue(b, table, object, type, "", context);
	if (result.IsNull()) { // a row always has its columns
		vector<Value> nulls;
		for (auto &c : StructType::GetChildTypes(type)) {
			nulls.emplace_back(c.second);
		}
		return Value::STRUCT(type, std::move(nulls));
	}
	return result;
}

} // namespace duckdb
