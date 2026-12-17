// ZUGFeRD 1.0 (rsm:CrossIndustryDocument, ADR 0009 decision 11): the CII reader's dialect.
// Every expected value below was read by hand from the committed akretion fixture's XML text; the element path
// is quoted next to it. Nothing is taken from the mapper.

#include "catch.hpp"
#include "edi_core.hpp"
#include "edi_detect.hpp"
#include "edi_document.hpp"
#include "edi_map.hpp"
#include "edi_xml.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

using namespace edi;
namespace fs = std::filesystem;

namespace {

const std::string FX = "test/data/committed/akretion/xml/";

std::string Slurp(const std::string &path) {
	std::ifstream f(path, std::ios::binary);
	REQUIRE(f.good());
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

Invoice MapString(const std::string &xml, std::vector<Diagnostic> &w) {
	ParseContext ctx;
	auto doc = ParseXml(ByteView(xml), ctx);
	return MapCiiInvoice(doc, w);
}

Invoice MapFile(const std::string &name, std::vector<Diagnostic> &w) {
	return MapString(Slurp(FX + name), w);
}

Detection DetectFile(const std::string &name) {
	auto xml = Slurp(FX + name);
	ParseContext ctx;
	return DetectXml(ParseXml(ByteView(xml), ctx));
}

void ReplaceOnce(std::string &s, const std::string &from, const std::string &to) {
	auto at = s.find(from);
	REQUIRE(at != std::string::npos);
	s.replace(at, from.size(), to);
}

bool HasRule(const std::vector<Diagnostic> &w, const std::string &rule) {
	return std::any_of(w.begin(), w.end(), [&](const Diagnostic &d) { return d.rule == rule; });
}

} // namespace

TEST_CASE("ZUGFeRD 1.0 detection: format, version, profile", "[zugferd1][detect]") {
	// rsm:SpecifiedExchangedDocumentContext/ram:GuidelineSpecifiedDocumentContextParameter/ram:ID
	auto d = DetectFile("zugferd-basic.xml"); // ...:1p0:basic
	CHECK(d.format == "zugferd");
	CHECK(d.version == "1.0");
	CHECK(d.profile == "BASIC");
	CHECK(d.document_class == "invoice");
	CHECK(d.specification_id == "urn:ferd:CrossIndustryDocument:invoice:1p0:basic");
	d = DetectFile("zugferd-comfort.xml"); // ...:1p0:comfort
	CHECK(d.format == "zugferd");
	CHECK(d.version == "1.0");
	CHECK(d.profile == "COMFORT");
	d = DetectFile("zugferd-extended.xml"); // ...:1p0:extended
	CHECK(d.format == "zugferd");
	CHECK(d.version == "1.0");
	CHECK(d.profile == "EXTENDED");
}

TEST_CASE("ZUGFeRD 1.0 BASIC maps (zugferd-basic.xml)", "[zugferd1][map]") {
	std::vector<Diagnostic> w;
	auto inv = MapFile("zugferd-basic.xml", w);
	CHECK(w.empty());
	// rsm:SpecifiedExchangedDocumentContext/.../ram:ID
	CHECK(inv.specification_id == "urn:ferd:CrossIndustryDocument:invoice:1p0:basic");
	// rsm:HeaderExchangedDocument/ram:ID, ram:TypeCode, ram:IssueDateTime (format 102)
	CHECK(inv.number == "471102");
	CHECK(inv.type_code == "380");
	CHECK(inv.issue_date == "2013-03-05");
	// ...ApplicableSupplyChainTradeSettlement/ram:InvoiceCurrencyCode, ram:PaymentReference
	CHECK(inv.currency == "EUR");
	CHECK(inv.payment.reference == "2013-471102");
	// ...ApplicableSupplyChainTradeAgreement/ram:SellerTradeParty
	CHECK(inv.seller.name == "Lieferant GmbH");
	CHECK(inv.seller.vat_id == "DE123456789");        // SpecifiedTaxRegistration/ram:ID schemeID="VA"
	CHECK(inv.seller.tax_number == "201/113/40209");  // schemeID="FC"
	CHECK(inv.seller.address.postcode == "80333");
	CHECK(inv.seller.address.city == "München");
	CHECK(inv.seller.address.country == "DE");
	CHECK(inv.buyer.name == "Kunden AG Mitte");        // ram:BuyerTradeParty/ram:Name
	CHECK(inv.buyer.vat_id.empty());                   // no SpecifiedTaxRegistration in BASIC
	CHECK(inv.buyer.address.lines == std::vector<std::string> {"Hans Muster", "Kundenstraße 15"});
	// ...ApplicableSupplyChainTradeDelivery/ram:ActualDeliverySupplyChainEvent/ram:OccurrenceDateTime
	CHECK(inv.delivery.date == "2013-03-05");
	// ram:SpecifiedTradeSettlementPaymentMeans
	REQUIRE(inv.payment.accounts.size() == 1);
	CHECK(inv.payment.accounts[0].iban == "DE08700901001234567890");
	CHECK(inv.payment.accounts[0].bic == "GENODEF1M04");
	// three ram:IncludedNote under HeaderExchangedDocument
	CHECK(inv.notes.size() == 3);
	// ram:ApplicableTradeTax: ApplicablePercent is the rate
	REQUIRE(inv.vat_breakdown.size() == 1);
	CHECK(inv.vat_breakdown[0].tax == "37.62");
	CHECK(inv.vat_breakdown[0].taxable == "198.00");
	CHECK(inv.vat_breakdown[0].rate == "19.00");
	CHECK(inv.vat_breakdown[0].category.empty()); // BASIC has no CategoryCode
	// ram:SpecifiedTradeSettlementMonetarySummation (header)
	CHECK(inv.totals.line_net == "198.00");
	CHECK(inv.totals.charges == "0.00");
	CHECK(inv.totals.allowances == "0.00");
	CHECK(inv.totals.tax_exclusive == "198.00");
	CHECK(inv.totals.tax == "37.62");
	CHECK(inv.totals.tax_inclusive == "235.62");
	CHECK(inv.totals.payable.empty()); // BASIC has no DuePayableAmount; nothing is derived
	// one ram:IncludedSupplyChainTradeLineItem
	REQUIRE(inv.lines.size() == 1);
	CHECK(inv.lines[0].quantity == "20.0000");                 // SpecifiedSupplyChainTradeDelivery/ram:BilledQuantity
	CHECK(inv.lines[0].unit == "C62");                         // @unitCode
	CHECK(inv.lines[0].net_amount == "198.00");                // SpecifiedSupplyChainTradeSettlement/SpecifiedTradeSettlementMonetarySummation/LineTotalAmount
	CHECK(inv.lines[0].item.seller_item_id == "TB100A4");      // SpecifiedTradeProduct/ram:SellerAssignedID
	CHECK(inv.lines[0].item.standard_id.id == "4012345001235"); // ram:GlobalID
	CHECK(inv.lines[0].item.standard_id.scheme == "0160");
}

TEST_CASE("ZUGFeRD 1.0 COMFORT maps (zugferd-comfort.xml)", "[zugferd1][map]") {
	std::vector<Diagnostic> w;
	auto inv = MapFile("zugferd-comfort.xml", w);
	CHECK(w.empty());
	CHECK(inv.specification_id == "urn:ferd:CrossIndustryDocument:invoice:1p0:comfort");
	CHECK(inv.number == "471102");
	CHECK(inv.issue_date == "2013-03-05");
	CHECK(inv.currency == "EUR");
	CHECK(inv.seller.name == "Lieferant GmbH");
	CHECK(inv.seller.vat_id == "DE123456789");
	REQUIRE(inv.seller.ids.size() == 1);                       // SellerTradeParty/ram:GlobalID schemeID="0088"
	CHECK(inv.seller.ids[0].id == "4000001123452");
	CHECK(inv.seller.ids[0].scheme == "0088");
	CHECK(inv.buyer.name == "Kunden AG Mitte");
	CHECK(inv.buyer.contact.name == "Hans Muster");            // BuyerTradeParty/DefinedTradeContact/PersonName
	REQUIRE(inv.buyer.ids.size() == 2);                        // ram:ID GE2020211, ram:GlobalID 4000001987658
	CHECK(inv.buyer.ids[0].id == "GE2020211");
	CHECK(inv.payment.means_code == "31");                     // SpecifiedTradeSettlementPaymentMeans/ram:TypeCode
	CHECK(inv.payment.means_text == "Überweisung");            // ram:Information
	CHECK(inv.due_date == "2013-04-04");                       // SpecifiedTradePaymentTerms/ram:DueDateDateTime
	CHECK(inv.payment.terms ==
	      "Zahlbar innerhalb 30 Tagen netto bis 04.04.2013, 3% Skonto innerhalb 10 Tagen bis 15.03.2013");
	REQUIRE(inv.notes.size() == 2);
	CHECK(inv.notes[1].subject_code == "REG");                 // second IncludedNote/ram:SubjectCode
	REQUIRE(inv.vat_breakdown.size() == 2);
	CHECK(inv.vat_breakdown[0].category == "S");
	CHECK(inv.vat_breakdown[0].rate == "7.00");
	CHECK(inv.vat_breakdown[0].taxable == "275.00");
	CHECK(inv.vat_breakdown[0].tax == "19.25");
	CHECK(inv.vat_breakdown[1].rate == "19.00");
	CHECK(inv.vat_breakdown[1].taxable == "198.00");
	CHECK(inv.vat_breakdown[1].tax == "37.62");
	CHECK(inv.totals.line_net == "473.00");
	CHECK(inv.totals.tax == "56.87");
	CHECK(inv.totals.tax_inclusive == "529.87");
	CHECK(inv.totals.prepaid == "0.00");
	CHECK(inv.totals.payable == "529.87"); // DuePayableAmount
	REQUIRE(inv.lines.size() == 2);
	CHECK(inv.lines[0].id == "1");                              // AssociatedDocumentLineDocument/ram:LineID
	CHECK(inv.lines[0].item.name == "Trennblätter A4");
	CHECK(inv.lines[0].quantity == "20.0000");
	CHECK(inv.lines[0].unit == "C62");
	CHECK(inv.lines[0].net_amount == "198.00");
	CHECK(inv.lines[0].price.net == "9.9000");                  // SpecifiedSupplyChainTradeAgreement/NetPriceProductTradePrice/ChargeAmount
	CHECK(inv.lines[0].price.gross == "9.9000");
	CHECK(inv.lines[0].vat.category == "S");                    // line ApplicableTradeTax
	CHECK(inv.lines[0].vat.rate == "19.00");                    // ApplicablePercent
	CHECK(inv.lines[1].id == "2");
	CHECK(inv.lines[1].item.name == "Joghurt Banane");
	CHECK(inv.lines[1].quantity == "50.0000");
	CHECK(inv.lines[1].net_amount == "275.00");
	CHECK(inv.lines[1].vat.rate == "7.00");
}

TEST_CASE("ZUGFeRD 1.0 EXTENDED maps (zugferd-extended.xml)", "[zugferd1][map]") {
	std::vector<Diagnostic> w;
	auto inv = MapFile("zugferd-extended.xml", w);
	CHECK(inv.specification_id == "urn:ferd:CrossIndustryDocument:invoice:1p0:extended");
	CHECK(inv.number == "KR87654321012");
	CHECK(inv.issue_date == "2013-10-06");
	CHECK(inv.currency == "EUR");
	CHECK(inv.seller.name == "MUSTERLIEFERANT GMBH");
	CHECK(inv.seller.vat_id.empty());                          // only schemeID="FC"
	CHECK(inv.seller.tax_number == "5133081508159");
	CHECK(inv.seller.contact.phone == "+49 932 431 500");      // TelephoneUniversalCommunication/CompleteNumber
	CHECK(inv.seller.contact.email == "max.mustermann@musterlieferant.de");
	CHECK(inv.buyer.name == "MUSTER-KUNDE GMBH");
	CHECK(inv.delivery.party.name == "MUSTER-MARKT");          // ShipToTradeParty
	CHECK(inv.delivery.date == "2013-09-30");
	CHECK(inv.period_end == "2013-09-30");                     // header BillingSpecifiedPeriod/EndDateTime
	CHECK(inv.notes.size() == 3);
	CHECK(inv.notes[0].subject_code == "AAK");

	// referenced documents: ram:ID is the reference
	CHECK(inv.contract_reference == "V88456789");              // ContractReferencedDocument/ram:ID
	CHECK(inv.despatch_advice_reference == "L87654321012");    // DeliveryNoteReferencedDocument/ram:ID
	// AdditionalReferencedDocument/ram:TypeCode VN (UNTDID 1153: sales order number), ram:ID A777123
	CHECK(inv.sales_order_reference == "A777123");
	CHECK(inv.purchase_order_reference.empty());
	CHECK(!HasRule(w, "map.not_carried"));

	CHECK(inv.buyer_accounting_reference == "4430-MG-100");    // ReceivableSpecifiedTradeAccountingAccount/ram:ID
	REQUIRE(inv.other_parties.size() == 1);                    // InvoiceeTradeParty
	CHECK(inv.other_parties[0].role == "IV");
	CHECK(inv.other_parties[0].party.name == "MUSTER-KUNDE GMBH");
	CHECK(inv.payment.terms == "Skontovereinbarung: 2% bei Zahlung innerhalb 10 Tagen nach Rechnungsdatum");

	// header SpecifiedTradeAllowanceCharge (ChargeIndicator false) and SpecifiedLogisticsServiceCharge as a charge
	REQUIRE(inv.allowances_charges.size() == 2);
	CHECK(!inv.allowances_charges[0].is_charge);
	CHECK(inv.allowances_charges[0].amount == "-21.55");
	CHECK(inv.allowances_charges[0].base_amount == "1077.60");
	CHECK(inv.allowances_charges[0].reason_code == "EAB");
	CHECK(inv.allowances_charges[0].reason == "Skonto sofort");
	CHECK(inv.allowances_charges[0].vat_category == "S");
	CHECK(inv.allowances_charges[0].vat_rate == "19.00");      // CategoryTradeTax/ApplicablePercent
	CHECK(inv.allowances_charges[1].is_charge);                // SpecifiedLogisticsServiceCharge
	CHECK(inv.allowances_charges[1].reason == "Transportkosten: Frachbetrag"); // ram:Description
	CHECK(inv.allowances_charges[1].amount == "15.00");        // ram:AppliedAmount
	CHECK(inv.allowances_charges[1].vat_category == "S");      // AppliedTradeTax
	CHECK(inv.allowances_charges[1].vat_rate == "19.00");

	REQUIRE(inv.vat_breakdown.size() == 1);
	CHECK(inv.vat_breakdown[0].tax == "200.65");
	CHECK(inv.vat_breakdown[0].taxable == "1056.05");
	CHECK(inv.vat_breakdown[0].rate == "19.00");
	CHECK(inv.vat_breakdown[0].category == "S");
	CHECK(inv.totals.line_net == "1062.60");
	CHECK(inv.totals.charges == "15.00");
	CHECK(inv.totals.allowances == "21.55");
	CHECK(inv.totals.tax_exclusive == "1056.05");
	CHECK(inv.totals.tax == "200.65");
	CHECK(inv.totals.tax_inclusive == "1256.70");
	CHECK(inv.totals.payable == "1256.70");

	// six ram:IncludedSupplyChainTradeLineItem; the first carries only a note
	REQUIRE(inv.lines.size() == 6);
	CHECK(inv.lines[0].notes.size() == 1);
	CHECK(inv.lines[0].quantity.empty());
	CHECK(inv.lines[1].item.name == "Wirkarbeit HT");
	CHECK(inv.lines[1].item.seller_item_id == "WA997");
	CHECK(inv.lines[1].quantity == "10000.0000");
	CHECK(inv.lines[1].unit == "KWH");
	CHECK(inv.lines[1].price.net == "0.0520");
	CHECK(inv.lines[1].net_amount == "520.00");
	CHECK(inv.lines[1].item.attributes.size() == 1);           // ApplicableProductCharacteristic
	CHECK(inv.lines[3].unit == "HUR");
	CHECK(inv.lines[3].quantity == "27.5000");
	CHECK(inv.lines[3].price.net == "10.5000");
	CHECK(inv.lines[3].price.gross == "15.0000");
	CHECK(inv.lines[3].price.discount == "4.5000");            // GrossPrice/AppliedTradeAllowanceCharge/ActualAmount
	CHECK(inv.lines[3].net_amount == "288.75");
	CHECK(inv.lines[3].item.buyer_item_id == "K6521");
	// line SpecifiedTradeAccountingAccount/ram:ID (renamed to ReceivableSpecified... in D16B)
	CHECK(inv.lines[3].buyer_accounting_reference == "5465-8876");
	CHECK(inv.lines[4].purchase_order_reference == "B61006152350010"); // line BuyerOrderReferencedDocument/ram:ID
	CHECK(inv.lines[4].despatch_advice_reference == "L87654321011");   // line DeliveryNoteReferencedDocument/ram:ID
	CHECK(inv.lines[4].quantity == "3500.0000");
	CHECK(inv.lines[4].net_amount == "36.75");
	CHECK(inv.lines[5].net_amount == "12.10");
	CHECK(inv.lines[5].buyer_accounting_reference == "4430-MG-002");
}

TEST_CASE("ZUGFeRD 1.0 reference documents: qualifiers and ISO dates", "[zugferd1][map]") {
	auto xml = Slurp(FX + "zugferd-basic.xml");
	// ON: purchase order number; CT: a qualifier with no field, kept in raw and reported
	ReplaceOnce(xml, "</ram:BuyerTradeParty>",
	            "</ram:BuyerTradeParty><ram:AdditionalReferencedDocument><ram:TypeCode>ON</ram:TypeCode>"
	            "<ram:ID>PO-9</ram:ID></ram:AdditionalReferencedDocument>"
	            "<ram:AdditionalReferencedDocument><ram:TypeCode>CT</ram:TypeCode><ram:ID>X1</ram:ID>"
	            "</ram:AdditionalReferencedDocument>");
	// InvoiceReferencedDocument: ram:ID and a plain-text ram:IssueDateTime
	ReplaceOnce(xml, "<ram:InvoiceCurrencyCode>EUR</ram:InvoiceCurrencyCode>",
	            "<ram:InvoiceCurrencyCode>EUR</ram:InvoiceCurrencyCode><ram:InvoiceReferencedDocument>"
	            "<ram:IssueDateTime>2014-04-02T00:00:00</ram:IssueDateTime><ram:ID>RE-1</ram:ID>"
	            "</ram:InvoiceReferencedDocument>");
	std::vector<Diagnostic> w;
	auto inv = MapString(xml, w);
	CHECK(inv.purchase_order_reference == "PO-9");
	CHECK(inv.sales_order_reference.empty());
	CHECK(HasRule(w, "map.not_carried"));
	REQUIRE(inv.preceding_invoices.size() == 1);
	CHECK(inv.preceding_invoices[0].number == "RE-1");
	CHECK(inv.preceding_invoices[0].issue_date == "2014-04-02");
}

TEST_CASE("CII D16B names are not read in a ZUGFeRD 1.0 document, and the other way round", "[zugferd1][map]") {
	// the rename is per dialect: a D16B element under the 1.0 root is not found
	auto xml = Slurp(FX + "zugferd-comfort.xml");
	ReplaceOnce(xml, "<ram:ApplicablePercent>7.00</ram:ApplicablePercent>",
	            "<ram:RateApplicablePercent>7.00</ram:RateApplicablePercent>");
	std::vector<Diagnostic> w;
	auto inv = MapString(xml, w);
	REQUIRE(inv.vat_breakdown.size() == 2);
	CHECK(inv.vat_breakdown[0].rate.empty());
	CHECK(inv.vat_breakdown[1].rate == "19.00");
	// the unknown root in a foreign namespace is still map.root
	std::string other = "<rsm:CrossIndustryDocument xmlns:rsm=\"urn:example:other\"/>";
	try {
		MapString(other, w);
		FAIL("expected map.root");
	} catch (EdiError &e) {
		CHECK(e.diag.rule == "map.root");
	}
}

TEST_CASE("ZUGFeRD 1.0 through ParseDocuments", "[zugferd1][document]") {
	auto bytes = Slurp(FX + "zugferd-comfort.xml");
	ParseContext ctx;
	auto docs = ParseDocuments(ByteView(bytes), ctx, ParseOptions());
	REQUIRE(docs.size() == 1);
	CHECK(docs[0].detection.format == "zugferd");
	CHECK(docs[0].detection.version == "1.0");
	CHECK(docs[0].detection.profile == "COMFORT");
	REQUIRE(docs[0].invoice);
	CHECK(docs[0].invoice->number == "471102");
	CHECK(docs[0].document_json.find("\"payable\":\"529.87\"") != std::string::npos);
	CHECK(docs[0].warnings.empty());
	CHECK(!docs[0].raw_json.empty());
}

TEST_CASE("ZUGFeRD 1.0 corpus PDFs are read (fetched, skipped when absent)", "[zugferd1][corpus]") {
	const std::string dir = "test/data/external/corpus-zf1";
	if (!fs::exists(dir)) {
		WARN("test/data/external/corpus-zf1 absent: run make fixtures");
		return;
	}
	// Two Mustang files (RE-20140519_499, RE-20140522_501) carry a pre-release draft, rsm:Invoice in
	// urn:un:unece:uncefact:data:standard:CBFBUY:5, not ZUGFeRD 1.0 (rsm:CrossIndustryDocument): detected as unknown.
	const std::vector<std::string> draft = {"20140519_499", "20140522_501"};
	size_t n = 0, drafts = 0;
	for (auto &e : fs::recursive_directory_iterator(dir)) {
		if (!e.is_regular_file() || e.path().extension() != ".pdf")
			continue;
		n++;
		INFO(e.path().string());
		auto bytes = Slurp(e.path().string());
		ParseContext ctx;
		auto docs = ParseDocuments(ByteView(bytes), ctx, ParseOptions());
		REQUIRE(docs.size() == 1);
		const std::string name = e.path().filename().string();
		if (std::any_of(draft.begin(), draft.end(), [&](const std::string &d) { return name.find(d) != std::string::npos; })) {
			drafts++;
			CHECK(docs[0].detection.format == "unknown");
			CHECK(!docs[0].invoice);
			continue;
		}
		CHECK(docs[0].detection.format == "zugferd");
		CHECK(docs[0].detection.version == "1.0");
		REQUIRE(docs[0].invoice);
		CHECK(!docs[0].invoice->number.empty());
		CHECK(!docs[0].invoice->seller.name.empty());
		CHECK(!docs[0].invoice->totals.tax_inclusive.empty());
		CHECK(!docs[0].invoice->lines.empty());
	}
	CHECK(n == 21);
	CHECK(drafts == 2);
}

TEST_CASE("ZUGFeRD 1.0 diagnostics name the elements the file has", "[zugferd1][map]") {
	// 1. header AdditionalReferencedDocument with a qualifier that has no field
	auto xml = Slurp(FX + "zugferd-basic.xml");
	ReplaceOnce(xml, "</ram:BuyerTradeParty>",
	            "</ram:BuyerTradeParty><ram:AdditionalReferencedDocument><ram:TypeCode>CT</ram:TypeCode>"
	            "<ram:ID>X1</ram:ID></ram:AdditionalReferencedDocument>");
	std::vector<Diagnostic> w;
	MapString(xml, w);
	REQUIRE(w.size() == 1);
	CHECK(w[0].location == "/rsm:CrossIndustryDocument/rsm:SpecifiedSupplyChainTradeTransaction/"
	                       "ram:ApplicableSupplyChainTradeAgreement/ram:AdditionalReferencedDocument");

	// 2. a tax other than VAT in the header (ApplicableSupplyChainTradeSettlement) and in a line
	//    (IncludedSupplyChainTradeLineItem / SpecifiedSupplyChainTradeSettlement)
	xml = Slurp(FX + "zugferd-comfort.xml");
	ReplaceOnce(xml, "<ram:TypeCode>VAT</ram:TypeCode>", "<ram:TypeCode>ZZZ</ram:TypeCode>");
	auto line = xml.find("<ram:SpecifiedSupplyChainTradeSettlement>");
	REQUIRE(line != std::string::npos);
	auto vat = xml.find("<ram:TypeCode>VAT</ram:TypeCode>", line);
	REQUIRE(vat != std::string::npos);
	xml.replace(vat, std::string("<ram:TypeCode>VAT</ram:TypeCode>").size(), "<ram:TypeCode>ZZZ</ram:TypeCode>");
	w.clear();
	MapString(xml, w);
	std::vector<std::string> where;
	for (auto &d : w)
		if (d.rule == "map.other_tax")
			where.push_back(d.location);
	REQUIRE(!where.empty());
	CHECK(where[0] == "/rsm:CrossIndustryDocument/rsm:SpecifiedSupplyChainTradeTransaction/"
	                  "ram:ApplicableSupplyChainTradeSettlement/ram:ApplicableTradeTax/ram:TypeCode");
	CHECK(std::find(where.begin(), where.end(),
	                "/rsm:CrossIndustryDocument/rsm:SpecifiedSupplyChainTradeTransaction/"
	                "ram:IncludedSupplyChainTradeLineItem[1]/ram:SpecifiedSupplyChainTradeSettlement/"
	                "ram:ApplicableTradeTax/ram:TypeCode") != where.end());
}
