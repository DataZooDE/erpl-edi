// UBL 2.1 writer (ADR 0005): the exact inverse of edi_map_ubl.cpp. Every field the mapper fills from an element is written
// to that element, in the order of the UBL XSDs. Nothing is computed, defaulted or checked; a mandatory element whose
// value is empty is left out (edi_complete checks before, write.schema after). A filled value the document cannot
// hold is reported in `dropped` as its model path.

#include "edi_write.hpp"

#include <cstdint>

namespace edi {
namespace {

using Attrs = std::vector<std::pair<std::string, std::string>>;

std::string Base64(const std::string &in) {
	static const char *tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out;
	out.reserve((in.size() + 2) / 3 * 4);
	size_t i = 0;
	for (; i + 2 < in.size(); i += 3) {
		uint32_t v = (uint32_t(uint8_t(in[i])) << 16) | (uint32_t(uint8_t(in[i + 1])) << 8) | uint8_t(in[i + 2]);
		out += tbl[v >> 18];
		out += tbl[(v >> 12) & 63];
		out += tbl[(v >> 6) & 63];
		out += tbl[v & 63];
	}
	if (i + 1 == in.size()) {
		uint32_t v = uint32_t(uint8_t(in[i])) << 16;
		out += tbl[v >> 18];
		out += tbl[(v >> 12) & 63];
		out += "==";
	} else if (i + 2 == in.size()) {
		uint32_t v = (uint32_t(uint8_t(in[i])) << 16) | (uint32_t(uint8_t(in[i + 1])) << 8);
		out += tbl[v >> 18];
		out += tbl[(v >> 12) & 63];
		out += tbl[(v >> 6) & 63];
		out += '=';
	}
	return out;
}

bool AddressEmpty(const Address &a) {
	for (auto &l : a.lines) {
		if (!l.empty()) {
			return false;
		}
	}
	return a.city.empty() && a.postcode.empty() && a.subdivision.empty() && a.country.empty();
}

bool AnyOf(std::initializer_list<const std::string *> l) {
	for (auto *s : l) {
		if (!s->empty()) {
			return true;
		}
	}
	return false;
}

class UblWriter {
public:
	UblWriter(const Invoice &inv, bool extension)
	    : inv_(inv), ext_(extension), credit_(IsCreditNoteType(inv.type_code)), cur_(inv.currency) {
	}

	Written Run() {
		Root();
		Written w;
		w.payload = x_.Finish();
		w.dropped = std::move(dropped_);
		return w;
	}

private:
	const Invoice &inv_;
	bool ext_, credit_;
	std::string cur_;
	XmlOut x_;
	std::vector<std::string> dropped_;

	// ---- small helpers -------------------------------------------------------------------------------------------
	void Drop(const std::string &path) {
		dropped_.push_back(path);
	}
	void Cbc(const char *name, const std::string &v, const Attrs &a = {}) {
		x_.Leaf(std::string("cbc:") + name, v, a);
	}
	void Amt(const char *name, const std::string &v) {
		x_.Leaf(std::string("cbc:") + name, v, {{"currencyID", cur_}});
	}
	void Open(const char *name) {
		x_.Open(std::string("cac:") + name);
	}
	void Close() {
		x_.Close();
	}
	//! cac:<name>/cbc:ID with the text, when the text is not empty
	void IdRef(const char *name, const std::string &v) {
		if (v.empty()) {
			return;
		}
		Open(name);
		Cbc("ID", v);
		Close();
	}
	void VatCategory(const char *element, const std::string &id, const std::string &rate, const std::string &exempt_code = "",
	                 const std::string &exempt_reason = "") {
		Open(element);
		Cbc("ID", id);
		Cbc("Percent", rate);
		Cbc("TaxExemptionReasonCode", exempt_code);
		Cbc("TaxExemptionReason", exempt_reason);
		Open("TaxScheme");
		Cbc("ID", "VAT");
		Close();
		Close();
	}

	// ---- document --------------------------------------------------------------------------------------------------
	void Root() {
		x_.Open(credit_ ? "CreditNote" : "Invoice",
		        {{"xmlns", credit_ ? "urn:oasis:names:specification:ubl:schema:xsd:CreditNote-2"
		                           : "urn:oasis:names:specification:ubl:schema:xsd:Invoice-2"},
		         {"xmlns:cac", "urn:oasis:names:specification:ubl:schema:xsd:CommonAggregateComponents-2"},
		         {"xmlns:cbc", "urn:oasis:names:specification:ubl:schema:xsd:CommonBasicComponents-2"}});
		auto &e = inv_.envelope;
		if (AnyOf({&e.sender.id, &e.sender.scheme, &e.receiver.id, &e.receiver.scheme, &e.control_reference, &e.prepared_at}) || e.test) {
			Drop("envelope");
		}
		Header();
		Parties();
		DeliveryOf();
		PaymentOf();
		for (auto &ac : inv_.allowances_charges) {
			AllowanceChargeOf(ac);
		}
		TaxAndTotals();
		Lines();
		x_.Close();
	}

	void Header() {
		Cbc("CustomizationID", inv_.specification_id);
		Cbc("ProfileID", inv_.business_process);
		Cbc("ID", inv_.number);
		Cbc("IssueDate", inv_.issue_date);
		if (credit_) {
			Cbc("TaxPointDate", inv_.tax_point_date);
			Cbc("CreditNoteTypeCode", inv_.type_code);
		} else {
			Cbc("DueDate", inv_.due_date);
			Cbc("InvoiceTypeCode", inv_.type_code);
		}
		for (size_t i = 0; i < inv_.notes.size(); i++) {
			Cbc("Note", NoteText(inv_.notes[i], "notes[" + std::to_string(i + 1) + "]", true));
		}
		if (!credit_) {
			Cbc("TaxPointDate", inv_.tax_point_date);
		}
		Cbc("DocumentCurrencyCode", inv_.currency);
		Cbc("TaxCurrencyCode", inv_.tax_currency);
		Cbc("AccountingCost", inv_.buyer_accounting_reference);
		Cbc("BuyerReference", inv_.buyer_reference);
		if (AnyOf({&inv_.period_start, &inv_.period_end, &inv_.tax_point_code})) {
			Open("InvoicePeriod");
			Cbc("StartDate", inv_.period_start);
			Cbc("EndDate", inv_.period_end);
			Cbc("DescriptionCode", inv_.tax_point_code);
			Close();
		}
		if (!inv_.purchase_order_reference.empty()) { // cac:OrderReference needs its ID (BT-13)
			Open("OrderReference");
			Cbc("ID", inv_.purchase_order_reference);
			Cbc("SalesOrderID", inv_.sales_order_reference);
			Close();
		} else if (!inv_.sales_order_reference.empty()) {
			Drop("sales_order_reference");
		}
		for (auto &p : inv_.preceding_invoices) {
			if (p.number.empty() && p.issue_date.empty()) {
				continue;
			}
			Open("BillingReference");
			Open("InvoiceDocumentReference");
			Cbc("ID", p.number);
			Cbc("IssueDate", p.issue_date);
			Close();
			Close();
		}
		IdRef("DespatchDocumentReference", inv_.despatch_advice_reference);
		IdRef("ReceiptDocumentReference", inv_.receiving_advice_reference);
		if (!credit_) {
			IdRef("OriginatorDocumentReference", inv_.tender_reference);
		}
		IdRef("ContractDocumentReference", inv_.contract_reference);
		AdditionalDocuments();
		if (credit_) {
			IdRef("OriginatorDocumentReference", inv_.tender_reference);
		} else {
			IdRef("ProjectReference", inv_.project_reference);
		}
	}

	//! "#CODE#text" for a note with a subject code (EN 16931 UBL binding); a code the reader would not recognise is
	//! reported and the text written alone.
	std::string NoteText(const Note &n, const std::string &path, bool allow_code) {
		if (n.subject_code.empty()) {
			return n.text;
		}
		bool ok = allow_code && n.subject_code.size() <= 10;
		for (char c : n.subject_code) {
			ok = ok && c != '#' && c != ' ' && c != '\t' && c != '\r' && c != '\n';
		}
		if (!ok) {
			Drop(path + ".subject_code");
			return n.text;
		}
		return "#" + n.subject_code + "#" + n.text;
	}

	void AdditionalDocuments() {
		if (credit_ && !inv_.project_reference.empty()) { // BT-11: a credit note has no cac:ProjectReference
			Open("AdditionalDocumentReference");
			Cbc("ID", inv_.project_reference);
			Cbc("DocumentTypeCode", "50");
			Close();
		}
		if (!inv_.invoiced_object.id.empty()) {
			Open("AdditionalDocumentReference");
			Cbc("ID", inv_.invoiced_object.id, {{"schemeID", inv_.invoiced_object.scheme}});
			Cbc("DocumentTypeCode", "130");
			Close();
		}
		for (auto &a : inv_.attachments) {
			if (!AnyOf({&a.id, &a.description, &a.mime, &a.filename, &a.uri, &a.content})) {
				continue;
			}
			Open("AdditionalDocumentReference");
			Cbc("ID", a.id);
			Cbc("DocumentDescription", a.description);
			bool embedded = !a.content.empty() || !a.mime.empty() || !a.filename.empty();
			if (embedded || !a.uri.empty()) {
				Open("Attachment");
				if (embedded) {
					Attrs at {{"mimeCode", a.mime}, {"filename", a.filename}};
					if (a.content.empty()) {
						x_.Open("cbc:EmbeddedDocumentBinaryObject", at);
						x_.Close();
					} else {
						Cbc("EmbeddedDocumentBinaryObject", Base64(a.content), at);
					}
				}
				if (!a.uri.empty()) {
					Open("ExternalReference");
					Cbc("URI", a.uri);
					Close();
				}
				Close();
			}
			Close();
		}
	}

	// ---- parties ---------------------------------------------------------------------------------------------------
	void AddressBody(const Address &a) {
		std::vector<std::string> lines;
		for (auto &l : a.lines) {
			if (!l.empty()) {
				lines.push_back(l);
			}
		}
		Cbc("StreetName", lines.size() > 0 ? lines[0] : std::string());
		Cbc("AdditionalStreetName", lines.size() > 1 ? lines[1] : std::string());
		Cbc("CityName", a.city);
		Cbc("PostalZone", a.postcode);
		Cbc("CountrySubentity", a.subdivision);
		for (size_t i = 2; i < lines.size(); i++) {
			Open("AddressLine");
			Cbc("Line", lines[i]);
			Close();
		}
		if (!a.country.empty()) {
			Open("Country");
			Cbc("IdentificationCode", a.country);
			Close();
		}
	}

	//! The content of a cac:Party (or cac:PayeeParty ...). `creditor`: BT-90, written as a party identification SEPA.
	//! Seller and buyer have a legal name (RegistrationName) and a trading name (PartyName). The payee (BT-59) and the
	//! tax representative (BT-62) have one name, which UBL puts in PartyName (BR-17, BR-18, UBL-SR-19 to 21).
	void PartyBody(const Party &p, const std::string &path, const std::string &creditor) {
		bool one_name = path == "payee" || path == "tax_representative";
		Cbc("EndpointID", p.electronic_address.id, {{"schemeID", p.electronic_address.scheme}});
		size_t written_ids = 0;
		for (size_t i = 0; i < p.ids.size(); i++) {
			if (p.ids[i].id.empty()) {
				continue;
			}
			if (path == "buyer" && written_ids > 0 && p.ids[i].scheme != "SEPA") { // BT-46 is one id (UBL-SR-16)
				Drop(path + ".ids[" + std::to_string(i + 1) + "]");
				continue;
			}
			if (p.ids[i].scheme == "SEPA") { // the reader takes it for BT-90
				Drop(path + ".ids[" + std::to_string(i + 1) + "]");
				continue;
			}
			Open("PartyIdentification");
			Cbc("ID", p.ids[i].id, {{"schemeID", p.ids[i].scheme}});
			Close();
			written_ids++;
		}
		if (!creditor.empty()) {
			Open("PartyIdentification");
			Cbc("ID", creditor, {{"schemeID", "SEPA"}});
			Close();
		}
		const auto &party_name = one_name ? p.name : p.trading_name;
		if (one_name && !p.trading_name.empty() && p.trading_name != p.name) {
			Drop(path + ".trading_name");
		}
		if (!party_name.empty()) {
			Open("PartyName");
			Cbc("Name", party_name);
			Close();
		}
		if (!AddressEmpty(p.address)) {
			Open("PostalAddress");
			AddressBody(p.address);
			Close();
		}
		const std::pair<const std::string *, const char *> taxes[] = {{&p.vat_id, "VAT"}, {&p.tax_number, "FC"}};
		for (auto &tax : taxes) {
			if (tax.first->empty()) {
				continue;
			}
			Open("PartyTaxScheme");
			Cbc("CompanyID", *tax.first);
			Open("TaxScheme");
			Cbc("ID", tax.second);
			Close();
			Close();
		}
		if (one_name && !p.legal_info.empty()) {
			Drop(path + ".legal_info");
		}
		if (path == "tax_representative" && !p.legal_id.id.empty()) {
			Drop(path + ".legal_id");
		} else if (one_name && !p.legal_id.id.empty()) {
			Open("PartyLegalEntity");
			Cbc("CompanyID", p.legal_id.id, {{"schemeID", p.legal_id.scheme}});
			Close();
		} else if (!one_name && AnyOf({&p.name, &p.legal_id.id, &p.legal_info})) {
			Open("PartyLegalEntity");
			Cbc("RegistrationName", p.name);
			Cbc("CompanyID", p.legal_id.id, {{"schemeID", p.legal_id.scheme}});
			Cbc("CompanyLegalForm", p.legal_info);
			Close();
		}
		if (AnyOf({&p.contact.name, &p.contact.phone, &p.contact.email})) {
			Open("Contact");
			Cbc("Name", p.contact.name);
			Cbc("Telephone", p.contact.phone);
			Cbc("ElectronicMail", p.contact.email);
			Close();
		}
	}

	void Parties() {
		const auto &pay = inv_.payment;
		bool payee_holds = !inv_.payee.empty();
		Open("AccountingSupplierParty");
		Open("Party");
		PartyBody(inv_.seller, "seller", payee_holds ? "" : pay.creditor_id);
		Close();
		Close();
		Open("AccountingCustomerParty");
		Open("Party");
		PartyBody(inv_.buyer, "buyer", "");
		Close();
		Close();
		if (payee_holds) {
			Open("PayeeParty");
			PartyBody(inv_.payee, "payee", pay.creditor_id);
			Close();
		}
		if (!inv_.tax_representative.empty()) {
			Open("TaxRepresentativeParty");
			PartyBody(inv_.tax_representative, "tax_representative", "");
			Close();
		}
		if (!inv_.other_parties.empty()) {
			Drop("other_parties");
		}
	}

	void DeliveryOf() {
		auto &d = inv_.delivery;
		auto &p = d.party;
		// the reader takes the delivery location id and address, and the delivery party name; nothing else
		const SchemeId *loc_id = nullptr;
		for (size_t i = 0; i < p.ids.size(); i++) {
			if (p.ids[i].id.empty()) {
				continue;
			}
			if (!loc_id) {
				loc_id = &p.ids[i];
			} else {
				Drop("delivery.party.ids[" + std::to_string(i + 1) + "]");
			}
		}
		if (!p.trading_name.empty()) {
			Drop("delivery.party.trading_name");
		}
		if (!p.legal_id.id.empty() || !p.legal_id.scheme.empty()) {
			Drop("delivery.party.legal_id");
		}
		if (!p.vat_id.empty()) {
			Drop("delivery.party.vat_id");
		}
		if (!p.tax_number.empty()) {
			Drop("delivery.party.tax_number");
		}
		if (!p.legal_info.empty()) {
			Drop("delivery.party.legal_info");
		}
		if (!p.electronic_address.id.empty() || !p.electronic_address.scheme.empty()) {
			Drop("delivery.party.electronic_address");
		}
		if (AnyOf({&p.contact.name, &p.contact.phone, &p.contact.email})) {
			Drop("delivery.party.contact");
		}
		bool location = loc_id || !AddressEmpty(p.address);
		if (d.date.empty() && !location && p.name.empty()) {
			return;
		}
		Open("Delivery");
		Cbc("ActualDeliveryDate", d.date);
		if (location) {
			Open("DeliveryLocation");
			if (loc_id) {
				Cbc("ID", loc_id->id, {{"schemeID", loc_id->scheme}});
			}
			if (!AddressEmpty(p.address)) {
				Open("Address");
				AddressBody(p.address);
				Close();
			}
			Close();
		}
		if (!p.name.empty()) {
			Open("DeliveryParty");
			Open("PartyName");
			Cbc("Name", p.name);
			Close();
			Close();
		}
		Close();
	}

	// ---- payment ---------------------------------------------------------------------------------------------------
	void PaymentOf() {
		auto &p = inv_.payment;
		std::vector<size_t> accounts;
		for (size_t i = 0; i < p.accounts.size(); i++) {
			auto &a = p.accounts[i];
			if (AnyOf({&a.iban, &a.account_number, &a.bic, &a.name})) {
				accounts.push_back(i);
			}
		}
		bool due = credit_ && !inv_.due_date.empty(); // BT-9 of a credit note
		if (p.means_code.empty()) {
			// cac:PaymentMeans cannot be written without its code: what lives in it is reported
			if (!p.means_text.empty()) {
				Drop("payment.means_text");
			}
			if (!p.reference.empty()) {
				Drop("payment.reference");
			}
			for (size_t i : accounts) {
				Drop("payment.accounts[" + std::to_string(i + 1) + "]");
			}
			if (!p.card_number.empty()) {
				Drop("payment.card_number");
			}
			if (!p.card_holder.empty()) {
				Drop("payment.card_holder");
			}
			if (!p.mandate_reference.empty()) {
				Drop("payment.mandate_reference");
			}
			if (!p.debtor_account.empty()) {
				Drop("payment.debtor_account");
			}
			if (due) {
				Drop("due_date");
			}
		} else {
			PaymentMeansOf(accounts, due);
		}
		if (!p.terms.empty()) {
			Open("PaymentTerms");
			Cbc("Note", p.terms);
			Close();
		}
	}

	void PaymentMeansOf(const std::vector<size_t> &accounts, bool due) {
		auto &p = inv_.payment;
		size_t n = accounts.empty() ? 1 : accounts.size();
		for (size_t k = 0; k < n; k++) { // one cac:PaymentMeans holds one payee account
			Open("PaymentMeans");
			// BT-82 once per invoice (UBL-SR-46), on the first cac:PaymentMeans, where the reader takes it from
			Cbc("PaymentMeansCode", p.means_code, {{"name", k == 0 ? p.means_text : std::string()}});
			if (k == 0) {
				if (due) {
					Cbc("PaymentDueDate", inv_.due_date);
				}
				Cbc("PaymentID", p.reference);
				if (!p.card_number.empty() || !p.card_holder.empty()) {
					Open("CardAccount");
					Cbc("PrimaryAccountNumberID", p.card_number);
					Cbc("NetworkID", "mapped"); // mandatory in UBL, EN 16931 has no such term
					Cbc("HolderName", p.card_holder);
					Close();
				}
			}
			if (!accounts.empty()) {
				AccountOf(p.accounts[accounts[k]], "payment.accounts[" + std::to_string(accounts[k] + 1) + "]");
			}
			if (k == 0 && (!p.mandate_reference.empty() || !p.debtor_account.empty())) {
				Open("PaymentMandate");
				Cbc("ID", p.mandate_reference);
				if (!p.debtor_account.empty()) {
					Open("PayerFinancialAccount");
					Cbc("ID", p.debtor_account);
					Close();
				}
				Close();
			}
			Close();
		}
	}

	void AccountOf(const PaymentAccount &a, const std::string &path) {
		Open("PayeeFinancialAccount");
		if (!a.iban.empty()) {
			Cbc("ID", a.iban);
			if (!a.account_number.empty()) {
				Drop(path + ".account_number"); // UBL holds one id; the reader tells IBANs from other numbers by form
			}
		} else {
			Cbc("ID", a.account_number);
		}
		Cbc("Name", a.name);
		if (!a.bic.empty()) {
			Open("FinancialInstitutionBranch");
			Cbc("ID", a.bic);
			Close();
		}
		Close();
	}

	// ---- allowances/charges, VAT and totals -------------------------------------------------------------------------
	void AllowanceChargeOf(const AllowanceCharge &ac) {
		Open("AllowanceCharge");
		Cbc("ChargeIndicator", ac.is_charge ? "true" : "false");
		Cbc("AllowanceChargeReasonCode", ac.reason_code);
		Cbc("AllowanceChargeReason", ac.reason);
		Cbc("MultiplierFactorNumeric", ac.percent);
		Amt("Amount", ac.amount);
		Amt("BaseAmount", ac.base_amount);
		if (!ac.vat_category.empty() || !ac.vat_rate.empty()) {
			VatCategory("TaxCategory", ac.vat_category, ac.vat_rate);
		}
		Close();
	}

	void TaxAndTotals() {
		auto &t = inv_.totals;
		if (!t.tax.empty() || !inv_.vat_breakdown.empty()) {
			Open("TaxTotal");
			Amt("TaxAmount", t.tax);
			for (auto &v : inv_.vat_breakdown) {
				Open("TaxSubtotal");
				Amt("TaxableAmount", v.taxable);
				Amt("TaxAmount", v.tax);
				VatCategory("TaxCategory", v.category, v.rate, v.exemption_code, v.exemption_reason);
				Close();
			}
			Close();
		}
		if (!t.tax_in_tax_currency.empty()) {
			if (inv_.tax_currency.empty() || inv_.tax_currency == inv_.currency) {
				Drop("totals.tax_in_tax_currency"); // the reader tells BT-111 by a currencyID that differs from BT-5
			} else {
				Open("TaxTotal");
				x_.Leaf("cbc:TaxAmount", t.tax_in_tax_currency, {{"currencyID", inv_.tax_currency}});
				Close();
			}
		}
		if (AnyOf({&t.line_net, &t.tax_exclusive, &t.tax_inclusive, &t.allowances, &t.charges, &t.prepaid, &t.rounding,
		           &t.payable})) {
			Open("LegalMonetaryTotal");
			Amt("LineExtensionAmount", t.line_net);
			Amt("TaxExclusiveAmount", t.tax_exclusive);
			Amt("TaxInclusiveAmount", t.tax_inclusive);
			Amt("AllowanceTotalAmount", t.allowances);
			Amt("ChargeTotalAmount", t.charges);
			Amt("PrepaidAmount", t.prepaid);
			Amt("PayableRoundingAmount", t.rounding);
			Amt("PayableAmount", t.payable);
			Close();
		}
	}

	// ---- lines -------------------------------------------------------------------------------------------------------
	void Lines() {
		auto &ls = inv_.lines;
		std::vector<std::vector<size_t>> kids(ls.size());
		std::vector<size_t> top;
		for (size_t i = 0; i < ls.size(); i++) {
			const std::string path = "lines[" + std::to_string(i + 1) + "]";
			if (ls[i].parent_line_id.empty()) {
				top.push_back(i);
			} else if (!ext_) {
				Drop(path);
			} else {
				bool placed = false;
				for (size_t j = i; j-- > 0;) {
					if (ls[j].id == ls[i].parent_line_id) {
						kids[j].push_back(i);
						placed = true;
						break;
					}
				}
				if (!placed) { // no such parent: a top-level line, and BT-X-304 cannot be kept
					top.push_back(i);
					Drop(path + ".parent_line_id");
				}
			}
		}
		for (size_t i : top) {
			LineOf(i, kids, false);
		}
	}

	void LineOf(size_t i, const std::vector<std::vector<size_t>> &kids, bool sub) {
		auto &l = inv_.lines[i];
		const std::string path = "lines[" + std::to_string(i + 1) + "]";
		x_.Open(std::string(sub ? "cac:Sub" : "cac:") + (credit_ ? "CreditNoteLine" : "InvoiceLine"));
		Cbc("ID", l.id);
		for (size_t n = 0; n < l.notes.size(); n++) {
			if (n > 0) { // BT-127 is one note (UBL-SR-34)
				Drop(path + ".notes[" + std::to_string(n + 1) + "]");
				continue;
			}
			Cbc("Note", NoteText(l.notes[n], path + ".notes[" + std::to_string(n + 1) + "]", false));
		}
		Cbc(credit_ ? "CreditedQuantity" : "InvoicedQuantity", l.quantity, {{"unitCode", l.unit}});
		Amt("LineExtensionAmount", l.net_amount);
		Cbc("AccountingCost", l.buyer_accounting_reference);
		if (!l.period_start.empty() || !l.period_end.empty()) {
			Open("InvoicePeriod");
			Cbc("StartDate", l.period_start);
			Cbc("EndDate", l.period_end);
			Close();
		}
		if (l.purchase_order_line_reference.empty() && !l.purchase_order_reference.empty()) {
			Drop(path + ".purchase_order_reference"); // cac:OrderLineReference needs its LineID (BT-132)
		}
		if (!l.purchase_order_line_reference.empty()) {
			Open("OrderLineReference");
			Cbc("LineID", l.purchase_order_line_reference);
			IdRef("OrderReference", l.purchase_order_reference);
			Close();
		}
		if (!l.despatch_advice_reference.empty()) {
			Drop(path + ".despatch_advice_reference"); // cac:DespatchLineReference needs a LineID the model does not have
		}
		if (!l.invoiced_object.id.empty()) {
			Open("DocumentReference");
			Cbc("ID", l.invoiced_object.id, {{"schemeID", l.invoiced_object.scheme}});
			Cbc("DocumentTypeCode", "130");
			Close();
		}
		for (auto &ac : l.allowances_charges) {
			AllowanceChargeOf(ac);
		}
		ItemOf(l, path);
		PriceOf(l.price, path + ".price");
		for (size_t k : kids[i]) {
			LineOf(k, kids, true);
		}
		x_.Close();
	}

	void ItemOf(const InvoiceLine &l, const std::string &path) {
		auto &it = l.item;
		Open("Item");
		Cbc("Description", it.description);
		Cbc("Name", it.name);
		IdRef("BuyersItemIdentification", it.buyer_item_id);
		IdRef("SellersItemIdentification", it.seller_item_id);
		if (!it.standard_id.id.empty()) {
			Open("StandardItemIdentification");
			Cbc("ID", it.standard_id.id, {{"schemeID", it.standard_id.scheme}});
			Close();
		}
		if (!it.origin_country.empty()) {
			Open("OriginCountry");
			Cbc("IdentificationCode", it.origin_country);
			Close();
		}
		for (size_t i = 0; i < it.classifications.size(); i++) {
			auto &c = it.classifications[i];
			if (c.id.empty()) {
				if (!c.scheme.empty() || !c.version.empty()) {
					Drop(path + ".item.classifications[" + std::to_string(i + 1) + "]");
				}
				continue;
			}
			Open("CommodityClassification");
			Cbc("ItemClassificationCode", c.id, {{"listID", c.scheme}, {"listVersionID", c.version}});
			Close();
		}
		if (!l.vat.category.empty() || !l.vat.rate.empty()) {
			VatCategory("ClassifiedTaxCategory", l.vat.category, l.vat.rate);
		}
		for (auto &a : it.attributes) {
			if (a.name.empty() && a.value.empty()) {
				continue;
			}
			Open("AdditionalItemProperty");
			Cbc("Name", a.name);
			Cbc("Value", a.value);
			Close();
		}
		Close();
	}

	void PriceOf(const Price &p, const std::string &path) {
		if (!AnyOf({&p.net, &p.gross, &p.discount, &p.base_quantity, &p.base_unit})) {
			return;
		}
		Open("Price");
		Amt("PriceAmount", p.net);
		Cbc("BaseQuantity", p.base_quantity, {{"unitCode", p.base_unit}});
		if (p.discount.empty() && !p.gross.empty()) {
			Drop(path + ".gross"); // the price allowance needs its Amount (BT-147); nothing is computed here
		}
		if (!p.discount.empty()) {
			Open("AllowanceCharge");
			Cbc("ChargeIndicator", "false");
			Amt("Amount", p.discount);
			Amt("BaseAmount", p.gross);
			Close();
		}
		Close();
	}
};

} // namespace

Written WriteUbl(const Invoice &inv, bool extension) {
	return UblWriter(inv, extension).Run();
}

} // namespace edi
