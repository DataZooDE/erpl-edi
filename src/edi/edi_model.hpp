#pragma once

// Canonical invoice model (EN 16931 business terms; HLD §3.1). One C++ struct per
// SQL STRUCT. Optional scalars use an empty string for "absent" (they map to SQL
// NULL). Amounts, quantities and rates are kept as exact decimal *strings*
// ("1234.50", "-3", "19") so nothing is rounded; dates as "YYYY-MM-DD". The DuckDB
// layer converts them to DECIMAL/DATE and names the field when a value does not fit.

#include <string>
#include <vector>

namespace edi {

struct SchemeId {
	std::string scheme;
	std::string id;
};

struct Address {
	std::vector<std::string> lines;
	std::string city, postcode, subdivision, country;
};

struct Contact {
	std::string name, phone, email;
};

struct Party {
	std::string name, trading_name;
	std::vector<SchemeId> ids;
	SchemeId legal_id;
	std::string vat_id, tax_number;
	SchemeId electronic_address;
	Address address;
	Contact contact;
	bool empty() const {
		return name.empty() && trading_name.empty() && ids.empty() && legal_id.id.empty() && vat_id.empty() &&
		       tax_number.empty() && electronic_address.id.empty() && address.lines.empty() && address.city.empty() &&
		       address.postcode.empty() && address.subdivision.empty() && address.country.empty() &&
		       contact.name.empty() && contact.phone.empty() && contact.email.empty();
	}
};

struct AllowanceCharge {
	bool is_charge = false;
	std::string amount, base_amount, percent, reason, reason_code, vat_category, vat_rate;
};

struct PrecedingInvoice {
	std::string number, issue_date;
};

struct Note {
	std::string subject, text;
};

struct PaymentAccount {
	std::string iban, bic, name;
};

struct Payment {
	std::string means_code, remittance;
	std::vector<PaymentAccount> accounts;
	std::string card_pan_last4, card_holder;
	std::string mandate_reference, creditor_id, debtor_iban;
	std::string terms;
};

struct Delivery {
	Party party;
	std::string date, period_start, period_end;
};

struct VatBreakdown {
	std::string category, rate, taxable, tax, exemption_reason, exemption_code;
};

struct Totals {
	std::string line_net, allowances, charges, tax_exclusive, tax, tax_in_tax_currency, tax_inclusive, prepaid,
	    rounding, payable;
};

struct ItemAttribute {
	std::string name, value;
};

struct Item {
	std::string name, description, seller_id, buyer_id;
	SchemeId standard_id;
	std::string origin_country;
	std::vector<SchemeId> classifications;
	std::vector<ItemAttribute> attributes;
};

struct Price {
	std::string net, gross, base_quantity, base_unit;
};

struct LineVat {
	std::string category, rate;
};

struct InvoiceLine {
	std::string id, note, quantity, unit, net_amount, order_line_reference, period_start, period_end;
	Price price;
	LineVat vat;
	Item item;
	std::vector<AllowanceCharge> allowances_charges;
	std::vector<std::string> sub_lines;
	std::string parent_line_id; // ZUGFeRD 2.4+ sub-lines (BT-X-304)
};

struct Attachment {
	std::string id, description, mime, filename, uri;
	std::string content; // binary
};

struct Meta {
	std::string sender, receiver, control_ref, prepared_at;
	bool test = false;
};

struct Invoice {
	Meta meta;
	std::string type_code, number, issue_date, due_date, currency, tax_currency, buyer_reference;
	std::string order_reference, contract_reference, project_reference;
	std::vector<PrecedingInvoice> preceding_invoices;
	std::vector<Note> notes;
	Party seller, buyer, payee, tax_representative;
	Delivery delivery;
	Payment payment;
	std::vector<AllowanceCharge> allowances_charges;
	std::vector<VatBreakdown> vat_breakdown;
	Totals totals;
	std::vector<InvoiceLine> lines;
	std::vector<Attachment> attachments;
};

} // namespace edi
