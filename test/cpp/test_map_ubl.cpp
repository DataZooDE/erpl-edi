#include "catch.hpp"
#include "edi_core.hpp"
#include "edi_map.hpp"
#include "edi_xml.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

using namespace edi;
namespace fs = std::filesystem;

namespace {

std::string SlurpUbl(const std::string &path) {
	std::ifstream f(path, std::ios::binary);
	REQUIRE(f.good());
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

Invoice MapFile(const std::string &path, std::vector<Diagnostic> *warn = nullptr) {
	auto bytes = SlurpUbl(path);
	ParseContext ctx;
	auto doc = ParseXml(ByteView(bytes), ctx);
	std::vector<Diagnostic> local;
	return MapUblInvoice(doc, warn ? *warn : local);
}

Invoice MapString(const std::string &xml, std::vector<Diagnostic> *warn = nullptr) {
	ParseContext ctx;
	auto doc = ParseXml(ByteView(xml), ctx);
	std::vector<Diagnostic> local;
	return MapUblInvoice(doc, warn ? *warn : local);
}

const std::string KOSIT = "test/data/committed/kosit/";
const std::string PEPPOL = "test/data/external/peppol-billing/";

const InvoiceLine *FindLine(const Invoice &inv, const std::string &id) {
	for (auto &l : inv.lines) {
		if (l.id == id) {
			return &l;
		}
	}
	return nullptr;
}

std::vector<std::string> UblFixtures() {
	std::vector<std::string> out;
	auto add_dir = [&](const std::string &dir, const std::string &suffix) {
		for (auto &e : fs::directory_iterator(dir)) {
			auto p = e.path().string();
			if (p.size() >= suffix.size() && p.compare(p.size() - suffix.size(), suffix.size(), suffix) == 0) {
				out.push_back(p);
			}
		}
	};
	add_dir("test/data/committed/kosit/standard", "_ubl.xml");
	add_dir("test/data/committed/kosit/extension", "_ubl.xml");
	add_dir("test/data/committed/corpus/UBL", ".ubl.xml");
	out.push_back("test/data/committed/akretion/xml/ubl-21-en16931.xml");
	out.push_back("test/data/committed/akretion/xml/ubl-21-extended-ctc-fr.xml");
	for (auto &e : fs::directory_iterator("test/data/external/peppol-billing")) {
		auto name = e.path().filename().string();
		if (e.path().extension() == ".xml") {
			out.push_back(e.path().string());
		}
	}
	std::sort(out.begin(), out.end());
	return out;
}

} // namespace

TEST_CASE("UBL: XRechnung 01.01a header, parties, payment, VAT, totals, lines", "[ubl][map]") {
	std::vector<Diagnostic> w;
	auto inv = MapFile(KOSIT + "standard/01.01a-INVOICE_ubl.xml", &w);
	// /ubl:Invoice/cbc:ID, IssueDate, InvoiceTypeCode, DocumentCurrencyCode, BuyerReference
	CHECK(inv.number == "123456XX");
	CHECK(inv.issue_date == "2016-04-04");
	CHECK(inv.type_code == "380");
	CHECK(inv.currency == "EUR");
	CHECK(inv.buyer_reference == "04011000-12345-03");
	CHECK(inv.due_date.empty());
	// cbc:Note "#ADU#Es gelten ..." -> subject ADU
	REQUIRE(inv.notes.size() == 1);
	CHECK(inv.notes[0].subject_code == "ADU");
	CHECK(inv.notes[0].text == "Es gelten unsere Allgem. Gesch\xC3\xA4" "ftsbedingungen, die Sie unter [\xE2\x80\xA6] finden.");
	// AccountingSupplierParty/Party
	auto &s = inv.seller;
	CHECK(s.name == "[Seller name]");                    // PartyLegalEntity/RegistrationName
	CHECK(s.trading_name == "[Seller trading name]");    // PartyName/Name
	CHECK(s.vat_id == "DE 123456789");                   // PartyTaxScheme[VAT]/CompanyID
	CHECK(s.electronic_address.scheme == "EM");          // EndpointID/@schemeID
	CHECK(s.electronic_address.id == "seller@email.de");
	CHECK(s.legal_id.id == "[HRA-Eintrag]");            // PartyLegalEntity/CompanyID
	CHECK(s.legal_id.scheme.empty());
	REQUIRE(s.address.lines.size() == 1);
	CHECK(s.address.lines[0] == "[Seller address line 1]");
	CHECK(s.address.city == "[Seller city]");
	CHECK(s.address.postcode == "12345");
	CHECK(s.address.country == "DE");
	CHECK(s.contact.name == "nicht vorhanden");
	CHECK(s.contact.phone == "+49 1234-5678");
	CHECK(s.contact.email == "seller@email.de");
	// AccountingCustomerParty/Party
	CHECK(inv.buyer.name == "[Buyer name]");
	CHECK(inv.buyer.trading_name.empty());
	CHECK(inv.buyer.electronic_address.id == "buyer@info.de");
	REQUIRE(inv.buyer.ids.size() == 1);
	CHECK(inv.buyer.ids[0].id == "[Buyer identifier]");
	CHECK(inv.buyer.address.country == "DE");
	// PaymentMeans / PaymentTerms
	CHECK(inv.payment.means_code == "58");
	REQUIRE(inv.payment.accounts.size() == 1);
	CHECK(inv.payment.accounts[0].iban == "DE79000000001234567890");
	CHECK(inv.payment.terms == "Zahlbar sofort ohne Abzug.");
	// TaxTotal/TaxSubtotal
	REQUIRE(inv.vat_breakdown.size() == 1);
	CHECK(inv.vat_breakdown[0].category == "S");
	CHECK(inv.vat_breakdown[0].rate == "7");
	CHECK(inv.vat_breakdown[0].taxable == "314.86");
	CHECK(inv.vat_breakdown[0].tax == "22.04");
	// LegalMonetaryTotal
	CHECK(inv.totals.line_net == "314.86");
	CHECK(inv.totals.tax_exclusive == "314.86");
	CHECK(inv.totals.tax == "22.04");
	CHECK(inv.totals.tax_inclusive == "336.9");
	CHECK(inv.totals.payable == "336.9");
	CHECK(inv.totals.allowances.empty());
	CHECK(inv.totals.prepaid.empty());
	// lines
	REQUIRE(inv.lines.size() == 2);
	auto &l = inv.lines[0];
	CHECK(l.id == "Zeitschrift [...]");
	CHECK(l.notes[0].text.substr(0, 31) == "Die letzte Lieferung im Rahmen ");
	CHECK(l.quantity == "1");
	CHECK(l.unit == "XPP");
	CHECK(l.net_amount == "288.79");
	CHECK(l.purchase_order_line_reference == "6171175.1");
	CHECK(l.period_start == "2016-01-01");
	CHECK(l.period_end == "2016-12-31");
	CHECK(l.price.net == "288.79");
	CHECK(l.vat.category == "S");
	CHECK(l.vat.rate == "7");
	CHECK(l.item.name == "Zeitschrift [...]");
	CHECK(l.item.description == "Zeitschrift Inland");
	CHECK(l.item.seller_item_id == "246");
	REQUIRE(l.item.classifications.size() == 1);
	CHECK(l.item.classifications[0].scheme == "IB");
	CHECK(l.item.classifications[0].id == "0721-880X");
	CHECK(inv.lines[1].id == "Porto + Versandkosten");
	CHECK(inv.lines[1].net_amount == "26.07");
	CHECK(w.empty());
}

TEST_CASE("UBL and CII agree on 01.01a", "[ubl][map]") {
	auto inv = MapFile(KOSIT + "standard/01.01a-INVOICE_ubl.xml");
	// Read by hand from 01.01a-INVOICE_uncefact.xml:
	// ExchangedDocument/ram:ID = 123456XX; IssueDateTime 20160404 (format 102);
	// InvoiceCurrencyCode = EUR; DuePayableAmount = 336.9; two IncludedSupplyChainTradeLineItem.
	CHECK(inv.number == "123456XX");
	CHECK(inv.issue_date == "2016-04-04");
	CHECK(inv.currency == "EUR");
	CHECK(inv.totals.payable == "336.9");
	CHECK(inv.lines.size() == 2);
}

TEST_CASE("UBL: Peppol base-example", "[ubl][map]") {
	auto inv = MapFile(PEPPOL + "base-example.xml");
	CHECK(inv.number == "Snippet1");
	CHECK(inv.issue_date == "2017-11-13");
	CHECK(inv.due_date == "2017-12-01");
	CHECK(inv.type_code == "380");
	CHECK(inv.currency == "EUR");
	CHECK(inv.tax_currency.empty());
	CHECK(inv.buyer_reference == "0150abc");
	CHECK(inv.notes.empty());
	// Seller
	auto &s = inv.seller;
	CHECK(s.electronic_address.scheme == "0088");
	CHECK(s.electronic_address.id == "9482348239846");
	REQUIRE(s.ids.size() == 1);
	CHECK(s.ids[0].id == "99887766");
	CHECK(s.ids[0].scheme.empty());
	CHECK(s.trading_name == "SupplierTradingName Ltd.");
	CHECK(s.name == "SupplierOfficialName Ltd");
	REQUIRE(s.address.lines.size() == 2);
	CHECK(s.address.lines[0] == "Main street 1");
	CHECK(s.address.lines[1] == "Postbox 123");
	CHECK(s.address.city == "London");
	CHECK(s.address.postcode == "GB 123 EW");
	CHECK(s.address.country == "GB");
	CHECK(s.vat_id == "GB1232434");
	CHECK(s.legal_id.id == "GB983294");
	// Buyer
	auto &b = inv.buyer;
	CHECK(b.electronic_address.scheme == "0002");
	CHECK(b.electronic_address.id == "FR23342");
	REQUIRE(b.ids.size() == 1);
	CHECK(b.ids[0].scheme == "0002");
	CHECK(b.ids[0].id == "FR23342");
	CHECK(b.trading_name == "BuyerTradingName AS");
	CHECK(b.name == "Buyer Official Name");
	CHECK(b.vat_id == "SE4598375937");
	CHECK(b.legal_id.scheme == "0183");
	CHECK(b.legal_id.id == "39937423947");
	CHECK(b.contact.name == "Lisa Johnson");
	CHECK(b.contact.phone == "23434234");
	CHECK(b.contact.email == "lj@buyer.se");
	CHECK(b.address.country == "SE");
	// Delivery
	CHECK(inv.delivery.date == "2017-11-01");
	CHECK(inv.delivery.party.name == "Delivery party Name");
	REQUIRE(inv.delivery.party.address.lines.size() == 2);
	CHECK(inv.delivery.party.address.lines[0] == "Delivery street 2");
	CHECK(inv.delivery.party.address.lines[1] == "Building 56");
	CHECK(inv.delivery.party.address.city == "Stockholm");
	CHECK(inv.delivery.party.address.postcode == "21234");
	CHECK(inv.delivery.party.address.country == "SE");
	// Payment
	CHECK(inv.payment.means_code == "30");
	CHECK(inv.payment.reference == "Snippet1");
	REQUIRE(inv.payment.accounts.size() == 1);
	CHECK(inv.payment.accounts[0].account_number == "IBAN32423940");
	CHECK(inv.payment.accounts[0].name == "AccountName");
	CHECK(inv.payment.accounts[0].bic == "BIC324098");
	CHECK(inv.payment.terms == "Payment within 10 days, 2% discount");
	// Document charge
	REQUIRE(inv.allowances_charges.size() == 1);
	CHECK(inv.allowances_charges[0].is_charge);
	CHECK(inv.allowances_charges[0].amount == "25");
	CHECK(inv.allowances_charges[0].reason == "Insurance");
	CHECK(inv.allowances_charges[0].vat_category == "S");
	CHECK(inv.allowances_charges[0].vat_rate == "25.0");
	// VAT + totals
	REQUIRE(inv.vat_breakdown.size() == 1);
	CHECK(inv.vat_breakdown[0].taxable == "1325");
	CHECK(inv.vat_breakdown[0].tax == "331.25");
	CHECK(inv.vat_breakdown[0].rate == "25.0");
	CHECK(inv.totals.line_net == "1300");
	CHECK(inv.totals.charges == "25");
	CHECK(inv.totals.tax_exclusive == "1325");
	CHECK(inv.totals.tax == "331.25");
	CHECK(inv.totals.tax_inclusive == "1656.25");
	CHECK(inv.totals.payable == "1656.25");
	// Lines
	REQUIRE(inv.lines.size() == 2);
	auto &l1 = inv.lines[0];
	CHECK(l1.id == "1");
	CHECK(l1.quantity == "7");
	CHECK(l1.unit == "DAY");
	CHECK(l1.net_amount == "2800");
	CHECK(l1.purchase_order_line_reference == "123");
	CHECK(l1.price.net == "400");
	CHECK(l1.item.name == "item name");
	CHECK(l1.item.description == "Description of item");
	CHECK(l1.item.standard_id.scheme == "0088");
	CHECK(l1.item.standard_id.id == "5790000435968");
	CHECK(l1.item.origin_country == "NO");
	REQUIRE(l1.item.classifications.size() == 1);
	CHECK(l1.item.classifications[0].scheme == "SRV");
	CHECK(l1.item.classifications[0].id == "09348023");
	CHECK(l1.vat.category == "S");
	CHECK(l1.vat.rate == "25.0");
	CHECK(inv.lines[1].quantity == "-3");
	CHECK(inv.lines[1].net_amount == "-1500");
	CHECK(inv.lines[1].price.net == "500");
}

TEST_CASE("UBL: Peppol credit note correction", "[ubl][map]") {
	auto inv = MapFile(PEPPOL + "base-creditnote-correction.xml");
	// root CreditNote; cbc:CreditNoteTypeCode 381; BillingReference/InvoiceDocumentReference/ID Snippet1
	CHECK(inv.type_code == "381");
	CHECK(inv.number == "Snippet1");
	CHECK(inv.issue_date == "2017-11-13");
	REQUIRE(inv.preceding_invoices.size() == 1);
	CHECK(inv.preceding_invoices[0].number == "Snippet1");
	CHECK(inv.preceding_invoices[0].issue_date.empty());
	REQUIRE(inv.notes.size() == 1);
	CHECK(inv.notes[0].subject_code.empty());
	CHECK(inv.notes[0].text == "Please note we have a new phone number: 22 22 22 22");
	REQUIRE(inv.lines.size() == 2);
	// CreditNoteLine/CreditedQuantity
	CHECK(inv.lines[0].quantity == "7");
	CHECK(inv.lines[0].unit == "DAY");
	CHECK(inv.lines[0].net_amount == "2800");
	CHECK(inv.lines[1].quantity == "-3");
	CHECK(inv.lines[1].net_amount == "-1500");
}

TEST_CASE("UBL: Peppol Allowance-example", "[ubl][map]") {
	auto inv = MapFile(PEPPOL + "Allowance-example.xml");
	CHECK(inv.tax_currency == "SEK");           // TaxCurrencyCode
	CHECK(inv.contract_reference == "framework no 1");
	// Delivery/DeliveryLocation/Address/CountrySubentity
	CHECK(inv.delivery.party.address.subdivision == "S\xC3\xB6" "dermalm");
	CHECK(inv.buyer.address.subdivision == "S\xC3\xB6" "dermalm");
	REQUIRE(inv.notes.size() == 1);
	CHECK(inv.notes[0].subject_code.empty());
	CHECK(inv.notes[0].text == "Please note we have a new phone number: 22 22 22 22");
	// Delivery location address: street, additional, AddressLine/Line
	REQUIRE(inv.delivery.party.address.lines.size() == 3);
	CHECK(inv.delivery.party.address.lines[2] == "Gate 15");
	// InvoicePeriod
	// Document level: charge 200 (20% of 1000, CG Cleaning), allowance 200 (95 Discount)
	REQUIRE(inv.allowances_charges.size() == 2);
	auto &c = inv.allowances_charges[0];
	CHECK(c.is_charge);
	CHECK(c.reason_code == "CG");
	CHECK(c.reason == "Cleaning");
	CHECK(c.percent == "20");
	CHECK(c.amount == "200");
	CHECK(c.base_amount == "1000");
	CHECK(c.vat_category == "S");
	CHECK(c.vat_rate == "25");
	auto &a = inv.allowances_charges[1];
	CHECK_FALSE(a.is_charge);
	CHECK(a.reason_code == "95");
	CHECK(a.reason == "Discount");
	CHECK(a.amount == "200");
	CHECK(a.base_amount.empty());
	CHECK(a.percent.empty());
	// VAT rows: S 25 taxable 4900.0 tax 1225; E 0 taxable 1000.0 tax 0 reason
	REQUIRE(inv.vat_breakdown.size() == 2);
	CHECK(inv.vat_breakdown[0].taxable == "4900.0");
	CHECK(inv.vat_breakdown[0].tax == "1225");
	CHECK(inv.vat_breakdown[1].category == "E");
	CHECK(inv.vat_breakdown[1].rate == "0");
	CHECK(inv.vat_breakdown[1].exemption_reason == "Reason for tax exempt");
	// Totals: TaxTotal in EUR 1225.00; in SEK 9324.00
	CHECK(inv.totals.tax == "1225.00");
	CHECK(inv.totals.tax_in_tax_currency == "9324.00");
	CHECK(inv.totals.allowances == "200");
	CHECK(inv.totals.charges == "200");
	CHECK(inv.totals.prepaid == "1000");
	CHECK(inv.totals.payable == "6125.00");
	// Line 1: charge 1 (1% of 100), allowance 101; price 410 gross 450 base qty 1 C62
	auto *l1 = FindLine(inv, "1");
	REQUIRE(l1);
	CHECK(l1->notes[0].text == "Testing note on line level");
	REQUIRE(l1->allowances_charges.size() == 2);
	CHECK(l1->allowances_charges[0].is_charge);
	CHECK(l1->allowances_charges[0].reason == "Cleaning");
	CHECK(l1->allowances_charges[0].reason_code == "CG");
	CHECK(l1->allowances_charges[0].percent == "1");
	CHECK(l1->allowances_charges[0].amount == "1");
	CHECK(l1->allowances_charges[0].base_amount == "100");
	CHECK_FALSE(l1->allowances_charges[1].is_charge);
	CHECK(l1->allowances_charges[1].reason == "Discount");
	CHECK(l1->allowances_charges[1].amount == "101");
	CHECK(l1->price.net == "410");
	CHECK(l1->price.gross == "450");
	CHECK(l1->price.base_quantity == "1");
	CHECK(l1->price.base_unit == "C62");
	CHECK(l1->item.seller_item_id == "97iugug876");
	// Line 2: base quantity 2, period, additional item property, vat E 0.0
	auto *l2 = FindLine(inv, "2");
	REQUIRE(l2);
	CHECK(l2->price.base_quantity == "2");
	CHECK(l2->price.gross.empty());
	CHECK(l2->period_start == "2017-12-01");
	CHECK(l2->period_end == "2017-12-05");
	CHECK(l2->purchase_order_line_reference == "124");
	CHECK(l2->vat.category == "E");
	CHECK(l2->vat.rate == "0.0");
	REQUIRE(l2->item.attributes.size() == 1);
	CHECK(l2->item.attributes[0].name == "AdditionalItemName");
	CHECK(l2->item.attributes[0].value == "AdditionalItemValue");
	// invoice period
	CHECK(inv.period_start == "2017-12-01");
	CHECK(inv.period_end == "2017-12-31");
	// AdditionalDocumentReference: DR35141 is an invoiced-object id (type 130), ts12345 is a document with a URI
	REQUIRE(inv.attachments.size() == 1);
	CHECK(inv.attachments[0].id == "ts12345");
	CHECK(inv.attachments[0].description == "Technical specification");
	CHECK(inv.attachments[0].uri == "www.techspec.no");
	CHECK(inv.attachments[0].content.empty());
}

TEST_CASE("UBL: SubInvoiceLine is flattened with parent links", "[ubl][map]") {
	// 04.02a: InvoiceLine 1 with SubInvoiceLine "1 1" and "1 2"
	auto inv = MapFile(KOSIT + "extension/04.02a-INVOICE_ubl.xml");
	auto *p = FindLine(inv, "1");
	REQUIRE(p);
	CHECK(p->parent_line_id.empty());
	auto *c1 = FindLine(inv, "1 1");
	auto *c2 = FindLine(inv, "1 2");
	REQUIRE(c1);
	REQUIRE(c2);
	CHECK(c1->parent_line_id == "1");
	CHECK(c1->quantity == "28");
	CHECK(c1->net_amount == "12.32");
	CHECK(c1->price.net == "0.44");
	CHECK(c1->item.name == "Hose Bernhard ws UKD");
	CHECK(c2->parent_line_id == "1");
	CHECK(c2->quantity == "35");
	CHECK(c2->net_amount == "15.40");
	CHECK(inv.lines.size() == 3);

	// 04.04a: nested: 1 -> 1.02 -> 1.02.005 ...
	auto inv2 = MapFile(KOSIT + "extension/04.04a-INVOICE_ubl.xml");
	auto *n1 = FindLine(inv2, "1.02");
	auto *n2 = FindLine(inv2, "1.02.005");
	REQUIRE(n1);
	REQUIRE(n2);
	CHECK(n1->parent_line_id == "1");
	CHECK(n2->parent_line_id == "1.02");
}

TEST_CASE("UBL: embedded attachment is base64-decoded", "[ubl][map]") {
	// 01.15a: AdditionalDocumentReference/Attachment/EmbeddedDocumentBinaryObject; the payload decodes to
	// 150128 bytes (sed | base64 -d | wc -c) and starts with %PDF-
	auto inv = MapFile(KOSIT + "standard/01.15a-INVOICE_ubl.xml");
	REQUIRE(inv.attachments.size() == 1);
	auto &a = inv.attachments[0];
	CHECK(a.id == "01_15_Anhang_01.pdf");
	CHECK(a.description == "Aufschl\xC3\xBC" "sselung der einzelnen Leistungspositionen");
	CHECK(a.mime == "application/pdf");
	CHECK(a.filename == "01_15_Anhang_01.pdf");
	CHECK(a.content.size() == 150128);
	CHECK(a.content.substr(0, 5) == "%PDF-");
	// ProjectReference/ID, OrderReference/ID, ContractDocumentReference/ID, DueDate, note "#ADU#[Invoice note]"
	CHECK(inv.project_reference == "Entwicklung System");
	CHECK(inv.purchase_order_reference == "10520");
	CHECK(inv.contract_reference == "0000000752");
	CHECK(inv.due_date == "2018-01-10");
	REQUIRE(inv.notes.size() >= 1);
	CHECK(inv.notes[0].subject_code == "ADU");
	CHECK(inv.notes[0].text == "[Invoice note]");
}

TEST_CASE("UBL: sweep over every invoice/credit note fixture", "[ubl][map][sweep]") {
	auto files = UblFixtures();
	CHECK(files.size() >= 70);
	for (auto &f : files) {
		INFO(f);
		Invoice inv;
		REQUIRE_NOTHROW(inv = MapFile(f));
		CHECK_FALSE(inv.number.empty());
		CHECK_FALSE(inv.issue_date.empty());
		CHECK_FALSE(inv.currency.empty());
		CHECK_FALSE(inv.totals.payable.empty());
	}
}

TEST_CASE("UBL: non-invoice documents are refused with map.root", "[ubl][map]") {
	// peppol-billing/sales-order-example.xml is, despite its name, a UBL Invoice (root Invoice,
	// OrderReference/ID "NA", OrderReference/SalesOrderID 123456): it maps like any invoice.
	auto so = MapFile(PEPPOL + "sales-order-example.xml");
	CHECK(so.number == "Snippet1");
	CHECK(so.purchase_order_reference == "NA");
	// Real non-invoice UBL documents: root Order / OrderResponse
	for (const char *f : {"Order_Example.xml", "OrderResponse_Example.xml"}) {
		INFO(f);
		try {
			MapFile(std::string("test/data/external/peppol-poacc/") + f);
			FAIL("expected map.root");
		} catch (EdiError &e) {
			CHECK(e.diag.rule == "map.root");
			CHECK(e.diag.kind == DiagKind::Mapping);
		}
	}
}

TEST_CASE("UBL: arithmetic report (informational)", "[ubl][report]") {
	for (auto &f : UblFixtures()) {
		std::vector<Diagnostic> warn;
		auto inv = MapFile(f, &warn);
		for (auto &d : warn) {
			std::cerr << "WARN " << f << " " << d.location << ": " << d.message << "\n";
		}
		double sum = 0;
		bool top = false;
		for (auto &l : inv.lines) {
			if (l.parent_line_id.empty()) {
				sum += std::atof(l.net_amount.c_str());
				top = true;
			}
		}
		if (top && std::abs(sum - std::atof(inv.totals.line_net.c_str())) > 0.01) {
			std::cerr << "ARITH " << f << " sum(lines)=" << sum << " line_net=" << inv.totals.line_net << "\n";
		}
	}
}

TEST_CASE("UBL: robustness", "[ubl][map][hostile]") {
	SECTION("wrong root") {
		try {
			MapString("<Foo xmlns=\"urn:x\"/>");
			FAIL("expected map.root");
		} catch (EdiError &e) {
			CHECK(e.diag.rule == "map.root");
		}
		// right local name, wrong namespace
		try {
			MapString("<Invoice xmlns=\"urn:x\"/>");
			FAIL("expected map.root");
		} catch (EdiError &e) {
			CHECK(e.diag.rule == "map.root");
		}
	}
	SECTION("empty invoice") {
		auto inv = MapString("<Invoice xmlns=\"urn:oasis:names:specification:ubl:schema:xsd:Invoice-2\"/>");
		CHECK(inv.number.empty());
		CHECK(inv.issue_date.empty());
		CHECK(inv.lines.empty());
		CHECK(inv.seller.name.empty());
		CHECK(inv.totals.payable.empty());
	}
	SECTION("empty credit note") {
		auto inv = MapString("<CreditNote xmlns=\"urn:oasis:names:specification:ubl:schema:xsd:CreditNote-2\"/>");
		CHECK(inv.lines.empty());
	}
	SECTION("junk values do not crash and are trimmed") {
		auto inv = MapString(
		    "<Invoice xmlns=\"urn:oasis:names:specification:ubl:schema:xsd:Invoice-2\" "
		    "xmlns:cbc=\"urn:oasis:names:specification:ubl:schema:xsd:CommonBasicComponents-2\" "
		    "xmlns:cac=\"urn:oasis:names:specification:ubl:schema:xsd:CommonAggregateComponents-2\">"
		    "<cbc:ID>  X1 </cbc:ID><cbc:IssueDate>not-a-date</cbc:IssueDate>"
		    "<cac:InvoiceLine><cac:Item/><cac:Price/></cac:InvoiceLine>"
		    "<cac:AdditionalDocumentReference><cac:Attachment><cbc:EmbeddedDocumentBinaryObject>!!!notbase64"
		    "</cbc:EmbeddedDocumentBinaryObject></cac:Attachment></cac:AdditionalDocumentReference>"
		    "</Invoice>");
		CHECK(inv.number == "X1");
		CHECK(inv.lines.size() == 1);
	}
}

TEST_CASE("UBL payment terms EN 16931 allows once: the first is kept and a different one warns", "[map][ubl][payment]") {
	auto invoice = [](const std::string &means) {
		return "<Invoice xmlns=\"urn:oasis:names:specification:ubl:schema:xsd:Invoice-2\" "
		       "xmlns:cac=\"urn:oasis:names:specification:ubl:schema:xsd:CommonAggregateComponents-2\" "
		       "xmlns:cbc=\"urn:oasis:names:specification:ubl:schema:xsd:CommonBasicComponents-2\"><cbc:ID>1</cbc:ID>" +
		       means + "</Invoice>";
	};
	auto means = [](const std::string &code, const std::string &ref, const std::string &account) {
		return "<cac:PaymentMeans><cbc:PaymentMeansCode>" + code + "</cbc:PaymentMeansCode><cbc:PaymentID>" + ref +
		       "</cbc:PaymentID><cac:PayeeFinancialAccount><cbc:ID>" + account +
		       "</cbc:ID></cac:PayeeFinancialAccount></cac:PaymentMeans>";
	};
	auto count = [](const std::vector<Diagnostic> &w, const std::string &rule) {
		return std::count_if(w.begin(), w.end(), [&](const Diagnostic &d) { return d.rule == rule; });
	};
	std::vector<Diagnostic> w;
	auto inv = MapString(invoice(means("58", "R1", "DE79 0000 0000 1234 5678 90") + means("58", "R1", "12345678")), &w);
	REQUIRE(inv.payment.accounts.size() == 2);
	CHECK(inv.payment.accounts[0].iban == "DE79 0000 0000 1234 5678 90");
	CHECK(inv.payment.accounts[0].account_number.empty());
	CHECK(inv.payment.accounts[1].iban.empty());
	CHECK(inv.payment.accounts[1].account_number == "12345678");
	CHECK(count(w, "map.repeated") == 0); // the same code and reference again: how UBL writes several accounts

	w.clear();
	inv = MapString(invoice(means("30", "R1", "1") + means("48", "R2", "2")), &w);
	CHECK(inv.payment.means_code == "30");
	CHECK(inv.payment.reference == "R1");
	CHECK(count(w, "map.repeated") == 2);

	auto card = [](const std::string &pan) {
		return "<cac:PaymentMeans><cbc:PaymentMeansCode>48</cbc:PaymentMeansCode><cac:CardAccount>"
		       "<cbc:PrimaryAccountNumberID>" + pan + "</cbc:PrimaryAccountNumberID></cac:CardAccount></cac:PaymentMeans>";
	};
	w.clear();
	CHECK(MapString(invoice(card("4111 1111 1111 1234")), &w).payment.card_number == "1234");
	CHECK(count(w, "map.card_number") == 1);
	w.clear();
	CHECK(MapString(invoice(card("411111******1234")), &w).payment.card_number == "411111******1234");
	CHECK(count(w, "map.card_number") == 0);
}

TEST_CASE("base64: only complete groups with proper padding", "[map][base64]") {
	std::string out;
	CHECK((DecodeBase64("TWFu", out) && out == "Man"));
	CHECK((DecodeBase64("TQ==", out) && out == "M"));
	CHECK((DecodeBase64(" TW E=\r\n", out) && out == "Ma"));
	CHECK((DecodeBase64("", out) && out.empty()));
	for (auto *bad : {"TQ=", "A", "TWF", "TQ==TQ==", "====", "T=Fu", "TW*u", "TWFuT==="}) {
		INFO(bad);
		CHECK_FALSE(DecodeBase64(bad, out));
	}
}

namespace {
long CountRule(const std::vector<Diagnostic> &w, const std::string &rule) {
	return std::count_if(w.begin(), w.end(), [&](const Diagnostic &d) { return d.rule == rule; });
}

std::string UblDoc(const std::string &root, const std::string &body) {
	return "<" + root + " xmlns=\"urn:oasis:names:specification:ubl:schema:xsd:" + root + "-2\" "
	       "xmlns:cac=\"urn:oasis:names:specification:ubl:schema:xsd:CommonAggregateComponents-2\" "
	       "xmlns:cbc=\"urn:oasis:names:specification:ubl:schema:xsd:CommonBasicComponents-2\"><cbc:ID>1</cbc:ID>" + body +
	       "</" + root + ">";
}
} // namespace

TEST_CASE("UBL: a second, different value of a term EN 16931 allows once always warns", "[map][ubl][repeated]") {
	auto ref = [](const std::string &code, const std::string &id) {
		return "<cac:AdditionalDocumentReference><cbc:ID>" + id + "</cbc:ID><cbc:DocumentTypeCode>" + code +
		       "</cbc:DocumentTypeCode></cac:AdditionalDocumentReference>";
	};
	auto sepa = [](const std::string &id) {
		return "<cac:PartyIdentification><cbc:ID schemeID=\"SEPA\">" + id + "</cbc:ID></cac:PartyIdentification>";
	};
	std::vector<Diagnostic> w;
	auto inv = MapString(UblDoc("Invoice", ref("130", "A") + ref("130", "B")), &w);
	CHECK(inv.invoiced_object.id == "A");
	CHECK(CountRule(w, "map.repeated") == 1);

	w.clear();
	inv = MapString(UblDoc("CreditNote", ref("50", "P1") + ref("50", "P2")), &w);
	CHECK(inv.project_reference == "P1");
	CHECK(CountRule(w, "map.repeated") == 1);

	w.clear();
	auto seller = "<cac:AccountingSupplierParty><cac:Party>" + sepa("DE01") + "</cac:Party></cac:AccountingSupplierParty>";
	inv = MapString(UblDoc("Invoice", seller + "<cac:PayeeParty>" + sepa("DE02") + "</cac:PayeeParty>"), &w);
	CHECK(inv.payment.creditor_id == "DE01");
	CHECK(CountRule(w, "map.repeated") == 1);

	w.clear();
	inv = MapString(UblDoc("Invoice", ref("130", "A") + ref("130", "A") + seller + "<cac:PayeeParty>" + sepa("DE01") + "</cac:PayeeParty>"), &w);
	CHECK(CountRule(w, "map.repeated") == 0); // the same value twice is no contradiction
}

TEST_CASE("UBL: a tax that is not VAT never looks like VAT", "[map][ubl][tax]") {
	auto category = [](const std::string &tag, const std::string &scheme) {
		return "<cac:" + tag + "><cbc:ID>S</cbc:ID><cbc:Percent>7</cbc:Percent>" +
		       (scheme.empty() ? "" : "<cac:TaxScheme><cbc:ID>" + scheme + "</cbc:ID></cac:TaxScheme>") + "</cac:" + tag + ">";
	};
	auto doc = [&](const std::string &scheme) {
		return UblDoc("Invoice", "<cac:AllowanceCharge><cbc:ChargeIndicator>true</cbc:ChargeIndicator><cbc:Amount>1</cbc:Amount>" +
		                             category("TaxCategory", scheme) +
		                             "</cac:AllowanceCharge><cac:TaxTotal><cbc:TaxAmount>7</cbc:TaxAmount><cac:TaxSubtotal>"
		                             "<cbc:TaxableAmount>100</cbc:TaxableAmount><cbc:TaxAmount>7</cbc:TaxAmount>" +
		                             category("TaxCategory", scheme) +
		                             "</cac:TaxSubtotal></cac:TaxTotal><cac:InvoiceLine><cbc:ID>1</cbc:ID><cac:Item>" +
		                             category("ClassifiedTaxCategory", scheme) + "</cac:Item></cac:InvoiceLine>");
	};
	for (auto *scheme : {"VAT", ""}) { // a missing scheme is VAT
		INFO(scheme);
		std::vector<Diagnostic> w;
		auto inv = MapString(doc(scheme), &w);
		CHECK(inv.vat_breakdown.size() == 1);
		CHECK(inv.lines.at(0).vat.rate == "7");
		CHECK(inv.allowances_charges.at(0).vat_rate == "7");
		CHECK(CountRule(w, "map.other_tax") == 0);
	}
	std::vector<Diagnostic> w;
	auto inv = MapString(doc("EXC"), &w);
	CHECK(inv.vat_breakdown.empty());
	CHECK(inv.lines.at(0).vat.rate.empty());
	CHECK(inv.allowances_charges.at(0).vat_rate.empty());
	CHECK(inv.allowances_charges.at(0).amount == "1");
	CHECK(CountRule(w, "map.other_tax") == 3);
}

TEST_CASE("card numbers: other digits than ASCII do not get past the masking", "[map][card]") {
	auto mask = [](std::string pan) {
		bool cut = MaskCardNumber(pan);
		return std::make_pair(cut, pan);
	};
	using R = std::pair<bool, std::string>;
	CHECK(mask("41234") == R(false, "41234"));
	CHECK(mask("4970xx0265") == R(false, "4970xx0265"));
	CHECK(mask("4111 1111 1111 1234") == R(true, "1234"));
	CHECK(mask("41111111****1234") == R(true, "1234")); // more than first 6 and last 4
	std::string wide; // 16 full-width digits
	for (int i = 0; i < 16; i++) {
		wide += "\xEF\xBC\x91";
	}
	CHECK(mask(wide) == R(true, ""));
	CHECK(mask(wide + "1234") == R(true, "1234"));
	CHECK(mask("\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2 1234") == R(true, "1234")); // bullets as mask characters
}

TEST_CASE("an IBAN is recognised with the separators people type", "[map][iban]") {
	for (auto *iban : {"DE79000000001234567890", "DE79 0000 0000 1234 5678 90", "DE79-0000-0000-1234-5678-90",
	                   "DE79\xC2\xA0" "0000\xC2\xA0" "0000\xC2\xA0" "1234\xC2\xA0" "5678\xC2\xA0" "90",
	                   "DE79\xE2\x80\xAF" "0000\xE2\x80\xAF" "0000123456\xE2\x80\xAF" "7890"}) {
		INFO(iban);
		CHECK(LooksLikeIban(iban));
	}
	for (auto *other : {"12345678", "IBAN32423940", "DE79", "", "DE79\xC3\xA4" "0000000001234567890", "----"}) {
		INFO(other);
		CHECK_FALSE(LooksLikeIban(other));
	}
}
