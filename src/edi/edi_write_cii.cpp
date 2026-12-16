// CII (UN/CEFACT CrossIndustryInvoice) writer: the exact inverse of the reader in edi_map_cii.cpp (ADR 0005).
// Every field the reader fills from an element is written to that element. Nothing is computed, defaulted or
// checked here (edi_complete does that, before); only the form changes (dates to format 102, UNTDID 2005 to 2475,
// binary content to base64). What the document cannot hold goes to `dropped` as a model path.
//
// Element order and cardinality follow the Factur-X / ZUGFeRD XSDs (EN16931 and EXTENDED). `extended` allows what
// only EXTENDED has: other parties, a line's own order and despatch advice, sub-lines, several notes on a line.

#include "edi_write.hpp"

#include <string>
#include <utility>
#include <vector>

namespace edi {
namespace {

using Attrs = std::vector<std::pair<std::string, std::string>>;

const char *const NS_RSM = "urn:un:unece:uncefact:data:standard:CrossIndustryInvoice:100";
const char *const NS_RAM = "urn:un:unece:uncefact:data:standard:ReusableAggregateBusinessInformationEntity:100";
const char *const NS_UDT = "urn:un:unece:uncefact:data:standard:UnqualifiedDataType:100";
const char *const NS_QDT = "urn:un:unece:uncefact:data:standard:QualifiedDataType:100";

constexpr size_t NO_LIMIT = static_cast<size_t>(-1);

//! "2026-01-31" -> "20260131". Empty when it is not a calendar-looking YYYY-MM-DD (as the reader accepts them).
std::string Date102(const std::string &iso) {
	if (iso.size() != 10 || iso[4] != '-' || iso[7] != '-') {
		return std::string();
	}
	std::string digits = iso.substr(0, 4) + iso.substr(5, 2) + iso.substr(8, 2);
	for (char c : digits) {
		if (c < '0' || c > '9') {
			return std::string();
		}
	}
	int month = std::stoi(digits.substr(4, 2)), day = std::stoi(digits.substr(6, 2));
	if (month < 1 || month > 12 || day < 1 || day > 31) {
		return std::string();
	}
	return digits;
}

std::string Base64(const std::string &in) {
	static const char *const A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out;
	out.reserve((in.size() + 2) / 3 * 4);
	size_t i = 0;
	for (; i + 2 < in.size(); i += 3) {
		unsigned v = (static_cast<unsigned char>(in[i]) << 16) | (static_cast<unsigned char>(in[i + 1]) << 8) |
		             static_cast<unsigned char>(in[i + 2]);
		out += A[(v >> 18) & 63];
		out += A[(v >> 12) & 63];
		out += A[(v >> 6) & 63];
		out += A[v & 63];
	}
	if (i + 1 == in.size()) {
		unsigned v = static_cast<unsigned>(static_cast<unsigned char>(in[i])) << 16;
		out += A[(v >> 18) & 63];
		out += A[(v >> 12) & 63];
		out += "==";
	} else if (i + 2 == in.size()) {
		unsigned v = (static_cast<unsigned>(static_cast<unsigned char>(in[i])) << 16) |
		             (static_cast<unsigned>(static_cast<unsigned char>(in[i + 1])) << 8);
		out += A[(v >> 18) & 63];
		out += A[(v >> 12) & 63];
		out += A[(v >> 6) & 63];
		out += '=';
	}
	return out;
}

//! BT-8: the model holds UNTDID 2005, CII writes UNTDID 2475 (the inverse of the reader's TaxPointCode).
std::string TaxPointCode2475(const std::string &code) {
	return code == "3" ? "5" : code == "35" ? "29" : code == "432" ? "72" : code;
}

std::string Index(const std::string &path, size_t i) {
	return path + "[" + std::to_string(i + 1) + "]";
}

std::string Sub(const std::string &path, const char *name) {
	return path.empty() ? std::string(name) : path + "." + name;
}

class Writer {
public:
	Writer(const Invoice &inv, bool extended) : inv_(inv), ext_(extended) {
	}

	Written Run() {
		x_.Open("rsm:CrossIndustryInvoice", {{"xmlns:rsm", NS_RSM},
		                                     {"xmlns:ram", NS_RAM},
		                                     {"xmlns:udt", NS_UDT},
		                                     {"xmlns:qdt", NS_QDT}});
		Context();
		Header();
		Transaction();
		if (EnvelopeFilled()) {
			Drop("envelope"); // CII carries no interchange envelope
		}
		Written w;
		w.payload = x_.Finish();
		w.dropped = std::move(dropped_);
		return w;
	}

private:
	const Invoice &inv_;
	bool ext_;
	XmlOut x_;
	std::vector<std::string> dropped_;

	void Drop(const std::string &path) {
		dropped_.push_back(path);
	}

	bool EnvelopeFilled() const {
		auto &e = inv_.envelope;
		return !e.sender.id.empty() || !e.sender.scheme.empty() || !e.receiver.id.empty() ||
		       !e.receiver.scheme.empty() || !e.control_reference.empty() || !e.prepared_at.empty() || e.test;
	}

	// ------------------------------------------------------------------------------------------------------
	// Small pieces
	// ------------------------------------------------------------------------------------------------------
	void Leaf(const char *q, const std::string &text, const Attrs &attrs = {}) {
		x_.Leaf(q, text, attrs);
	}

	//! <holder><inner format="102">YYYYMMDD</inner></holder>; `d` is already in format 102.
	void DateIn(const char *holder, const char *inner, const std::string &d) {
		x_.Open(holder);
		x_.Leaf(inner, d, {{"format", "102"}});
		x_.Close();
	}

	//! A date element: `holder` has the child `inner` (udt:DateTimeString, udt:DateString, qdt:DateTimeString).
	//! A date that is not YYYY-MM-DD cannot be written as format 102: reported.
	void Date(const char *holder, const char *inner, const std::string &iso, const std::string &path) {
		if (iso.empty()) {
			return;
		}
		auto d = Date102(iso);
		if (d.empty()) {
			Drop(path);
			return;
		}
		DateIn(holder, inner, d);
	}

	void Period(const std::string &start, const std::string &end, const std::string &path) {
		auto s = Date102(start), e = Date102(end);
		if (!start.empty() && s.empty()) {
			Drop(Sub(path, "period_start"));
		}
		if (!end.empty() && e.empty()) {
			Drop(Sub(path, "period_end"));
		}
		if (s.empty() && e.empty()) {
			return;
		}
		x_.Open("ram:BillingSpecifiedPeriod");
		if (!s.empty()) {
			DateIn("ram:StartDateTime", "udt:DateTimeString", s);
		}
		if (!e.empty()) {
			DateIn("ram:EndDateTime", "udt:DateTimeString", e);
		}
		x_.Close();
	}

	//! A referenced document holding only an IssuerAssignedID.
	void RefDoc(const char *q, const std::string &id) {
		if (id.empty()) {
			return;
		}
		x_.Open(q);
		Leaf("ram:IssuerAssignedID", id);
		x_.Close();
	}

	//! A reference with its scheme in ram:ReferenceTypeCode (BT-18, BT-128), TypeCode 130.
	void ObjectRef(const SchemeId &object) {
		if (object.id.empty() && object.scheme.empty()) {
			return;
		}
		x_.Open("ram:AdditionalReferencedDocument");
		Leaf("ram:IssuerAssignedID", object.id);
		Leaf("ram:TypeCode", "130");
		Leaf("ram:ReferenceTypeCode", object.scheme);
		x_.Close();
	}

	//! At most `limit` notes; the others are reported by their index in the model.
	void Notes(const std::vector<Note> &notes, const std::string &path, size_t limit) {
		size_t written = 0;
		for (size_t i = 0; i < notes.size(); i++) {
			auto &n = notes[i];
			if (n.text.empty() && n.subject_code.empty()) {
				continue; // the reader does not produce such a note either
			}
			if (written >= limit) {
				Drop(Index(path, i));
				continue;
			}
			written++;
			x_.Open("ram:IncludedNote");
			Leaf("ram:Content", n.text);
			Leaf("ram:SubjectCode", n.subject_code);
			x_.Close();
		}
	}

	// ------------------------------------------------------------------------------------------------------
	// Parties
	// ------------------------------------------------------------------------------------------------------
	//! `always`: write the element also for an empty party (a role that is there, e.g. an other party).
	//! `max_ids`: how many identifiers EN 16931 allows the role outside EXTENDED (0: any number).
	void Party(const char *q, const edi::Party &p, const std::string &path, bool always = false, size_t max_ids = 0) {
		if (p.empty() && !always) {
			return;
		}
		x_.Open(q);
		// ID before GlobalID, as the XSD has it: an identifier with a scheme is a GlobalID. Beyond `max_ids` outside
		// EXTENDED, the first ones filled are kept and the rest reported as not carried.
		std::vector<bool> keep(p.ids.size(), false);
		size_t kept = 0;
		for (size_t i = 0; i < p.ids.size(); i++) {
			if (p.ids[i].id.empty()) {
				if (!p.ids[i].scheme.empty()) {
					Drop(Index(Sub(path, "ids"), i));
				}
			} else if (max_ids > 0 && !ext_ && kept >= max_ids) {
				Drop(Index(Sub(path, "ids"), i));
			} else {
				keep[i] = true;
				kept++;
			}
		}
		for (size_t i = 0; i < p.ids.size(); i++) {
			if (keep[i] && p.ids[i].scheme.empty()) {
				Leaf("ram:ID", p.ids[i].id);
			}
		}
		for (size_t i = 0; i < p.ids.size(); i++) {
			if (keep[i] && !p.ids[i].scheme.empty()) {
				Leaf("ram:GlobalID", p.ids[i].id, {{"schemeID", p.ids[i].scheme}});
			}
		}
		Leaf("ram:Name", p.name);
		Leaf("ram:Description", p.legal_info);
		if (!p.legal_id.id.empty() || !p.trading_name.empty()) {
			x_.Open("ram:SpecifiedLegalOrganization");
			Leaf("ram:ID", p.legal_id.id, {{"schemeID", p.legal_id.scheme}});
			Leaf("ram:TradingBusinessName", p.trading_name);
			x_.Close();
		}
		if (p.legal_id.id.empty() && !p.legal_id.scheme.empty()) {
			Drop(Sub(Sub(path, "legal_id"), "scheme")); // a scheme without an identifier
		}
		if (!p.contact.name.empty() || !p.contact.phone.empty() || !p.contact.email.empty()) {
			x_.Open("ram:DefinedTradeContact");
			Leaf("ram:PersonName", p.contact.name);
			if (!p.contact.phone.empty()) {
				x_.Open("ram:TelephoneUniversalCommunication");
				Leaf("ram:CompleteNumber", p.contact.phone);
				x_.Close();
			}
			if (!p.contact.email.empty()) {
				x_.Open("ram:EmailURIUniversalCommunication");
				Leaf("ram:URIID", p.contact.email);
				x_.Close();
			}
			x_.Close();
		}
		Address(p.address, Sub(path, "address"));
		if (!p.electronic_address.id.empty()) {
			x_.Open("ram:URIUniversalCommunication");
			Leaf("ram:URIID", p.electronic_address.id, {{"schemeID", p.electronic_address.scheme}});
			x_.Close();
		} else if (!p.electronic_address.scheme.empty()) {
			Drop(Sub(Sub(path, "electronic_address"), "scheme"));
		}
		if (!p.vat_id.empty()) {
			x_.Open("ram:SpecifiedTaxRegistration");
			Leaf("ram:ID", p.vat_id, {{"schemeID", "VA"}});
			x_.Close();
		}
		if (!p.tax_number.empty()) {
			x_.Open("ram:SpecifiedTaxRegistration");
			Leaf("ram:ID", p.tax_number, {{"schemeID", "FC"}});
			x_.Close();
		}
		x_.Close();
	}

	void Address(const edi::Address &a, const std::string &path) {
		bool any = !a.city.empty() || !a.postcode.empty() || !a.subdivision.empty() || !a.country.empty();
		for (auto &l : a.lines) {
			any = any || !l.empty();
		}
		if (!any) {
			return;
		}
		x_.Open("ram:PostalTradeAddress");
		Leaf("ram:PostcodeCode", a.postcode);
		static const char *const LINES[] = {"ram:LineOne", "ram:LineTwo", "ram:LineThree"};
		size_t written = 0;
		for (size_t i = 0; i < a.lines.size(); i++) {
			if (a.lines[i].empty()) {
				continue;
			}
			if (written < 3) {
				Leaf(LINES[written++], a.lines[i]);
			} else {
				Drop(Index(Sub(path, "lines"), i)); // CII has three address lines
			}
		}
		Leaf("ram:CityName", a.city);
		Leaf("ram:CountryID", a.country);
		Leaf("ram:CountrySubDivisionName", a.subdivision);
		x_.Close();
	}

	// ------------------------------------------------------------------------------------------------------
	// Document
	// ------------------------------------------------------------------------------------------------------
	void Context() {
		if (inv_.business_process.empty() && inv_.specification_id.empty()) {
			return;
		}
		x_.Open("rsm:ExchangedDocumentContext");
		if (!inv_.business_process.empty()) {
			x_.Open("ram:BusinessProcessSpecifiedDocumentContextParameter");
			Leaf("ram:ID", inv_.business_process);
			x_.Close();
		}
		if (!inv_.specification_id.empty()) {
			x_.Open("ram:GuidelineSpecifiedDocumentContextParameter");
			Leaf("ram:ID", inv_.specification_id);
			x_.Close();
		}
		x_.Close();
	}

	void Header() {
		x_.Open("rsm:ExchangedDocument");
		Leaf("ram:ID", inv_.number);
		Leaf("ram:TypeCode", inv_.type_code);
		Date("ram:IssueDateTime", "udt:DateTimeString", inv_.issue_date, "issue_date");
		Notes(inv_.notes, "notes", NO_LIMIT);
		x_.Close();
	}

	void Transaction() {
		x_.Open("rsm:SupplyChainTradeTransaction");
		for (size_t i = 0; i < inv_.lines.size(); i++) {
			Line(inv_.lines[i], Index("lines", i));
		}
		Agreement();
		Delivery();
		Settlement();
		x_.Close();
	}

	void Agreement() {
		x_.Open("ram:ApplicableHeaderTradeAgreement");
		Leaf("ram:BuyerReference", inv_.buyer_reference);
		Party("ram:SellerTradeParty", inv_.seller, "seller");
		Party("ram:BuyerTradeParty", inv_.buyer, "buyer", false, 1); // BT-46 0..1 (Factur-X FX-SCH-A-000164)
		Party("ram:SellerTaxRepresentativeTradeParty", inv_.tax_representative, "tax_representative");
		RefDoc("ram:SellerOrderReferencedDocument", inv_.sales_order_reference);
		RefDoc("ram:BuyerOrderReferencedDocument", inv_.purchase_order_reference);
		RefDoc("ram:ContractReferencedDocument", inv_.contract_reference);
		if (!inv_.tender_reference.empty()) { // BT-17
			x_.Open("ram:AdditionalReferencedDocument");
			Leaf("ram:IssuerAssignedID", inv_.tender_reference);
			Leaf("ram:TypeCode", "50");
			x_.Close();
		}
		ObjectRef(inv_.invoiced_object); // BT-18
		for (auto &a : inv_.attachments) { // BG-24
			x_.Open("ram:AdditionalReferencedDocument");
			Leaf("ram:IssuerAssignedID", a.id);
			Leaf("ram:URIID", a.uri);
			Leaf("ram:TypeCode", "916");
			Leaf("ram:Name", a.description);
			if (!a.content.empty()) {
				Leaf("ram:AttachmentBinaryObject", Base64(a.content), {{"mimeCode", a.mime}, {"filename", a.filename}});
			} else if (!a.mime.empty() || !a.filename.empty()) {
				x_.Open("ram:AttachmentBinaryObject", {{"mimeCode", a.mime}, {"filename", a.filename}});
				x_.Close();
			}
			x_.Close();
		}
		if (!inv_.project_reference.empty()) { // BT-11; the name is the fixed text of the EN 16931 binding
			x_.Open("ram:SpecifiedProcuringProject");
			Leaf("ram:ID", inv_.project_reference);
			Leaf("ram:Name", "Project reference");
			x_.Close();
		}
		x_.Close();
	}

	void Delivery() {
		x_.Open("ram:ApplicableHeaderTradeDelivery");
		Party("ram:ShipToTradeParty", inv_.delivery.party, "delivery.party");
		auto d = Date102(inv_.delivery.date);
		if (!d.empty()) {
			x_.Open("ram:ActualDeliverySupplyChainEvent");
			DateIn("ram:OccurrenceDateTime", "udt:DateTimeString", d);
			x_.Close();
		} else if (!inv_.delivery.date.empty()) {
			Drop("delivery.date");
		}
		RefDoc("ram:DespatchAdviceReferencedDocument", inv_.despatch_advice_reference);
		RefDoc("ram:ReceivingAdviceReferencedDocument", inv_.receiving_advice_reference);
		x_.Close();
	}

	// ------------------------------------------------------------------------------------------------------
	// Settlement
	// ------------------------------------------------------------------------------------------------------
	//! Other parties by UNTDID 3035 role: II issuer, IV recipient, PR payer; one element each, EXTENDED only. The
	//! rest (another role, a second party in a role) has no element and is reported by its index.
	void OtherParties(bool before_payee) {
		static const struct {
			const char *code, *q;
			bool before_payee;
		} ROLES[] = {{"II", "ram:InvoicerTradeParty", true},
		             {"IV", "ram:InvoiceeTradeParty", true},
		             {"PR", "ram:PayerTradeParty", false}};
		for (auto &role : ROLES) {
			if (role.before_payee != before_payee) {
				continue;
			}
			for (size_t i = 0; i < inv_.other_parties.size(); i++) {
				if (inv_.other_parties[i].role == role.code) {
					Party(role.q, inv_.other_parties[i].party, Sub(Index("other_parties", i), "party"), true);
					break;
				}
			}
		}
	}

	void ReportOtherParties() {
		if (inv_.other_parties.empty()) {
			return;
		}
		if (!ext_) {
			Drop("other_parties");
			return;
		}
		bool seen[3] = {false, false, false};
		for (size_t i = 0; i < inv_.other_parties.size(); i++) {
			auto &o = inv_.other_parties[i];
			int r = o.role == "II" ? 0 : o.role == "IV" ? 1 : o.role == "PR" ? 2 : -1;
			if (r >= 0 && !seen[r]) {
				seen[r] = true;
			} else if (!o.role.empty() || !o.party.empty()) {
				Drop(Index("other_parties", i));
			}
		}
	}

	void PaymentMeans() {
		auto &p = inv_.payment;
		std::vector<const PaymentAccount *> accounts;
		for (auto &a : p.accounts) {
			if (!a.iban.empty() || !a.account_number.empty() || !a.bic.empty() || !a.name.empty()) {
				accounts.push_back(&a);
			}
		}
		bool any = !p.means_code.empty() || !p.means_text.empty() || !p.card_number.empty() ||
		           !p.card_holder.empty() || !p.debtor_account.empty();
		// one element per account (the reader reads one account from each); card, debtor and text in the first
		size_t count = accounts.size() > 1 ? accounts.size() : (any || !accounts.empty() ? 1 : 0);
		for (size_t k = 0; k < count; k++) {
			x_.Open("ram:SpecifiedTradeSettlementPaymentMeans");
			Leaf("ram:TypeCode", p.means_code);
			if (k == 0) {
				Leaf("ram:Information", p.means_text);
				if (!p.card_number.empty() || !p.card_holder.empty()) {
					x_.Open("ram:ApplicableTradeSettlementFinancialCard");
					Leaf("ram:ID", p.card_number);
					Leaf("ram:CardholderName", p.card_holder);
					x_.Close();
				}
				if (!p.debtor_account.empty()) {
					x_.Open("ram:PayerPartyDebtorFinancialAccount");
					Leaf("ram:IBANID", p.debtor_account);
					x_.Close();
				}
			}
			if (k < accounts.size()) {
				auto &a = *accounts[k];
				if (!a.iban.empty() || !a.name.empty() || !a.account_number.empty()) {
					x_.Open("ram:PayeePartyCreditorFinancialAccount");
					Leaf("ram:IBANID", a.iban);
					Leaf("ram:AccountName", a.name);
					Leaf("ram:ProprietaryID", a.account_number);
					x_.Close();
				}
				if (!a.bic.empty()) {
					x_.Open("ram:PayeeSpecifiedCreditorFinancialInstitution");
					Leaf("ram:BICID", a.bic);
					x_.Close();
				}
			}
			x_.Close();
		}
	}

	//! BT-7 and BT-8 are one value per invoice. BT-8 is repeated in every VAT row; BT-7 is written in the first only,
	//! as CII-SR-461 allows one TaxPointDate (the reader takes the first).
	void VatRows() {
		auto tp_date = Date102(inv_.tax_point_date);
		bool rows = !inv_.vat_breakdown.empty();
		if (!inv_.tax_point_date.empty() && (tp_date.empty() || !rows)) {
			Drop("tax_point_date");
		}
		if (!inv_.tax_point_code.empty() && !rows) {
			Drop("tax_point_code");
		}
		for (auto &b : inv_.vat_breakdown) {
			x_.Open("ram:ApplicableTradeTax");
			Leaf("ram:CalculatedAmount", b.tax);
			Leaf("ram:TypeCode", "VAT");
			Leaf("ram:ExemptionReason", b.exemption_reason);
			Leaf("ram:BasisAmount", b.taxable);
			Leaf("ram:CategoryCode", b.category);
			Leaf("ram:ExemptionReasonCode", b.exemption_code);
			if (!tp_date.empty() && &b == &inv_.vat_breakdown.front()) {
				DateIn("ram:TaxPointDate", "udt:DateString", tp_date);
			}
			Leaf("ram:DueDateTypeCode", TaxPointCode2475(inv_.tax_point_code));
			Leaf("ram:RateApplicablePercent", b.rate);
			x_.Close();
		}
	}

	void PaymentTerms() {
		auto &p = inv_.payment;
		auto due = Date102(inv_.due_date);
		if (!inv_.due_date.empty() && due.empty()) {
			Drop("due_date");
		}
		if (p.terms.empty() && due.empty() && p.mandate_reference.empty()) {
			return;
		}
		x_.Open("ram:SpecifiedTradePaymentTerms");
		Leaf("ram:Description", p.terms);
		if (!due.empty()) {
			DateIn("ram:DueDateDateTime", "udt:DateTimeString", due);
		}
		Leaf("ram:DirectDebitMandateID", p.mandate_reference);
		x_.Close();
	}

	void Totals() {
		auto &t = inv_.totals;
		x_.Open("ram:SpecifiedTradeSettlementHeaderMonetarySummation");
		Leaf("ram:LineTotalAmount", t.line_net);
		Leaf("ram:ChargeTotalAmount", t.charges);
		Leaf("ram:AllowanceTotalAmount", t.allowances);
		Leaf("ram:TaxBasisTotalAmount", t.tax_exclusive);
		Leaf("ram:TaxTotalAmount", t.tax, {{"currencyID", inv_.currency}});
		if (!t.tax_in_tax_currency.empty()) {
			// the reader tells the two totals apart by currency: the second needs one of its own
			if (!inv_.currency.empty() && !inv_.tax_currency.empty() && inv_.currency != inv_.tax_currency) {
				Leaf("ram:TaxTotalAmount", t.tax_in_tax_currency, {{"currencyID", inv_.tax_currency}});
			} else {
				Drop("totals.tax_in_tax_currency");
			}
		}
		Leaf("ram:RoundingAmount", t.rounding);
		Leaf("ram:GrandTotalAmount", t.tax_inclusive);
		Leaf("ram:TotalPrepaidAmount", t.prepaid);
		Leaf("ram:DuePayableAmount", t.payable);
		x_.Close();
	}

	void AllowanceCharge(const edi::AllowanceCharge &a) {
		x_.Open("ram:SpecifiedTradeAllowanceCharge");
		x_.Open("ram:ChargeIndicator");
		Leaf("udt:Indicator", a.is_charge ? "true" : "false");
		x_.Close();
		Leaf("ram:CalculationPercent", a.percent);
		Leaf("ram:BasisAmount", a.base_amount);
		Leaf("ram:ActualAmount", a.amount);
		Leaf("ram:ReasonCode", a.reason_code);
		Leaf("ram:Reason", a.reason);
		if (!a.vat_category.empty() || !a.vat_rate.empty()) {
			x_.Open("ram:CategoryTradeTax");
			Leaf("ram:TypeCode", "VAT");
			Leaf("ram:CategoryCode", a.vat_category);
			Leaf("ram:RateApplicablePercent", a.vat_rate);
			x_.Close();
		}
		x_.Close();
	}

	void Settlement() {
		auto &p = inv_.payment;
		x_.Open("ram:ApplicableHeaderTradeSettlement");
		Leaf("ram:CreditorReferenceID", p.creditor_id);
		Leaf("ram:PaymentReference", p.reference);
		Leaf("ram:TaxCurrencyCode", inv_.tax_currency);
		Leaf("ram:InvoiceCurrencyCode", inv_.currency);
		ReportOtherParties();
		if (ext_) {
			OtherParties(true);
		}
		Party("ram:PayeeTradeParty", inv_.payee, "payee");
		if (ext_) {
			OtherParties(false);
		}
		PaymentMeans();
		VatRows();
		Period(inv_.period_start, inv_.period_end, "");
		for (auto &a : inv_.allowances_charges) {
			AllowanceCharge(a);
		}
		PaymentTerms();
		Totals();
		// BG-3: the D16B schema of XRechnung and the EN 16931 binding allow one InvoiceReferencedDocument in the
		// header, EXTENDED several
		bool written_preceding = false;
		for (size_t i = 0; i < inv_.preceding_invoices.size(); i++) {
			auto &r = inv_.preceding_invoices[i];
			if (r.number.empty() && r.issue_date.empty()) {
				continue;
			}
			if (written_preceding && !ext_) {
				Drop(Index("preceding_invoices", i));
				continue;
			}
			written_preceding = true;
			x_.Open("ram:InvoiceReferencedDocument");
			Leaf("ram:IssuerAssignedID", r.number);
			Date("ram:FormattedIssueDateTime", "qdt:DateTimeString", r.issue_date,
			     Sub(Index("preceding_invoices", i), "issue_date"));
			x_.Close();
		}
		if (!inv_.buyer_accounting_reference.empty()) {
			x_.Open("ram:ReceivableSpecifiedTradeAccountingAccount");
			Leaf("ram:ID", inv_.buyer_accounting_reference);
			x_.Close();
		}
		x_.Close();
	}

	// ------------------------------------------------------------------------------------------------------
	// Lines
	// ------------------------------------------------------------------------------------------------------
	//! A line price: amount, base quantity (BT-149/150) and, for the gross price, the discount (BT-147).
	void LinePrice(const char *q, const std::string &amount, const edi::Price &price, const std::string *discount) {
		x_.Open(q);
		Leaf("ram:ChargeAmount", amount);
		Leaf("ram:BasisQuantity", price.base_quantity, {{"unitCode", price.base_unit}});
		if (discount && !discount->empty()) {
			x_.Open("ram:AppliedTradeAllowanceCharge");
			x_.Open("ram:ChargeIndicator");
			Leaf("udt:Indicator", "false");
			x_.Close();
			Leaf("ram:ActualAmount", *discount);
			x_.Close();
		}
		x_.Close();
	}

	void Line(const InvoiceLine &l, const std::string &path) {
		if (!ext_ && !l.parent_line_id.empty()) {
			Drop(path); // sub-lines are EXTENDED
			return;
		}
		x_.Open("ram:IncludedSupplyChainTradeLineItem");

		x_.Open("ram:AssociatedDocumentLineDocument");
		Leaf("ram:LineID", l.id);
		Leaf("ram:ParentLineID", l.parent_line_id);
		Notes(l.notes, Sub(path, "notes"), ext_ ? NO_LIMIT : 1); // one note per line in EN 16931
		x_.Close();

		auto &it = l.item;
		x_.Open("ram:SpecifiedTradeProduct");
		if (!it.standard_id.id.empty()) {
			Leaf("ram:GlobalID", it.standard_id.id, {{"schemeID", it.standard_id.scheme}});
		} else if (!it.standard_id.scheme.empty()) {
			Drop(Sub(path, "item.standard_id.scheme"));
		}
		Leaf("ram:SellerAssignedID", it.seller_item_id);
		Leaf("ram:BuyerAssignedID", it.buyer_item_id);
		Leaf("ram:Name", it.name);
		Leaf("ram:Description", it.description);
		for (auto &a : it.attributes) {
			x_.Open("ram:ApplicableProductCharacteristic");
			Leaf("ram:Description", a.name);
			Leaf("ram:Value", a.value);
			x_.Close();
		}
		for (size_t i = 0; i < it.classifications.size(); i++) {
			auto &c = it.classifications[i];
			if (c.id.empty()) {
				if (!c.scheme.empty() || !c.version.empty()) {
					Drop(Index(Sub(path, "item.classifications"), i)); // a code list without a code
				}
				continue;
			}
			x_.Open("ram:DesignatedProductClassification");
			Leaf("ram:ClassCode", c.id, {{"listID", c.scheme}, {"listVersionID", c.version}});
			x_.Close();
		}
		if (!it.origin_country.empty()) {
			x_.Open("ram:OriginTradeCountry");
			Leaf("ram:ID", it.origin_country);
			x_.Close();
		}
		x_.Close();

		x_.Open("ram:SpecifiedLineTradeAgreement");
		bool order_id = ext_ && !l.purchase_order_reference.empty();
		if (!ext_ && !l.purchase_order_reference.empty()) {
			Drop(Sub(path, "purchase_order_reference")); // a line's own order is EXTENDED
		}
		if (order_id || !l.purchase_order_line_reference.empty()) {
			x_.Open("ram:BuyerOrderReferencedDocument");
			if (order_id) {
				Leaf("ram:IssuerAssignedID", l.purchase_order_reference);
			}
			Leaf("ram:LineID", l.purchase_order_line_reference);
			x_.Close();
		}
		auto &pr = l.price;
		if (!pr.gross.empty()) {
			LinePrice("ram:GrossPriceProductTradePrice", pr.gross, pr, &pr.discount);
		} else if (!pr.discount.empty()) {
			Drop(Sub(path, "price.discount")); // CII has the discount inside the gross price only
		}
		if (!pr.net.empty() || !pr.base_quantity.empty()) {
			LinePrice("ram:NetPriceProductTradePrice", pr.net, pr, nullptr);
		}
		if (pr.base_quantity.empty() && !pr.base_unit.empty()) {
			Drop(Sub(path, "price.base_unit")); // a unit without a quantity
		}
		x_.Close();

		x_.Open("ram:SpecifiedLineTradeDelivery");
		if (!l.quantity.empty()) {
			Leaf("ram:BilledQuantity", l.quantity, {{"unitCode", l.unit}});
		} else if (!l.unit.empty()) {
			Drop(Sub(path, "unit"));
		}
		if (ext_) {
			RefDoc("ram:DespatchAdviceReferencedDocument", l.despatch_advice_reference);
		} else if (!l.despatch_advice_reference.empty()) {
			Drop(Sub(path, "despatch_advice_reference")); // a line's own delivery note is EXTENDED
		}
		x_.Close();

		x_.Open("ram:SpecifiedLineTradeSettlement");
		if (!l.vat.category.empty() || !l.vat.rate.empty()) {
			x_.Open("ram:ApplicableTradeTax");
			Leaf("ram:TypeCode", "VAT");
			Leaf("ram:CategoryCode", l.vat.category);
			Leaf("ram:RateApplicablePercent", l.vat.rate);
			x_.Close();
		}
		Period(l.period_start, l.period_end, path);
		for (auto &a : l.allowances_charges) {
			AllowanceCharge(a);
		}
		if (!l.net_amount.empty()) {
			x_.Open("ram:SpecifiedTradeSettlementLineMonetarySummation");
			Leaf("ram:LineTotalAmount", l.net_amount);
			x_.Close();
		}
		ObjectRef(l.invoiced_object); // BT-128
		if (!l.buyer_accounting_reference.empty()) {
			x_.Open("ram:ReceivableSpecifiedTradeAccountingAccount");
			Leaf("ram:ID", l.buyer_accounting_reference);
			x_.Close();
		}
		x_.Close();

		x_.Close();
	}
};

} // namespace

Written WriteCii(const Invoice &inv, bool extended) {
	return Writer(inv, extended).Run();
}

} // namespace edi
