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
	std::string legal_info; // BT-33 (seller): legal form, register court, share capital, ...
	SchemeId electronic_address;
	Address address;
	Contact contact;
	bool empty() const {
		return name.empty() && trading_name.empty() && ids.empty() && legal_id.id.empty() && vat_id.empty() &&
		       tax_number.empty() && legal_info.empty() && electronic_address.id.empty() && address.lines.empty() && address.city.empty() &&
		       address.postcode.empty() && address.subdivision.empty() && address.country.empty() &&
		       contact.name.empty() && contact.phone.empty() && contact.email.empty();
	}
};

struct AllowanceCharge {
	bool is_charge = false;
	//! The LLM answer or the SQL row did not say (is_charge NULL); the totals relation (2) is then not checked. The readers
	//! of XML and EDI never set it.
	bool is_charge_unknown = false;
	std::string amount, base_amount, percent, reason, reason_code, vat_category, vat_rate;
};

struct PrecedingInvoice {
	std::string number, issue_date;
	std::string ksef_number; // KSeF FA(3) NrKSeFFaKorygowanej (ADR 0009 decision 1)
};

struct Note {
	std::string subject_code, text;
};

struct PaymentAccount {
	std::string iban, account_number, bic, name; // BT-84: an IBAN, or any other account number
};

struct Payment {
	std::string means_code, means_text, reference; // reference = BT-83 remittance information
	std::vector<PaymentAccount> accounts;
	std::string card_number, card_holder;
	std::string mandate_reference, creditor_id, debtor_account;
	std::string terms;
};

//! KSeF Podmiot3 data without an EN 16931 term (ADR 0009 decision 9).
struct KsefPartyRole {
	std::string role_code; // Rola 1..11, empty for RolaInna
	std::string role_text; // OpisRoli
	std::string share;     // Udzial, percent
	std::string customer_number, buyer_id; // NrKlienta, IDNabywcy
	bool empty() const {
		return role_code.empty() && role_text.empty() && share.empty() && customer_number.empty() && buyer_id.empty();
	}
};

//! A party in a role EN 16931 does not have (EXTENDED, EDIFACT NAD, KSeF Podmiot3). role is a UNTDID 3035 code.
struct OtherParty {
	std::string role;
	Party party;
	KsefPartyRole ksef;
};

struct Delivery {
	Party party;
	std::string date;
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

struct Classification {
	std::string scheme, version, id;
};

struct Item {
	std::string name, description, seller_item_id, buyer_item_id;
	SchemeId standard_id;
	std::string origin_country;
	std::vector<Classification> classifications;
	std::vector<ItemAttribute> attributes;
};

struct Price {
	std::string net, gross, discount, base_quantity, base_unit; // net = gross - discount
};

struct LineVat {
	std::string category, rate;
};

//! KSeF FA(3) line data without an EN 16931 term (ADR 0009 decision 9). Flags are "true", "false" or "" (absent).
struct KsefLine {
	std::string gtu, procedure, annex15, supply, oss, excise_amount, vat_amount, gross_price, gross_amount, exchange_rate,
	    before_correction;
	bool empty() const {
		return gtu.empty() && procedure.empty() && annex15.empty() && supply.empty() && oss.empty() &&
		       excise_amount.empty() && vat_amount.empty() && gross_price.empty() && gross_amount.empty() &&
		       exchange_rate.empty() && before_correction.empty();
	}
};

struct InvoiceLine {
	std::string id, quantity, unit, net_amount, purchase_order_line_reference, purchase_order_reference,
	    despatch_advice_reference, buyer_accounting_reference, period_start,
	    period_end;
	std::vector<Note> notes;
	SchemeId invoiced_object; // BT-128
	Price price;
	LineVat vat;
	Item item;
	std::vector<AllowanceCharge> allowances_charges;
	std::string parent_line_id; // ZUGFeRD 2.4+ sub-lines (BT-X-304)
	KsefLine ksef;
};

struct Attachment {
	std::string id, description, mime, filename, uri;
	std::string content; // binary
};

//! Who sent the file and how (EDIFACT UNB, X12 ISA). XML invoices have none.
struct Envelope {
	SchemeId sender, receiver;
	std::string control_reference, prepared_at;
	bool test = false;
};

//! KSeF FA(3) data without an EN 16931 term (ADR 0009 decision 9): the `ksef` column, empty (NULL) for other formats.
//! Flags are "true", "false" or "" (absent); amounts, rates and dates as in the rest of the model.
struct KsefAnnotations {
	std::string cash_accounting, self_billing, reverse_charge, split_payment, triangular, new_transport;
	std::string margin_scheme; // travel, second_hand, art, antiques; "" for none
	std::string exemption_basis_act, exemption_basis_directive, exemption_basis_other; // P_19A, P_19B, P_19C
};

struct KsefVatAmount { // a bucket: ksef.remaining, ksef.advance.vat
	std::string category, rate, taxable, tax;
};

struct KsefVatPln { // P_14_xW
	std::string category, rate, tax;
};

struct KsefDocumentRef {
	std::string number, ksef_number;
};

struct KsefPartialAdvance { // ZaliczkaCzesciowa
	std::string date, amount, exchange_rate;
};

struct KsefPartialPayment { // ZaplataCzesciowa
	std::string amount, date, means;
};

struct KsefAmountReason {
	std::string amount, reason;
};

struct KsefInvoice {
	std::string kind; // RodzajFaktury as written: VAT, KOR, ZAL, ROZ, UPR, KOR_ZAL, KOR_ROZ
	std::string generated_at; // DataWytworzeniaFa in UTC, "YYYY-MM-DD HH:MM:SS[.ffffff]"
	std::string system_info, issue_place;
	KsefAnnotations annotations;
	std::string buyer_jst, buyer_vat_group, buyer_customer_number, buyer_id, seller_status, seller_eori, buyer_eori;
	struct {
		std::string reason, type, period;
	} correction;
	struct {
		std::vector<KsefDocumentRef> invoices;
		std::vector<KsefPartialAdvance> partial;
		std::vector<KsefVatAmount> vat;
	} advance;
	std::vector<KsefVatAmount> remaining;
	struct {
		std::string paid, paid_date;
		std::vector<KsefPartialPayment> partial;
		std::string link, ipksef;
		std::vector<PaymentAccount> factor_accounts;
		std::string discount_terms, discount_amount;
	} payment;
	struct {
		std::vector<KsefAmountReason> charges, deductions;
	} settlement;
	std::string exchange_rate;
	std::vector<KsefVatPln> vat_pln;
	std::string fiscal_receipt, related_parties, excise_refund;
};

struct Invoice {
	Envelope envelope;
	std::string type_code, number, issue_date, due_date, currency, tax_currency, buyer_reference;
	// BT-24 and BT-23: which rules the document says it follows
	std::string specification_id, business_process;
	std::string tax_point_date;
	std::string period_start, period_end; // BT-73, BT-74
	std::string tax_point_code; // BT-8 as UNTDID 2005 (3, 35, 432), also from CII, which writes UNTDID 2475
	std::string purchase_order_reference, sales_order_reference, contract_reference, project_reference, tender_reference,
	    despatch_advice_reference, receiving_advice_reference, buyer_accounting_reference;
	SchemeId invoiced_object; // BT-18
	std::vector<PrecedingInvoice> preceding_invoices;
	std::vector<Note> notes;
	Party seller, buyer, payee, tax_representative;
	std::vector<OtherParty> other_parties;
	Delivery delivery;
	Payment payment;
	std::vector<AllowanceCharge> allowances_charges;
	std::vector<VatBreakdown> vat_breakdown;
	Totals totals;
	std::vector<InvoiceLine> lines;
	std::vector<Attachment> attachments;
	KsefInvoice ksef; // KSeF FA(3) only
};

} // namespace edi
