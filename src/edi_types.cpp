#include "edi_types.hpp"
#include "erpl_edi_functions.hpp"


namespace duckdb {

// One function per shared type (ADR 0008, decision 5): the E2 classes reuse them with the same SQL text; their
// descriptor tables (src/edi/edi_fields.cpp) must give the same types (test/sql/read_despatch_advice.test).

string EdiSchemeIdTypeSql() {
	return "STRUCT(scheme VARCHAR, id VARCHAR)";
}

string EdiAddressTypeSql() {
	return "STRUCT(lines VARCHAR[], city VARCHAR, postcode VARCHAR, subdivision VARCHAR, country VARCHAR)";
}

string EdiContactTypeSql() {
	return "STRUCT(name VARCHAR, phone VARCHAR, email VARCHAR)";
}

string EdiPartyTypeSql() {
	auto scheme = EdiSchemeIdTypeSql();
	return "STRUCT(name VARCHAR, trading_name VARCHAR, ids " + scheme + "[], "
	       "legal_id " + scheme + ", vat_id VARCHAR, tax_number VARCHAR, legal_info VARCHAR, "
	       "electronic_address " + scheme + ", "
	       "address " + EdiAddressTypeSql() + ", "
	       "contact " + EdiContactTypeSql() + ")";
}

string EdiNoteTypeSql() {
	return "STRUCT(subject_code VARCHAR, text VARCHAR)";
}

string EdiOtherPartyTypeSql() {
	return "STRUCT(role VARCHAR, party " + EdiPartyTypeSql() + ")";
}

string EdiAllowanceChargeTypeSql() {
	return "STRUCT(is_charge BOOLEAN, amount DECIMAL(19,4), base_amount DECIMAL(19,4), percent DECIMAL(18,6), "
	       "reason VARCHAR, reason_code VARCHAR, vat_category VARCHAR, vat_rate DECIMAL(7,4))";
}

string EdiItemTypeSql() {
	return "STRUCT(name VARCHAR, description VARCHAR, seller_item_id VARCHAR, buyer_item_id VARCHAR, "
	       "standard_id " + EdiSchemeIdTypeSql() + ", origin_country VARCHAR, "
	       "classifications STRUCT(scheme VARCHAR, version VARCHAR, id VARCHAR)[], attributes STRUCT(name VARCHAR, value VARCHAR)[])";
}

string EdiPriceTypeSql() {
	return "STRUCT(net DECIMAL(28,10), gross DECIMAL(28,10), discount DECIMAL(28,10), base_quantity DECIMAL(19,6), base_unit VARCHAR)";
}

string EdiTotalsTypeSql() {
	return "STRUCT(line_net DECIMAL(19,4), allowances DECIMAL(19,4), charges DECIMAL(19,4), "
	       "tax_exclusive DECIMAL(19,4), tax DECIMAL(19,4), tax_in_tax_currency DECIMAL(19,4), "
	       "tax_inclusive DECIMAL(19,4), prepaid DECIMAL(19,4), rounding DECIMAL(19,4), payable DECIMAL(19,4))";
}

string EdiEnvelopeTypeSql() {
	auto scheme = EdiSchemeIdTypeSql();
	return "STRUCT(sender " + scheme + ", receiver " + scheme + ", "
	       "control_reference VARCHAR, prepared_at TIMESTAMP, test BOOLEAN)";
}

//! The ksef column (ADR 0009 decision 9): KSeF FA(3) data without an EN 16931 term; NULL for other formats.
string EdiKsefTypeSql() {
	const string bucket = "STRUCT(category VARCHAR, rate DECIMAL(7,4), taxable DECIMAL(19,4), tax DECIMAL(19,4))[]";
	const string amount_reason = "STRUCT(amount DECIMAL(19,4), reason VARCHAR)[]";
	return "STRUCT(kind VARCHAR, generated_at TIMESTAMP, system_info VARCHAR, issue_place VARCHAR, "
	       "annotations STRUCT(cash_accounting BOOLEAN, self_billing BOOLEAN, reverse_charge BOOLEAN, split_payment BOOLEAN, "
	       "triangular BOOLEAN, new_transport BOOLEAN, margin_scheme VARCHAR, exemption_basis_act VARCHAR, "
	       "exemption_basis_directive VARCHAR, exemption_basis_other VARCHAR), "
	       "buyer_jst BOOLEAN, buyer_vat_group BOOLEAN, buyer_customer_number VARCHAR, buyer_id VARCHAR, seller_status VARCHAR, "
	       "seller_eori VARCHAR, buyer_eori VARCHAR, "
	       "correction STRUCT(reason VARCHAR, type VARCHAR, period VARCHAR), "
	       "advance STRUCT(invoices STRUCT(number VARCHAR, ksef_number VARCHAR)[], "
	       "partial STRUCT(date DATE, amount DECIMAL(19,4), exchange_rate DECIMAL(19,6))[], vat " + bucket + "), "
	       "remaining " + bucket + ", "
	       "payment STRUCT(paid BOOLEAN, paid_date DATE, partial STRUCT(amount DECIMAL(19,4), date DATE, means VARCHAR)[], "
	       "link VARCHAR, ipksef VARCHAR, factor_accounts STRUCT(iban VARCHAR, account_number VARCHAR, bic VARCHAR, name VARCHAR)[], "
	       "discount_terms VARCHAR, discount_amount VARCHAR), "
	       "settlement STRUCT(charges " + amount_reason + ", deductions " + amount_reason + "), "
	       "exchange_rate DECIMAL(19,6), vat_pln STRUCT(category VARCHAR, rate DECIMAL(7,4), tax DECIMAL(19,4))[], "
	       "fiscal_receipt BOOLEAN, related_parties BOOLEAN, excise_refund BOOLEAN)";
}

//! An invoice's other party: the shared one (role, party) plus its KSeF Podmiot3 data (ADR 0009 decision 9).
//! Only the invoice has it; the E2 classes keep EdiOtherPartyTypeSql().
string EdiInvoiceOtherPartyTypeSql() {
	return "STRUCT(role VARCHAR, party " + EdiPartyTypeSql() + ", "
	       "ksef STRUCT(role_code VARCHAR, role_text VARCHAR, share DECIMAL(9,6), customer_number VARCHAR, buyer_id VARCHAR))";
}

//! The ksef field of an invoice line (ADR 0009 decision 9); NULL for other formats.
string EdiKsefLineTypeSql() {
	return "STRUCT(gtu VARCHAR, procedure VARCHAR, annex15 BOOLEAN, supply VARCHAR, oss BOOLEAN, excise_amount DECIMAL(19,4), "
	       "vat_amount DECIMAL(19,4), gross_price DECIMAL(28,10), gross_amount DECIMAL(19,4), exchange_rate DECIMAL(19,6), "
	       "before_correction BOOLEAN)";
}

string EdiInvoiceTypeSql() {
	auto party = EdiPartyTypeSql();
	auto ac = EdiAllowanceChargeTypeSql();
	auto scheme = EdiSchemeIdTypeSql();
	auto notes = EdiNoteTypeSql();
	return "STRUCT("
	       "specification_id VARCHAR, business_process VARCHAR, "
	       "type_code VARCHAR, number VARCHAR, issue_date DATE, due_date DATE, tax_point_date DATE, tax_point_code VARCHAR, "
	       "period_start DATE, period_end DATE, "
	       "currency VARCHAR, tax_currency VARCHAR, "
	       "buyer_reference VARCHAR, purchase_order_reference VARCHAR, sales_order_reference VARCHAR, contract_reference VARCHAR, "
	       "project_reference VARCHAR, tender_reference VARCHAR, despatch_advice_reference VARCHAR, "
	       "receiving_advice_reference VARCHAR, buyer_accounting_reference VARCHAR, invoiced_object " + scheme + ", "
	       "preceding_invoices STRUCT(number VARCHAR, issue_date DATE, ksef_number VARCHAR)[], "
	       "notes " + notes + "[], "
	       "seller " + party + ", buyer " + party + ", payee " + party + ", tax_representative " + party + ", " +
	       "other_parties " + EdiInvoiceOtherPartyTypeSql() + "[], " +
	       "delivery STRUCT(party " + party + ", date DATE), " +
	       "payment STRUCT(means_code VARCHAR, means_text VARCHAR, reference VARCHAR, "
	       "accounts STRUCT(iban VARCHAR, account_number VARCHAR, bic VARCHAR, name VARCHAR)[], "
	       "card STRUCT(masked_number VARCHAR, holder VARCHAR), "
	       "mandate STRUCT(reference VARCHAR, creditor_id VARCHAR, debtor_account VARCHAR), terms VARCHAR), "
	       "allowances_charges " + ac + "[], " +
	       "vat_breakdown STRUCT(category VARCHAR, rate DECIMAL(7,4), taxable DECIMAL(19,4), tax DECIMAL(19,4), "
	       "exemption_reason VARCHAR, exemption_code VARCHAR)[], "
	       "totals " + EdiTotalsTypeSql() + ", "
	       "lines STRUCT(id VARCHAR, parent_line_id VARCHAR, notes " + notes + "[], quantity DECIMAL(19,6), unit VARCHAR, "
	       "net_amount DECIMAL(19,4), purchase_order_reference VARCHAR, purchase_order_line_reference VARCHAR, "
	       "despatch_advice_reference VARCHAR, buyer_accounting_reference VARCHAR, "
	       "invoiced_object " + scheme + ", period_start DATE, period_end DATE, "
	       "price " + EdiPriceTypeSql() + ", "
	       "vat STRUCT(category VARCHAR, rate DECIMAL(7,4)), "
	       "item " + EdiItemTypeSql() + ", "
	       "allowances_charges " + ac + "[], " +
	       "ksef " + EdiKsefLineTypeSql() + ")[], " +
	       "attachments STRUCT(id VARCHAR, description VARCHAR, mime VARCHAR, filename VARCHAR, uri VARCHAR, "
	       "content BLOB)[], "
	       "envelope " + EdiEnvelopeTypeSql() + ", "
	       "ksef " + EdiKsefTypeSql() + ")";
}

namespace {

//! Parser for the small type grammar above: STRUCT(name T, ...), T[], DECIMAL(p,s) and plain
//! scalar names. (DBConfig::ParseLogicalType in 2.0.1 does not take DECIMAL(p,s).)
class TypeParser {
public:
	explicit TypeParser(const string &s) : s_(s) {
	}
	LogicalType Parse() {
		auto t = Type();
		Ws();
		if (pos_ != s_.size()) {
			Fail("trailing input");
		}
		return t;
	}

private:
	LogicalType Type() {
		auto word = StringUtil::Upper(Word());
		LogicalType t;
		if (word == "STRUCT") {
			Expect('(');
			child_list_t<LogicalType> children;
			do {
				auto name = Word();
				children.emplace_back(name, Type());
			} while (Accept(','));
			Expect(')');
			t = LogicalType::STRUCT(std::move(children));
		} else if (word == "DECIMAL") {
			Expect('(');
			auto width = std::stoi(Word());
			Expect(',');
			auto scale = std::stoi(Word());
			Expect(')');
			t = LogicalType::DECIMAL(width, scale);
		} else if (word == "VARCHAR") {
			t = LogicalType::VARCHAR;
		} else if (word == "DATE") {
			t = LogicalType::DATE;
		} else if (word == "TIMESTAMP") {
			t = LogicalType::TIMESTAMP;
		} else if (word == "BOOLEAN") {
			t = LogicalType::BOOLEAN;
		} else if (word == "BLOB") {
			t = LogicalType::BLOB;
		} else if (word == "BIGINT") {
			t = LogicalType::BIGINT;
		} else {
			Fail("unknown type " + word);
		}
		while (Accept('[')) {
			Expect(']');
			t = LogicalType::LIST(t);
		}
		return t;
	}
	void Ws() {
		while (pos_ < s_.size() && StringUtil::CharacterIsSpace(s_[pos_])) {
			pos_++;
		}
	}
	string Word() {
		Ws();
		auto start = pos_;
		while (pos_ < s_.size() && (StringUtil::CharacterIsAlphaNumeric(s_[pos_]) || s_[pos_] == '_')) {
			pos_++;
		}
		if (start == pos_) {
			Fail("expected a word");
		}
		return s_.substr(start, pos_ - start);
	}
	bool Accept(char c) {
		Ws();
		if (pos_ < s_.size() && s_[pos_] == c) {
			pos_++;
			return true;
		}
		return false;
	}
	void Expect(char c) {
		if (!Accept(c)) {
			Fail(string("expected '") + c + "'");
		}
	}
	[[noreturn]] void Fail(const string &msg) {
		throw InternalException("erpl_edi type definition: %s at %llu", msg, (unsigned long long)pos_);
	}
	const string &s_;
	size_t pos_ = 0;
};

} // namespace

string JsonTransformStructure(const LogicalType &type) {
	switch (type.id()) {
	case LogicalTypeId::STRUCT: {
		string out = "{";
		auto &children = StructType::GetChildTypes(type);
		for (idx_t i = 0; i < children.size(); i++) {
			out += (i ? "," : "") + string("\"") + children[i].first + "\":" + JsonTransformStructure(children[i].second);
		}
		return out + "}";
	}
	case LogicalTypeId::LIST:
		return "[" + JsonTransformStructure(ListType::GetChildType(type)) + "]";
	default:
		return "\"" + type.ToString() + "\"";
	}
}

LogicalType ParseEdiType(const string &sql) {
	return TypeParser(sql).Parse();
}

void RegisterEdiTypes(ExtensionLoader &loader) {
	loader.RegisterType("edi_party", ParseEdiType(EdiPartyTypeSql()));
	loader.RegisterType("edi_allowance_charge", ParseEdiType(EdiAllowanceChargeTypeSql()));
	loader.RegisterType("edi_invoice", ParseEdiType(EdiInvoiceTypeSql()));
}

} // namespace duckdb
