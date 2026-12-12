// CII (UN/CEFACT CrossIndustryInvoice) -> canonical EN 16931 invoice.
// ZUGFeRD 2.x / Factur-X (MINIMUM .. EXTENDED) and XRechnung CII.

#include "edi_map.hpp"

#include <cctype>
#include <unordered_map>

namespace edi {
namespace {

// ---------------------------------------------------------------------------
// Null-safe cursor over the XML tree. A V with a null node answers "" / empty.
// ---------------------------------------------------------------------------
struct V {
	const XmlNode *n = nullptr;
	V() = default;
	explicit V(const XmlNode *node) : n(node) {}

	explicit operator bool() const { return n != nullptr; }

	V in(const char *ns_uri, const char *local) const { return V(n ? n->child(ns_uri, local) : nullptr); }
	V ram(const char *local) const { return in(ns::CII_RAM, local); }
	V rsm(const char *local) const { return in(ns::CII_RSM, local); }
	V udt(const char *local) const { return in(ns::CII_UDT, local); }
	//! Child by local name in any namespace (udt:DateTimeString vs qdt:DateTimeString).
	V any(const char *local) const {
		if (n)
			for (auto &c : n->children)
				if (c.name == local)
					return V(&c);
		return V();
	}
	std::vector<V> all_ram(const char *local) const {
		std::vector<V> out;
		if (n)
			for (auto *c : n->children_named(ns::CII_RAM, local))
				out.push_back(V(c));
		return out;
	}
	V ram(std::initializer_list<const char *> steps) const {
		V cur = *this;
		for (auto *s : steps)
			cur = cur.ram(s);
		return cur;
	}
	std::string text() const;
	std::string attr(const char *name) const {
		if (!n)
			return std::string();
		auto *a = n->attr(name);
		return a ? Trim(*a) : std::string();
	}
	static std::string Trim(const std::string &s) {
		size_t b = 0, e = s.size();
		while (b < e && std::isspace(static_cast<unsigned char>(s[b])))
			b++;
		while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])))
			e--;
		return s.substr(b, e - b);
	}
};

std::string V::text() const {
	return n ? Trim(n->text) : std::string();
}

struct Ctx {
	std::vector<Diagnostic> &warnings;
	void Warn(const std::string &location, const char *rule, const std::string &message) {
		Diagnostic d;
		d.kind = DiagKind::Mapping;
		d.severity = Severity::Warning;
		d.location = location;
		d.rule = rule;
		d.message = message;
		warnings.push_back(std::move(d));
	}
	void Once(std::string &field, const std::string &value, const char *name, const std::string &path) {
		if (!TakeOnce(field, value))
			Warn(path, "map.repeated", std::string(name) + REPEATED);
	}
	//! scheme and identifier belong together: the first identifier with its own scheme is kept
	void Object(SchemeId &field, const SchemeId &value, const char *name, const std::string &path) {
		if (field.id.empty())
			field = value;
		else
			Once(field.id, value.id, name, path);
	}
	bool Vat(const std::string &type, const std::string &path) {
		if (IsVat(type))
			return true;
		Warn(path, "map.other_tax", "'" + type + "'" + OTHER_TAX);
		return false;
	}
};

// ---------------------------------------------------------------------------
// Dates: format 102 (YYYYMMDD) -> YYYY-MM-DD. Anything else: empty + warning.
// `holder` is the element containing the DateTimeString child.
// ---------------------------------------------------------------------------
bool AllDigits(const std::string &s) {
	if (s.empty())
		return false;
	for (char c : s)
		if (c < '0' || c > '9')
			return false;
	return true;
}

std::string ParseDate(V holder, const std::string &location, Ctx &ctx) {
	if (!holder)
		return std::string();
	V dts = holder.any("DateTimeString");
	if (!dts) {
		dts = holder.any("DateString"); // udt:DateType (ram:TaxPointDate)
	}
	if (dts) {
		std::string val = dts.text();
		if (val.empty())
			return std::string();
		std::string fmt = dts.attr("format");
		if (fmt == "102" && val.size() == 8 && AllDigits(val)) {
			int month = std::stoi(val.substr(4, 2)), day = std::stoi(val.substr(6, 2));
			if (month >= 1 && month <= 12 && day >= 1 && day <= 31)
				return val.substr(0, 4) + "-" + val.substr(4, 2) + "-" + val.substr(6, 2);
		}
		// Not a 102 date (YYYYMMDD) we can convert: keep the source text; the SQL layer reports it once, at
		// the column (map.value), and read_document's document shows what was there.
		return val;
	}
	V dt = holder.any("DateTime"); // udt:DateTime, ISO 8601
	if (dt) {
		std::string val = dt.text();
		if (val.empty())
			return std::string();
		if (val.size() >= 10 && val[4] == '-' && val[7] == '-' && AllDigits(val.substr(0, 4)) &&
		    AllDigits(val.substr(5, 2)) && AllDigits(val.substr(8, 2)))
			return val.substr(0, 10);
		return val;
	}
	return std::string();
}

// ---------------------------------------------------------------------------
// Parties, addresses, allowances/charges
// ---------------------------------------------------------------------------
Party MapParty(V p) {
	Party party;
	if (!p)
		return party;
	party.name = p.ram("Name").text();
	V legal = p.ram("SpecifiedLegalOrganization");
	party.trading_name = legal.ram("TradingBusinessName").text();
	party.legal_id.id = legal.ram("ID").text();
	party.legal_id.scheme = legal.ram("ID").attr("schemeID");
	for (auto &c : p.n->children) {
		if (c.ns != ns::CII_RAM)
			continue;
		if (c.name == "ID") {
			std::string id = V(&c).text();
			if (!id.empty())
				party.ids.push_back({V(&c).attr("schemeID"), id});
		} else if (c.name == "GlobalID") {
			std::string id = V(&c).text();
			if (!id.empty())
				party.ids.push_back({V(&c).attr("schemeID"), id});
		}
	}
	for (auto reg : p.all_ram("SpecifiedTaxRegistration")) {
		V id = reg.ram("ID");
		std::string scheme = id.attr("schemeID");
		if (scheme == "VA" && party.vat_id.empty())
			party.vat_id = id.text();
		else if (scheme == "FC" && party.tax_number.empty())
			party.tax_number = id.text();
	}
	party.legal_info = p.ram("Description").text();
	V uri = p.ram({"URIUniversalCommunication", "URIID"});
	party.electronic_address.id = uri.text();
	party.electronic_address.scheme = uri.attr("schemeID");
	V addr = p.ram("PostalTradeAddress");
	if (addr) {
		for (auto *l : {"LineOne", "LineTwo", "LineThree"}) {
			std::string t = addr.ram(l).text();
			if (!t.empty())
				party.address.lines.push_back(t);
		}
		party.address.city = addr.ram("CityName").text();
		party.address.postcode = addr.ram("PostcodeCode").text();
		party.address.subdivision = addr.ram("CountrySubDivisionName").text();
		party.address.country = addr.ram("CountryID").text();
	}
	V contact = p.ram("DefinedTradeContact");
	if (contact) {
		party.contact.name = contact.ram("PersonName").text();
		if (party.contact.name.empty())
			party.contact.name = contact.ram("DepartmentName").text();
		party.contact.phone = contact.ram({"TelephoneUniversalCommunication", "CompleteNumber"}).text();
		party.contact.email = contact.ram({"EmailURIUniversalCommunication", "URIID"}).text();
	}
	return party;
}

AllowanceCharge MapAllowanceCharge(V ac, const std::string &loc, Ctx &ctx) {
	AllowanceCharge out;
	std::string ind = ac.ram("ChargeIndicator").udt("Indicator").text();
	out.is_charge = (ind == "true" || ind == "1");
	out.amount = ac.ram("ActualAmount").text();
	out.base_amount = ac.ram("BasisAmount").text();
	out.percent = ac.ram("CalculationPercent").text();
	out.reason = ac.ram("Reason").text();
	out.reason_code = ac.ram("ReasonCode").text();
	V tax = ac.ram("CategoryTradeTax");
	if (ctx.Vat(tax.ram("TypeCode").text(), loc + "/ram:CategoryTradeTax/ram:TypeCode")) {
		out.vat_category = tax.ram("CategoryCode").text();
		out.vat_rate = tax.ram("RateApplicablePercent").text();
	}
	return out;
}

void MapPeriod(V period, const std::string &location, Ctx &ctx, std::string &start, std::string &end) {
	if (!period)
		return;
	start = ParseDate(period.ram("StartDateTime"), location + "/ram:StartDateTime", ctx);
	end = ParseDate(period.ram("EndDateTime"), location + "/ram:EndDateTime", ctx);
}

//! BT-16: the despatch advice. EXTENDED invoices usually name the delivery note instead, its paper form.
std::string DeliveryNote(V delivery) {
	auto id = delivery.ram({"DespatchAdviceReferencedDocument", "IssuerAssignedID"}).text();
	return id.empty() ? delivery.ram({"DeliveryNoteReferencedDocument", "IssuerAssignedID"}).text() : id;
}

std::vector<Note> MapNotes(V holder) {
	std::vector<Note> notes;
	for (auto note : holder.all_ram("IncludedNote")) {
		Note n;
		n.subject_code = note.ram("SubjectCode").text();
		n.text = note.ram("Content").text();
		if (!n.subject_code.empty() || !n.text.empty())
			notes.push_back(std::move(n));
	}
	return notes;
}

// ---------------------------------------------------------------------------
// Lines
// ---------------------------------------------------------------------------
InvoiceLine MapLine(V li, const std::string &loc, Ctx &ctx) {
	InvoiceLine line;
	V doc = li.ram("AssociatedDocumentLineDocument");
	line.id = doc.ram("LineID").text();
	line.parent_line_id = doc.ram("ParentLineID").text();
	line.notes = MapNotes(doc);

	V prod = li.ram("SpecifiedTradeProduct");
	line.item.name = prod.ram("Name").text();
	line.item.description = prod.ram("Description").text();
	line.item.seller_item_id = prod.ram("SellerAssignedID").text();
	line.item.buyer_item_id = prod.ram("BuyerAssignedID").text();
	line.item.standard_id.id = prod.ram("GlobalID").text();
	line.item.standard_id.scheme = prod.ram("GlobalID").attr("schemeID");
	line.item.origin_country = prod.ram({"OriginTradeCountry", "ID"}).text();
	for (auto cl : prod.all_ram("DesignatedProductClassification")) {
		V code = cl.ram("ClassCode");
		if (!code.text().empty())
			line.item.classifications.push_back({code.attr("listID"), code.attr("listVersionID"), code.text()});
	}
	for (auto ch : prod.all_ram("ApplicableProductCharacteristic"))
		line.item.attributes.push_back({ch.ram("Description").text(), ch.ram("Value").text()});

	V agr = li.ram("SpecifiedLineTradeAgreement");
	line.purchase_order_reference = agr.ram({"BuyerOrderReferencedDocument", "IssuerAssignedID"}).text();
	line.despatch_advice_reference = DeliveryNote(li.ram("SpecifiedLineTradeDelivery"));
	line.purchase_order_line_reference = agr.ram({"BuyerOrderReferencedDocument", "LineID"}).text();
	V net = agr.ram("NetPriceProductTradePrice");
	V gross = agr.ram("GrossPriceProductTradePrice");
	line.price.net = net.ram("ChargeAmount").text();
	line.price.gross = gross.ram("ChargeAmount").text();
	line.price.discount = gross.ram({"AppliedTradeAllowanceCharge", "ActualAmount"}).text();
	V bq = net.ram("BasisQuantity");
	if (!bq)
		bq = gross.ram("BasisQuantity");
	line.price.base_quantity = bq.text();
	line.price.base_unit = bq.attr("unitCode");

	V del = li.ram("SpecifiedLineTradeDelivery");
	line.quantity = del.ram("BilledQuantity").text();
	line.unit = del.ram("BilledQuantity").attr("unitCode");

	V st = li.ram("SpecifiedLineTradeSettlement");
	V tax = st.ram("ApplicableTradeTax");
	if (ctx.Vat(tax.ram("TypeCode").text(), loc + "/ram:SpecifiedLineTradeSettlement/ram:ApplicableTradeTax/ram:TypeCode")) {
		line.vat.category = tax.ram("CategoryCode").text();
		line.vat.rate = tax.ram("RateApplicablePercent").text();
	}
	MapPeriod(st.ram("BillingSpecifiedPeriod"),
	          loc + "/ram:SpecifiedLineTradeSettlement/ram:BillingSpecifiedPeriod", ctx, line.period_start,
	          line.period_end);
	for (auto ac : st.all_ram("SpecifiedTradeAllowanceCharge"))
		line.allowances_charges.push_back(
		    MapAllowanceCharge(ac, loc + "/ram:SpecifiedLineTradeSettlement/ram:SpecifiedTradeAllowanceCharge", ctx));
	line.buyer_accounting_reference = st.ram({"ReceivableSpecifiedTradeAccountingAccount", "ID"}).text();
	for (auto ref : st.all_ram("AdditionalReferencedDocument")) {
		if (ref.ram("TypeCode").text() != "130")
			continue;
		ctx.Object(line.invoiced_object, {ref.ram("ReferenceTypeCode").text(), ref.ram("IssuerAssignedID").text()},
		           "line object identifier (BT-128)", loc + "/ram:SpecifiedLineTradeSettlement/ram:AdditionalReferencedDocument");
	}
	line.net_amount = st.ram({"SpecifiedTradeSettlementLineMonetarySummation", "LineTotalAmount"}).text();
	return line;
}

//! BT-8: CII writes UNTDID 2475, EN 16931 and UBL use UNTDID 2005. Any other code is kept as written.
std::string TaxPointCode(const std::string &code) {
	return code == "5" ? "3" : code == "29" ? "35" : code == "72" ? "432" : code;
}

const char *const ROOT = "/rsm:CrossIndustryInvoice";

} // namespace

Invoice MapCiiInvoice(const XmlDocument &doc, std::vector<Diagnostic> &warnings, const ParseContext *cancel) {
	const XmlNode &root = doc.root;
	if (root.name != "CrossIndustryInvoice" || root.ns != ns::CII_RSM) {
		Diagnostic d;
		d.kind = DiagKind::Mapping;
		d.severity = Severity::Error;
		d.location = "/";
		d.rule = "map.root";
		if (root.name == "CrossIndustryDocument" || root.ns.find("CrossIndustryDocument") != std::string::npos)
			d.message = "ZUGFeRD 1.0 (rsm:CrossIndustryDocument, urn:ferd:CrossIndustryDocument:invoice:1p0) is not "
			            "supported; expected rsm:CrossIndustryInvoice";
		else
			d.message = "root element is not rsm:CrossIndustryInvoice";
		throw EdiError(d);
	}
	Ctx ctx {warnings};
	const std::string R = ROOT;
	V rv(&root);
	Invoice inv;

	// ---- context
	V context = rv.rsm("ExchangedDocumentContext");
	inv.business_process = context.ram({"BusinessProcessSpecifiedDocumentContextParameter", "ID"}).text();
	inv.specification_id = context.ram({"GuidelineSpecifiedDocumentContextParameter", "ID"}).text();

	// ---- header: rsm:ExchangedDocument
	V ed = rv.rsm("ExchangedDocument");
	inv.number = ed.ram("ID").text();
	inv.type_code = ed.ram("TypeCode").text();
	inv.issue_date = ParseDate(ed.ram("IssueDateTime"), R + "/rsm:ExchangedDocument/ram:IssueDateTime", ctx);
	inv.notes = MapNotes(ed);


	V tx = rv.rsm("SupplyChainTradeTransaction");
	V agr = tx.ram("ApplicableHeaderTradeAgreement");
	V dlv = tx.ram("ApplicableHeaderTradeDelivery");
	V set = tx.ram("ApplicableHeaderTradeSettlement");
	const std::string TX = R + "/rsm:SupplyChainTradeTransaction";

	// ---- agreement
	inv.buyer_reference = agr.ram("BuyerReference").text();
	inv.purchase_order_reference = agr.ram({"BuyerOrderReferencedDocument", "IssuerAssignedID"}).text();
	inv.sales_order_reference = agr.ram({"SellerOrderReferencedDocument", "IssuerAssignedID"}).text();
	inv.contract_reference = agr.ram({"ContractReferencedDocument", "IssuerAssignedID"}).text();
	inv.project_reference = agr.ram({"SpecifiedProcuringProject", "ID"}).text();
	inv.seller = MapParty(agr.ram("SellerTradeParty"));
	inv.buyer = MapParty(agr.ram("BuyerTradeParty"));
	inv.tax_representative = MapParty(agr.ram("SellerTaxRepresentativeTradeParty"));

	// ---- BT-17 (type 50), BT-18 (type 130), attachments BG-24 (type 916)
	for (auto ref : agr.all_ram("AdditionalReferencedDocument")) {
		auto type = ref.ram("TypeCode").text();
		const std::string REF = TX + "/ram:ApplicableHeaderTradeAgreement/ram:AdditionalReferencedDocument";
		if (type == "50")
			ctx.Once(inv.tender_reference, ref.ram("IssuerAssignedID").text(), "tender reference (BT-17)", REF);
		if (type == "130")
			ctx.Object(inv.invoiced_object, {ref.ram("ReferenceTypeCode").text(), ref.ram("IssuerAssignedID").text()},
			           "invoiced object identifier (BT-18)", REF);
		if (type != "916")
			continue;
		Attachment a;
		a.id = ref.ram("IssuerAssignedID").text();
		a.description = ref.ram("Name").text();
		a.uri = ref.ram("URIID").text();
		V bin = ref.ram("AttachmentBinaryObject");
		if (bin) {
			a.mime = bin.attr("mimeCode");
			a.filename = bin.attr("filename");
			if (!DecodeBase64(bin.n->text, a.content)) {
				a.content.clear();
				ctx.Warn(TX + "/ram:ApplicableHeaderTradeAgreement/ram:AdditionalReferencedDocument/"
				              "ram:AttachmentBinaryObject",
				         "map.base64", "attachment content is not valid base64");
			}
		}
		inv.attachments.push_back(std::move(a));
	}

	// ---- delivery
	inv.delivery.party = MapParty(dlv.ram("ShipToTradeParty"));
	inv.delivery.date = ParseDate(dlv.ram({"ActualDeliverySupplyChainEvent", "OccurrenceDateTime"}),
	                              TX + "/ram:ApplicableHeaderTradeDelivery/ram:ActualDeliverySupplyChainEvent/"
	                                   "ram:OccurrenceDateTime",
	                              ctx);

	inv.despatch_advice_reference = DeliveryNote(dlv);
	inv.receiving_advice_reference = dlv.ram({"ReceivingAdviceReferencedDocument", "IssuerAssignedID"}).text();

	// ---- settlement
	const std::string SET = TX + "/ram:ApplicableHeaderTradeSettlement";
	inv.currency = set.ram("InvoiceCurrencyCode").text();
	inv.tax_currency = set.ram("TaxCurrencyCode").text();
	inv.buyer_accounting_reference = set.ram({"ReceivableSpecifiedTradeAccountingAccount", "ID"}).text();
	inv.payee = MapParty(set.ram("PayeeTradeParty"));
	// UNTDID 3035: II issuer of the invoice, IV invoice recipient, PR payer
	for (auto &r : {std::make_pair("InvoicerTradeParty", "II"), std::make_pair("InvoiceeTradeParty", "IV"),
	                std::make_pair("PayerTradeParty", "PR")}) {
		for (auto p : set.all_ram(r.first)) {
			inv.other_parties.push_back({r.second, MapParty(p)});
		}
	}
	MapPeriod(set.ram("BillingSpecifiedPeriod"), SET + "/ram:BillingSpecifiedPeriod", ctx, inv.period_start,
	          inv.period_end);

	for (auto ref : set.all_ram("InvoiceReferencedDocument")) {
		PrecedingInvoice p;
		p.number = ref.ram("IssuerAssignedID").text();
		p.issue_date = ParseDate(ref.ram("FormattedIssueDateTime"),
		                         SET + "/ram:InvoiceReferencedDocument/ram:FormattedIssueDateTime", ctx);
		if (!p.number.empty() || !p.issue_date.empty())
			inv.preceding_invoices.push_back(p);
	}

	// payment terms (due date, text, mandate)
	// BT-9 is the net due date: a term carrying ApplicableTradePaymentDiscountTerms (EXTENDED
	// Skonto) dates the discount deadline instead, so prefer a term without one.
	std::string discount_due, net_dates;
	bool dates_differ = false;
	for (auto terms : set.all_ram("SpecifiedTradePaymentTerms")) {
		std::string due = ParseDate(terms.ram("DueDateDateTime"),
		                            SET + "/ram:SpecifiedTradePaymentTerms/ram:DueDateDateTime", ctx);
		if (!terms.ram("ApplicableTradePaymentDiscountTerms")) {
			if (inv.due_date.empty())
				inv.due_date = due;
			if (!due.empty() && net_dates.find(due) == std::string::npos) {
				dates_differ = !net_dates.empty();
				net_dates += (net_dates.empty() ? "" : ", ") + due;
			}
		} else if (discount_due.empty())
			discount_due = due;
		std::string d = terms.ram("Description").text();
		if (!d.empty()) {
			if (!inv.payment.terms.empty())
				inv.payment.terms += "\n";
			inv.payment.terms += d;
		}
		ctx.Once(inv.payment.mandate_reference, terms.ram("DirectDebitMandateID").text(), "mandate reference (BT-89)",
		         SET + "/ram:SpecifiedTradePaymentTerms/ram:DirectDebitMandateID");
	}
	if (dates_differ)
		ctx.Warn(SET + "/ram:SpecifiedTradePaymentTerms/ram:DueDateDateTime", "map.due_date",
		         "the payment terms name different dates (" + net_dates +
		             "), e.g. a cash discount or instalments; the first is kept, see payment.terms");
	if (inv.due_date.empty() && !discount_due.empty()) {
		inv.due_date = discount_due;
		ctx.Warn(SET + "/ram:SpecifiedTradePaymentTerms/ram:DueDateDateTime", "map.due_date",
		         "the only payment term with a date also grants a cash discount: " + discount_due +
		             " may be the discount deadline rather than the due date; see payment.terms");
	}
	inv.payment.reference = set.ram("PaymentReference").text();
	inv.payment.creditor_id = set.ram("CreditorReferenceID").text();
	for (auto pm : set.all_ram("SpecifiedTradeSettlementPaymentMeans")) {
		const std::string PM = SET + "/ram:SpecifiedTradeSettlementPaymentMeans";
		ctx.Once(inv.payment.means_code, pm.ram("TypeCode").text(), "payment means code (BT-81)", PM + "/ram:TypeCode");
		ctx.Once(inv.payment.means_text, pm.ram("Information").text(), "payment means text (BT-82)", PM + "/ram:Information");
		V acct = pm.ram("PayeePartyCreditorFinancialAccount");
		PaymentAccount a;
		a.iban = acct.ram("IBANID").text();
		a.account_number = acct.ram("ProprietaryID").text();
		a.name = acct.ram("AccountName").text();
		a.bic = pm.ram({"PayeeSpecifiedCreditorFinancialInstitution", "BICID"}).text();
		if (!a.iban.empty() || !a.account_number.empty() || !a.name.empty() || !a.bic.empty())
			inv.payment.accounts.push_back(a);
		V card = pm.ram("ApplicableTradeSettlementFinancialCard");
		if (card) {
			const std::string CARD = PM + "/ram:ApplicableTradeSettlementFinancialCard";
			std::string pan = card.ram("ID").text();
			if (MaskCardNumber(pan))
				ctx.Warn(CARD + "/ram:ID", "map.card_number", FULL_CARD_NUMBER);
			ctx.Once(inv.payment.card_number, pan, "card number (BT-87)", CARD + "/ram:ID");
			ctx.Once(inv.payment.card_holder, card.ram("CardholderName").text(), "card holder (BT-88)", CARD + "/ram:CardholderName");
		}
		ctx.Once(inv.payment.debtor_account, pm.ram({"PayerPartyDebtorFinancialAccount", "IBANID"}).text(), "debited account (BT-91)", PM + "/ram:PayerPartyDebtorFinancialAccount/ram:IBANID");
	}

	for (auto ac : set.all_ram("SpecifiedTradeAllowanceCharge"))
		inv.allowances_charges.push_back(MapAllowanceCharge(ac, SET + "/ram:SpecifiedTradeAllowanceCharge", ctx));

	for (auto t : set.all_ram("ApplicableTradeTax")) {
		if (!ctx.Vat(t.ram("TypeCode").text(), SET + "/ram:ApplicableTradeTax/ram:TypeCode"))
			continue;
		VatBreakdown b;
		b.category = t.ram("CategoryCode").text();
		b.rate = t.ram("RateApplicablePercent").text();
		b.taxable = t.ram("BasisAmount").text();
		b.tax = t.ram("CalculatedAmount").text();
		b.exemption_reason = t.ram("ExemptionReason").text();
		b.exemption_code = t.ram("ExemptionReasonCode").text();
		inv.vat_breakdown.push_back(b);
		// BT-7 and BT-8 are one value per invoice; CII repeats them in each breakdown row
		const std::string VAT = SET + "/ram:ApplicableTradeTax";
		ctx.Once(inv.tax_point_date, ParseDate(t.ram("TaxPointDate"), VAT + "/ram:TaxPointDate", ctx), "tax point date (BT-7)",
		         VAT + "/ram:TaxPointDate");
		ctx.Once(inv.tax_point_code, TaxPointCode(t.ram("DueDateTypeCode").text()), "tax point code (BT-8)",
		         VAT + "/ram:DueDateTypeCode");
	}

	V sum = set.ram("SpecifiedTradeSettlementHeaderMonetarySummation");
	Totals &T = inv.totals;
	T.line_net = sum.ram("LineTotalAmount").text();
	T.allowances = sum.ram("AllowanceTotalAmount").text();
	T.charges = sum.ram("ChargeTotalAmount").text();
	T.tax_exclusive = sum.ram("TaxBasisTotalAmount").text();
	T.tax_inclusive = sum.ram("GrandTotalAmount").text();
	T.prepaid = sum.ram("TotalPrepaidAmount").text();
	T.rounding = sum.ram("RoundingAmount").text();
	T.payable = sum.ram("DuePayableAmount").text();
	std::vector<V> others;
	for (auto tt : sum.all_ram("TaxTotalAmount")) {
		std::string cur = tt.attr("currencyID");
		if (cur.empty() || cur == inv.currency) {
			if (T.tax.empty())
				T.tax = tt.text();
		} else
			others.push_back(tt);
	}
	for (auto tt : others) {
		if (T.tax.empty() && inv.currency.empty())
			T.tax = tt.text();
		else if (!inv.tax_currency.empty() && tt.attr("currencyID") != inv.tax_currency)
			ctx.Warn(SET + "/ram:SpecifiedTradeSettlementHeaderMonetarySummation/ram:TaxTotalAmount", "map.value",
			         "tax total in " + tt.attr("currencyID") + " matches neither the invoice currency nor the tax currency " +
			             inv.tax_currency);
		else if (T.tax_in_tax_currency.empty())
			T.tax_in_tax_currency = tt.text();
	}

	// ---- lines (order kept; a child may precede its parent)
	int idx = 0;
	for (auto li : tx.all_ram("IncludedSupplyChainTradeLineItem")) {
		idx++;
		if (cancel && (idx & 0xFF) == 0) {
			cancel->CheckCancel();
		}
		inv.lines.push_back(MapLine(li, TX + "/ram:IncludedSupplyChainTradeLineItem[" + std::to_string(idx) + "]", ctx));
	}
	return inv;
}

} // namespace edi
