// UBL 2.1 Invoice / CreditNote -> canonical EN 16931 invoice (EN 16931 <-> UBL syntax binding;
// Peppol BIS Billing 3, XRechnung UBL). Reads only from the ordered XmlDocument.
//
// Conventions: amounts/quantities/rates are copied as trimmed decimal strings; a missing element is
// the empty string; credit notes keep the positive amounts of the source. Non-fatal problems
// (malformed date or decimal, undecodable attachment) become Mapping warnings located by an XPath with
// the canonical prefixes, and the field stays empty (decimals are copied as written).

#include "edi_map.hpp"

#include <cstdint>

namespace edi {
namespace {

using Steps = std::initializer_list<std::pair<const char *, const char *>>;

std::string Trim(const std::string &s) {
	size_t b = 0, e = s.size();
	auto ws = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
	while (b < e && ws(s[b])) {
		b++;
	}
	while (e > b && ws(s[e - 1])) {
		e--;
	}
	return s.substr(b, e - b);
}

std::string Txt(const XmlNode *n) {
	return n ? Trim(n->text) : std::string();
}

// cbc child text of `p` (empty if absent)
std::string Cbc(const XmlNode *p, const char *local) {
	return p ? Txt(p->child(ns::UBL_CBC, local)) : std::string();
}
const XmlNode *CbcN(const XmlNode *p, const char *local) {
	return p ? p->child(ns::UBL_CBC, local) : nullptr;
}
const XmlNode *Cac(const XmlNode *p, const char *local) {
	return p ? p->child(ns::UBL_CAC, local) : nullptr;
}
std::vector<const XmlNode *> CacAll(const XmlNode *p, const char *local) {
	return p ? p->children_named(ns::UBL_CAC, local) : std::vector<const XmlNode *>();
}
std::string Attr(const XmlNode *n, const char *name) {
	if (!n) {
		return std::string();
	}
	auto *a = n->attr(name);
	return a ? Trim(*a) : std::string();
}

bool IsDigits(const std::string &s, size_t b, size_t e) {
	if (b >= e) {
		return false;
	}
	for (size_t i = b; i < e; i++) {
		if (s[i] < '0' || s[i] > '9') {
			return false;
		}
	}
	return true;
}

class Mapper {
public:
	Mapper(const XmlNode &root, std::vector<Diagnostic> &warnings, bool credit, const ParseContext *cancel)
	    : root_(root), warnings_(warnings), cancel_(cancel), credit_(credit), base_(credit ? "/ubl:CreditNote" : "/ubl:Invoice") {}

	Invoice Run() {
		Invoice inv;
		Header(inv);
		inv.seller = PartyOf(Cac(root_.child(ns::UBL_CAC, "AccountingSupplierParty"), "Party"), "/cac:AccountingSupplierParty/cac:Party",
		                     &inv.payment.creditor_id);
		inv.buyer = PartyOf(Cac(Cac(&root_, "AccountingCustomerParty"), "Party"), "/cac:AccountingCustomerParty/cac:Party");
		inv.payee = PartyOf(Cac(&root_, "PayeeParty"), "/cac:PayeeParty", &inv.payment.creditor_id);
		inv.tax_representative = PartyOf(Cac(&root_, "TaxRepresentativeParty"), "/cac:TaxRepresentativeParty");
		DeliveryOf(inv);
		PaymentOf(inv);
		for (auto *ac : CacAll(&root_, "AllowanceCharge")) {
			inv.allowances_charges.push_back(AllowanceChargeOf(ac, "/cac:AllowanceCharge"));
		}
		TaxAndTotals(inv);
		const char *line_name = credit_ ? "CreditNoteLine" : "InvoiceLine";
		size_t n = 0;
		for (auto *ln : CacAll(&root_, line_name)) {
			n++;
			LineOf(ln, std::string("/cac:") + line_name + "[" + std::to_string(n) + "]", "", inv.lines);
		}
		for (auto *ref : CacAll(&root_, "AdditionalDocumentReference")) {
			AttachmentOf(ref, inv);
		}
		return inv;
	}

private:
	const XmlNode &root_;
	std::vector<Diagnostic> &warnings_;
	const ParseContext *cancel_;
	bool credit_;
	std::string base_;

	void Warn(const std::string &rel, const std::string &msg, const char *rule = "map.value") {
		Diagnostic d;
		d.kind = DiagKind::Mapping;
		d.severity = Severity::Warning;
		d.location = base_ + rel;
		d.rule = rule;
		d.message = msg;
		warnings_.push_back(std::move(d));
	}

	void Once(std::string &field, const std::string &value, const char *name, const std::string &loc) {
		if (!TakeOnce(field, value)) {
			Warn(loc, std::string(name) + REPEATED, "map.repeated");
		}
	}

	//! `category` is a cac:TaxCategory or cac:ClassifiedTaxCategory
	bool Vat(const XmlNode *category, const std::string &loc) {
		auto scheme = Cbc(Cac(category, "TaxScheme"), "ID");
		if (IsVat(scheme)) {
			return true;
		}
		Warn(loc + "/cac:TaxScheme/cbc:ID", "'" + scheme + "'" + OTHER_TAX, "map.other_tax");
		return false;
	}

	// ---- scalar readers that validate -----------------------------------
	std::string Date(const XmlNode *p, const char *local, const std::string &loc) {
		auto s = Cbc(p, local);
		if (s.empty()) {
			return s;
		}
		bool ok = s.size() >= 10 && IsDigits(s, 0, 4) && s[4] == '-' && IsDigits(s, 5, 7) && s[7] == '-' &&
		          IsDigits(s, 8, 10);
		if (ok && s.size() > 10) { // optional time zone suffix: Z or +hh:mm
			auto z = s.substr(10);
			ok = z == "Z" || (z.size() == 6 && (z[0] == '+' || z[0] == '-') && z[3] == ':');
		}
		if (!ok) {
			return s; // the source text: the SQL layer reports it once, at the column (map.value)
		}
		return s.substr(0, 10);
	}

	std::string Dec(const XmlNode *p, const char *local, const std::string &loc) {
		// the source text, also when it is not a decimal: the SQL layer reports it once, at the column
		return Cbc(p, local);
	}

	// ---- header -----------------------------------------------------------
	void Header(Invoice &inv) {
		inv.number = Cbc(&root_, "ID");
		inv.issue_date = Date(&root_, "IssueDate", "");
		inv.due_date = Date(&root_, "DueDate", "");
		if (inv.due_date.empty()) { // CreditNote has no DueDate: cac:PaymentMeans/cbc:PaymentDueDate
			for (auto *pm : CacAll(&root_, "PaymentMeans")) {
				auto d = Date(pm, "PaymentDueDate", "/cac:PaymentMeans");
				if (!d.empty()) {
					inv.due_date = d;
					break;
				}
			}
		}
		inv.type_code = Cbc(&root_, credit_ ? "CreditNoteTypeCode" : "InvoiceTypeCode");
		if (inv.type_code.empty()) {
			inv.type_code = Cbc(&root_, credit_ ? "InvoiceTypeCode" : "CreditNoteTypeCode");
		}
		inv.currency = Cbc(&root_, "DocumentCurrencyCode");
		inv.tax_currency = Cbc(&root_, "TaxCurrencyCode");
		inv.buyer_reference = Cbc(&root_, "BuyerReference");
		inv.specification_id = Cbc(&root_, "CustomizationID");
		inv.business_process = Cbc(&root_, "ProfileID");
		inv.tax_point_date = Date(&root_, "TaxPointDate", "");
		inv.tax_point_code = Cbc(Cac(&root_, "InvoicePeriod"), "DescriptionCode");
		inv.buyer_accounting_reference = Cbc(&root_, "AccountingCost");
		inv.purchase_order_reference = Cbc(Cac(&root_, "OrderReference"), "ID");
		inv.sales_order_reference = Cbc(Cac(&root_, "OrderReference"), "SalesOrderID");
		inv.tender_reference = Cbc(Cac(&root_, "OriginatorDocumentReference"), "ID");
		inv.despatch_advice_reference = Cbc(Cac(&root_, "DespatchDocumentReference"), "ID");
		inv.receiving_advice_reference = Cbc(Cac(&root_, "ReceiptDocumentReference"), "ID");
		inv.contract_reference = Cbc(Cac(&root_, "ContractDocumentReference"), "ID");
		inv.project_reference = Cbc(Cac(&root_, "ProjectReference"), "ID");
		for (auto *br : CacAll(&root_, "BillingReference")) {
			auto *ref = Cac(br, "InvoiceDocumentReference");
			if (!ref) {
				continue;
			}
			PrecedingInvoice p;
			p.number = Cbc(ref, "ID");
			p.issue_date = Date(ref, "IssueDate", "/cac:BillingReference/cac:InvoiceDocumentReference");
			inv.preceding_invoices.push_back(std::move(p));
		}
		for (auto *nn : root_.children_named(ns::UBL_CBC, "Note")) {
			inv.notes.push_back(NoteOf(Trim(nn->text)));
		}
	}

	// XRechnung: "#SUBJECT#text"
	static Note NoteOf(const std::string &t) {
		Note n;
		if (t.size() > 2 && t[0] == '#') {
			auto e = t.find('#', 1);
			if (e != std::string::npos && e > 1 && e <= 11 && t.find_first_of(" \t\r\n", 1) > e) {
				n.subject_code = t.substr(1, e - 1);
				n.text = t.substr(e + 1);
				return n;
			}
		}
		n.text = t;
		return n;
	}

	// ---- parties ------------------------------------------------------------
	static Address AddressOf(const XmlNode *a) {
		Address r;
		if (!a) {
			return r;
		}
		for (const char *f : {"StreetName", "AdditionalStreetName"}) {
			auto v = Cbc(a, f);
			if (!v.empty()) {
				r.lines.push_back(v);
			}
		}
		for (auto *al : CacAll(a, "AddressLine")) {
			auto v = Cbc(al, "Line");
			if (!v.empty()) {
				r.lines.push_back(v);
			}
		}
		r.city = Cbc(a, "CityName");
		r.postcode = Cbc(a, "PostalZone");
		r.subdivision = Cbc(a, "CountrySubentity");
		r.country = Cbc(Cac(a, "Country"), "IdentificationCode");
		return r;
	}

	Party PartyOf(const XmlNode *p, const std::string &loc, std::string *creditor_id = nullptr) {
		Party r;
		if (!p) {
			return r;
		}
		auto trading = Cbc(Cac(p, "PartyName"), "Name");
		auto reg = Cbc(Cac(p, "PartyLegalEntity"), "RegistrationName");
		if (reg.empty()) {
			r.name = trading; // no legal name: the party name is the name
		} else {
			r.name = reg;
			r.trading_name = trading;
		}
		for (auto *pi : CacAll(p, "PartyIdentification")) {
			auto *idn = CbcN(pi, "ID");
			if (!idn || Txt(idn).empty()) {
				continue;
			}
			auto scheme = Attr(idn, "schemeID");
			if (scheme == "SEPA") { // BT-90 creditor identifier, not a party id
				if (creditor_id) {
					Once(*creditor_id, Txt(idn), "creditor identifier (BT-90)", loc + "/cac:PartyIdentification/cbc:ID");
				}
				continue;
			}
			r.ids.push_back({scheme, Txt(idn)});
		}
		if (auto *le = Cac(p, "PartyLegalEntity")) {
			auto *cid = CbcN(le, "CompanyID");
			r.legal_id = {Attr(cid, "schemeID"), Txt(cid)};
			r.legal_info = Cbc(le, "CompanyLegalForm");
		}
		for (auto *ts : CacAll(p, "PartyTaxScheme")) {
			auto id = Cbc(Cac(ts, "TaxScheme"), "ID");
			auto company = Cbc(ts, "CompanyID");
			if (company.empty()) {
				continue;
			}
			if (id == "VAT" || id.empty()) {
				if (r.vat_id.empty()) {
					r.vat_id = company;
				}
			} else if (r.tax_number.empty()) { // "FC", "LOC", ...
				r.tax_number = company;
			}
		}
		auto *ep = CbcN(p, "EndpointID");
		r.electronic_address = {Attr(ep, "schemeID"), Txt(ep)};
		r.address = AddressOf(Cac(p, "PostalAddress"));
		if (auto *c = Cac(p, "Contact")) {
			r.contact = {Cbc(c, "Name"), Cbc(c, "Telephone"), Cbc(c, "ElectronicMail")};
		}
		return r;
	}

	void DeliveryOf(Invoice &inv) {
		auto &d = inv.delivery;
		if (auto *dl = Cac(&root_, "Delivery")) {
			d.date = Date(dl, "ActualDeliveryDate", "/cac:Delivery");
			if (auto *loc = Cac(dl, "DeliveryLocation")) {
				d.party.address = AddressOf(Cac(loc, "Address"));
				auto *idn = CbcN(loc, "ID");
				if (idn && !Txt(idn).empty()) {
					d.party.ids.push_back({Attr(idn, "schemeID"), Txt(idn)});
				}
			}
			d.party.name = Cbc(Cac(Cac(dl, "DeliveryParty"), "PartyName"), "Name");
		}
		if (auto *ip = Cac(&root_, "InvoicePeriod")) {
			inv.period_start = Date(ip, "StartDate", "/cac:InvoicePeriod");
			inv.period_end = Date(ip, "EndDate", "/cac:InvoicePeriod");
		}
	}

	// ---- payment ---------------------------------------------------------------
	void PaymentOf(Invoice &inv) {
		auto &p = inv.payment;
		for (auto *pm : CacAll(&root_, "PaymentMeans")) {
			Once(p.means_code, Cbc(pm, "PaymentMeansCode"), "payment means code (BT-81)", "/cac:PaymentMeans/cbc:PaymentMeansCode");
			Once(p.means_text, Attr(CbcN(pm, "PaymentMeansCode"), "name"), "payment means text (BT-82)",
			     "/cac:PaymentMeans/cbc:PaymentMeansCode/@name");
			Once(p.reference, Cbc(pm, "PaymentID"), "payment reference (BT-83)", "/cac:PaymentMeans/cbc:PaymentID");
			for (auto *acc : CacAll(pm, "PayeeFinancialAccount")) {
				PaymentAccount a;
				auto id = Cbc(acc, "ID"); // UBL does not say which kind of account it is
				(LooksLikeIban(id) ? a.iban : a.account_number) = id;
				a.name = Cbc(acc, "Name");
				a.bic = Cbc(Cac(acc, "FinancialInstitutionBranch"), "ID");
				if (!a.iban.empty() || !a.account_number.empty() || !a.bic.empty() || !a.name.empty()) {
					p.accounts.push_back(std::move(a));
				}
			}
			if (auto *card = Cac(pm, "CardAccount")) {
				const std::string loc = "/cac:PaymentMeans/cac:CardAccount";
				auto pan = Cbc(card, "PrimaryAccountNumberID");
				if (MaskCardNumber(pan)) {
					Warn(loc + "/cbc:PrimaryAccountNumberID", FULL_CARD_NUMBER, "map.card_number");
				}
				Once(p.card_number, pan, "card number (BT-87)", loc + "/cbc:PrimaryAccountNumberID");
				Once(p.card_holder, Cbc(card, "HolderName"), "card holder (BT-88)", loc + "/cbc:HolderName");
			}
			if (auto *pmd = Cac(pm, "PaymentMandate")) {
				const std::string loc = "/cac:PaymentMeans/cac:PaymentMandate";
				Once(p.mandate_reference, Cbc(pmd, "ID"), "mandate reference (BT-89)", loc + "/cbc:ID");
				Once(p.debtor_account, Cbc(Cac(pmd, "PayerFinancialAccount"), "ID"), "debited account (BT-91)",
				     loc + "/cac:PayerFinancialAccount/cbc:ID");
			}
		}
		for (auto *pt : CacAll(&root_, "PaymentTerms")) {
			auto note = Cbc(pt, "Note");
			if (note.empty()) {
				continue;
			}
			p.terms += (p.terms.empty() ? "" : "\n") + note;
		}
	}

	// ---- allowances/charges ------------------------------------------------------
	AllowanceCharge AllowanceChargeOf(const XmlNode *ac, const std::string &loc) {
		AllowanceCharge r;
		auto ind = Cbc(ac, "ChargeIndicator");
		r.is_charge = ind == "true" || ind == "1";
		r.amount = Dec(ac, "Amount", loc);
		r.base_amount = Dec(ac, "BaseAmount", loc);
		r.percent = Dec(ac, "MultiplierFactorNumeric", loc);
		r.reason = Cbc(ac, "AllowanceChargeReason");
		r.reason_code = Cbc(ac, "AllowanceChargeReasonCode");
		auto *tc = Cac(ac, "TaxCategory");
		if (tc && Vat(tc, loc + "/cac:TaxCategory")) {
			r.vat_category = Cbc(tc, "ID");
			r.vat_rate = Cbc(tc, "Percent");
		}
		return r;
	}

	// ---- VAT breakdown and totals ---------------------------------------------------
	void TaxAndTotals(Invoice &inv) {
		auto &t = inv.totals;
		bool have_tax = false;
		auto totals = CacAll(&root_, "TaxTotal");
		for (auto *tt : totals) {
			auto *amt = CbcN(tt, "TaxAmount");
			auto cur = Attr(amt, "currencyID");
			bool in_tax_cur = !inv.tax_currency.empty() && cur == inv.tax_currency && cur != inv.currency;
			if (amt && !Txt(amt).empty()) {
				if (in_tax_cur) {
					if (t.tax_in_tax_currency.empty()) {
						t.tax_in_tax_currency = Txt(amt);
					}
				} else if (!have_tax && (inv.currency.empty() || cur.empty() || cur == inv.currency)) {
					t.tax = Txt(amt);
					have_tax = true;
				} else if (!have_tax) {
					Warn("/cac:TaxTotal/cbc:TaxAmount", "tax total currency matches neither document nor tax currency");
				}
			}
			if (in_tax_cur) {
				continue; // the BT-111 total carries no breakdown rows
			}
			for (auto *st : CacAll(tt, "TaxSubtotal")) {
				auto *tc = Cac(st, "TaxCategory");
				if (tc && !Vat(tc, "/cac:TaxTotal/cac:TaxSubtotal/cac:TaxCategory")) {
					continue;
				}
				VatBreakdown v;
				v.taxable = Dec(st, "TaxableAmount", "/cac:TaxTotal/cac:TaxSubtotal");
				v.tax = Dec(st, "TaxAmount", "/cac:TaxTotal/cac:TaxSubtotal");
				if (tc) {
					v.category = Cbc(tc, "ID");
					v.rate = Cbc(tc, "Percent");
					v.exemption_reason = Cbc(tc, "TaxExemptionReason");
					v.exemption_code = Cbc(tc, "TaxExemptionReasonCode");
				}
				inv.vat_breakdown.push_back(std::move(v));
			}
		}
		if (auto *m = Cac(&root_, "LegalMonetaryTotal")) {
			const std::string l = "/cac:LegalMonetaryTotal";
			t.line_net = Dec(m, "LineExtensionAmount", l);
			t.tax_exclusive = Dec(m, "TaxExclusiveAmount", l);
			t.tax_inclusive = Dec(m, "TaxInclusiveAmount", l);
			t.allowances = Dec(m, "AllowanceTotalAmount", l);
			t.charges = Dec(m, "ChargeTotalAmount", l);
			t.prepaid = Dec(m, "PrepaidAmount", l);
			t.rounding = Dec(m, "PayableRoundingAmount", l);
			t.payable = Dec(m, "PayableAmount", l);
		}
	}

	// ---- lines ---------------------------------------------------------------------------
	// Appends this line, then its sub-lines (depth first), to `out`.
	void LineOf(const XmlNode *ln, const std::string &loc, const std::string &parent_id, std::vector<InvoiceLine> &out) {
		if (cancel_ && (out.size() & 0xFF) == 0) {
			cancel_->CheckCancel();
		}
		InvoiceLine l;
		l.id = Cbc(ln, "ID");
		for (auto *nn : ln->children_named(ns::UBL_CBC, "Note")) {
			auto text = Trim(nn->text);
			if (!text.empty()) {
				l.notes.push_back({"", text});
			}
		}
		const XmlNode *q = CbcN(ln, credit_ ? "CreditedQuantity" : "InvoicedQuantity");
		if (!q) {
			q = CbcN(ln, credit_ ? "InvoicedQuantity" : "CreditedQuantity");
		}
		l.quantity = Txt(q); // a bad quantity is reported by the SQL layer (map.value at lines[i].quantity)
		l.unit = Attr(q, "unitCode");
		l.net_amount = Dec(ln, "LineExtensionAmount", loc);
		l.purchase_order_line_reference = Cbc(Cac(ln, "OrderLineReference"), "LineID");
		l.purchase_order_reference = Cbc(Cac(Cac(ln, "OrderLineReference"), "OrderReference"), "ID");
		l.despatch_advice_reference = Cbc(Cac(Cac(ln, "DespatchLineReference"), "DocumentReference"), "ID");
		l.buyer_accounting_reference = Cbc(ln, "AccountingCost");
		for (auto *ref : CacAll(ln, "DocumentReference")) {
			if (Cbc(ref, "DocumentTypeCode") != "130") {
				continue;
			}
			if (l.invoiced_object.id.empty()) {
				l.invoiced_object = {Attr(CbcN(ref, "ID"), "schemeID"), Cbc(ref, "ID")};
			} else {
				Once(l.invoiced_object.id, Cbc(ref, "ID"), "line object identifier (BT-128)", loc + "/cac:DocumentReference/cbc:ID");
			}
		}
		if (auto *ip = Cac(ln, "InvoicePeriod")) {
			l.period_start = Date(ip, "StartDate", loc + "/cac:InvoicePeriod");
			l.period_end = Date(ip, "EndDate", loc + "/cac:InvoicePeriod");
		}
		l.parent_line_id = parent_id;
		if (auto *pr = Cac(ln, "Price")) {
			l.price.net = Dec(pr, "PriceAmount", loc + "/cac:Price");
			auto *bq = CbcN(pr, "BaseQuantity");
			l.price.base_quantity = Txt(bq);
			l.price.base_unit = Attr(bq, "unitCode");
			if (auto *pac = Cac(pr, "AllowanceCharge")) {
				l.price.gross = Dec(pac, "BaseAmount", loc + "/cac:Price/cac:AllowanceCharge");
				l.price.discount = Dec(pac, "Amount", loc + "/cac:Price/cac:AllowanceCharge");
			}
		}
		if (auto *it = Cac(ln, "Item")) {
			ItemOf(it, l, loc);
		}
		for (auto *ac : CacAll(ln, "AllowanceCharge")) {
			l.allowances_charges.push_back(AllowanceChargeOf(ac, loc + "/cac:AllowanceCharge"));
		}

		size_t idx = out.size();
		out.push_back(std::move(l));
		size_t n = 0;
		for (const char *nm : {"SubInvoiceLine", "SubCreditNoteLine"}) {
			for (auto *sl : CacAll(ln, nm)) {
				n++;
				LineOf(sl, loc + "/cac:" + nm + "[" + std::to_string(n) + "]", out[idx].id, out);
			}
		}
	}

	void ItemOf(const XmlNode *it, InvoiceLine &l, const std::string &loc) {
		auto &i = l.item;
		i.name = Cbc(it, "Name");
		i.description = Cbc(it, "Description");
		i.seller_item_id = Cbc(Cac(it, "SellersItemIdentification"), "ID");
		i.buyer_item_id = Cbc(Cac(it, "BuyersItemIdentification"), "ID");
		if (auto *si = Cac(it, "StandardItemIdentification")) {
			auto *idn = CbcN(si, "ID");
			i.standard_id = {Attr(idn, "schemeID"), Txt(idn)};
		}
		i.origin_country = Cbc(Cac(it, "OriginCountry"), "IdentificationCode");
		for (auto *cc : CacAll(it, "CommodityClassification")) {
			auto *code = CbcN(cc, "ItemClassificationCode");
			if (code && !Txt(code).empty()) {
				i.classifications.push_back({Attr(code, "listID"), Attr(code, "listVersionID"), Txt(code)});
			}
		}
		for (auto *ap : CacAll(it, "AdditionalItemProperty")) {
			i.attributes.push_back({Cbc(ap, "Name"), Cbc(ap, "Value")});
		}
		auto *tc = Cac(it, "ClassifiedTaxCategory");
		if (tc && Vat(tc, loc + "/cac:Item/cac:ClassifiedTaxCategory")) {
			l.vat.category = Cbc(tc, "ID");
			l.vat.rate = Cbc(tc, "Percent");
		}
	}

	// ---- attachments (BG-24) ---------------------------------------------------------------
	void AttachmentOf(const XmlNode *ref, Invoice &inv) {
		auto type = Cbc(ref, "DocumentTypeCode");
		if (type == "130") { // invoiced object identifier (BT-18), not a document
			if (inv.invoiced_object.id.empty()) {
				inv.invoiced_object = {Attr(CbcN(ref, "ID"), "schemeID"), Cbc(ref, "ID")};
			} else {
				Once(inv.invoiced_object.id, Cbc(ref, "ID"), "invoiced object identifier (BT-18)", "/cac:AdditionalDocumentReference/cbc:ID");
			}
			return;
		}
		if (credit_ && type == "50") { // BT-11: a credit note has no cac:ProjectReference
			Once(inv.project_reference, Cbc(ref, "ID"), "project reference (BT-11)", "/cac:AdditionalDocumentReference/cbc:ID");
			return;
		}
		Attachment a;
		a.id = Cbc(ref, "ID");
		a.description = Cbc(ref, "DocumentDescription");
		if (auto *at = Cac(ref, "Attachment")) {
			if (auto *emb = CbcN(at, "EmbeddedDocumentBinaryObject")) {
				a.mime = Attr(emb, "mimeCode");
				a.filename = Attr(emb, "filename");
				if (!DecodeBase64(emb->text, a.content)) {
					a.content.clear();
					Warn("/cac:AdditionalDocumentReference/cac:Attachment/cbc:EmbeddedDocumentBinaryObject",
					     "attachment content is not valid base64", "map.base64");
				}
			}
			a.uri = Cbc(Cac(at, "ExternalReference"), "URI");
		}
		if (a.id.empty() && a.description.empty() && a.uri.empty() && a.content.empty()) {
			return;
		}
		inv.attachments.push_back(std::move(a));
	}
};

} // namespace

Invoice MapUblInvoice(const XmlDocument &doc, std::vector<Diagnostic> &warnings, const ParseContext *cancel) {
	const auto &r = doc.root;
	bool invoice = r.ns == ns::UBL_INVOICE && r.name == "Invoice";
	bool credit = r.ns == ns::UBL_CREDITNOTE && r.name == "CreditNote";
	if (!invoice && !credit) {
		Diagnostic d;
		d.kind = DiagKind::Mapping;
		d.severity = Severity::Error;
		d.location = "/" + r.name;
		d.rule = "map.root";
		d.message = "document root is not a UBL 2.1 Invoice or CreditNote";
		throw EdiError(std::move(d));
	}
	return Mapper(r, warnings, credit, cancel).Run();
}

} // namespace edi
