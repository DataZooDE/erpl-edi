// Tests for MapCiiInvoice. Every expected value below was read by hand from the
// fixture's XML source text (the XPath is noted next to it), never from the mapper.

#include "catch.hpp"
#include "edi_core.hpp"
#include "edi_map.hpp"
#include "edi_xml.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

using namespace edi;
namespace fs = std::filesystem;

namespace {

std::string Slurp(const std::string &path) {
	std::ifstream f(path, std::ios::binary);
	REQUIRE(f.good());
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

Invoice MapString(const std::string &xml, std::vector<Diagnostic> &warnings) {
	ParseContext ctx;
	auto doc = ParseXml(ByteView(xml), ctx);
	return MapCiiInvoice(doc, warnings);
}

Invoice MapFile(const std::string &path, std::vector<Diagnostic> &warnings) {
	return MapString(Slurp(path), warnings);
}

Invoice MapFile(const std::string &path) {
	std::vector<Diagnostic> w;
	return MapFile(path, w);
}

const std::string FX = "test/data/committed/akretion/xml/";
const std::string KOSIT = "test/data/committed/kosit/standard/";
const std::string CORPUS = "test/data/committed/corpus/CII/";
const std::string MUSTANG = "test/data/external/mustang-zf252";

std::vector<std::string> ListXml(const std::string &dir, const std::string &suffix) {
	std::vector<std::string> out;
	if (!fs::exists(dir))
		return out;
	for (auto &e : fs::recursive_directory_iterator(dir))
		if (e.is_regular_file()) {
			std::string p = e.path().string();
			if (p.size() >= suffix.size() && p.compare(p.size() - suffix.size(), suffix.size(), suffix) == 0)
				out.push_back(p);
		}
	std::sort(out.begin(), out.end());
	return out;
}

} // namespace

TEST_CASE("CII EN16931 profile: factur-x-en16931.xml", "[map][cii]") {
	std::vector<Diagnostic> w;
	auto inv = MapFile(FX + "factur-x-en16931.xml", w);
	CHECK(w.empty());
	// rsm:ExchangedDocument/ram:ID, TypeCode, IssueDateTime/udt:DateTimeString@102
	CHECK(inv.number == "F20260023");
	CHECK(inv.type_code == "380");
	CHECK(inv.issue_date == "2026-01-31");
	// ApplicableHeaderTradeSettlement/ram:InvoiceCurrencyCode
	CHECK(inv.currency == "EUR");
	CHECK(inv.tax_currency.empty());
	// ApplicableHeaderTradeAgreement/ram:BuyerReference, BuyerOrderReferencedDocument, ContractReferencedDocument,
	// SpecifiedProcuringProject/ID
	CHECK(inv.buyer_reference == "SERVEXEC");
	CHECK(inv.order_reference == "PO201925478");
	CHECK(inv.contract_reference == "CT2018120802");
	CHECK(inv.project_reference == "PROJET2547");

	// ExchangedDocument/ram:IncludedNote (6x: Content + SubjectCode)
	REQUIRE(inv.notes.size() == 6);
	CHECK(inv.notes[0].subject == "REG");
	CHECK(inv.notes[0].text == "FOURNISSEUR F SARL au capital de 50 000 EUR");
	CHECK(inv.notes[1].subject == "ABL");

	// SellerTradeParty
	CHECK(inv.seller.name == "LE FOURNISSEUR");
	CHECK(inv.seller.trading_name == "SELLER TRADE NAME");   // SpecifiedLegalOrganization/TradingBusinessName
	CHECK(inv.seller.vat_id == "FR11123456782");              // SpecifiedTaxRegistration/ID@VA
	CHECK(inv.seller.address.country == "FR");
	CHECK(inv.seller.address.city == "PARIS");
	CHECK(inv.seller.address.postcode == "75018");
	REQUIRE(inv.seller.address.lines.size() == 3);
	CHECK(inv.seller.address.lines[0] == "35 rue d'ici");
	CHECK(inv.seller.address.lines[2] == "Seller line 3");
	CHECK(inv.seller.legal_id.scheme == "0002");               // SpecifiedLegalOrganization/ID@schemeID
	CHECK(inv.seller.legal_id.id == "123456782");
	CHECK(inv.seller.electronic_address.scheme == "EM");       // URIUniversalCommunication/URIID
	CHECK(inv.seller.electronic_address.id == "moi@seller.com");
	CHECK(inv.seller.contact.name == "M. CONTACT");
	CHECK(inv.seller.contact.phone == "01 02 03 54 87");
	CHECK(inv.seller.contact.email == "seller@seller.com");
	// ram:ID (no scheme) + 4 ram:GlobalID with schemeID
	REQUIRE(inv.seller.ids.size() == 5);
	CHECK(inv.seller.ids[0].scheme.empty());
	CHECK(inv.seller.ids[0].id == "123");
	CHECK(inv.seller.ids[1].scheme == "0088");
	CHECK(inv.seller.ids[1].id == "587451236587");
	CHECK(inv.seller.ids[4].scheme == "0177");

	CHECK(inv.buyer.name == "LE CLIENT");
	CHECK(inv.buyer.vat_id == "FR 05 987 654 321"); // copied as written
	CHECK(inv.buyer.address.city == "MA VILLE");
	CHECK(inv.tax_representative.name == "SELLER TAX REP");
	CHECK(inv.payee.name == "PAYEE NAME");
	CHECK(inv.payee.ids.size() == 1);
	CHECK(inv.payee.legal_id.id == "303656847");

	// ApplicableHeaderTradeDelivery
	CHECK(inv.delivery.party.name == "DEL Name");
	CHECK(inv.delivery.party.address.city == "NICE");
	CHECK(inv.delivery.date == "2026-01-28");
	// ApplicableHeaderTradeSettlement/BillingSpecifiedPeriod
	CHECK(inv.delivery.period_start == "2026-01-01");
	CHECK(inv.delivery.period_end == "2026-12-31");

	// payment
	CHECK(inv.due_date == "2026-03-02");                       // SpecifiedTradePaymentTerms/DueDateDateTime
	CHECK(inv.payment.terms == "PAIEMENT 30 JOURS NET");
	CHECK(inv.payment.means_code == "30");
	CHECK(inv.payment.remittance == "F20260023BUYER");         // ram:PaymentReference
	REQUIRE(inv.payment.accounts.size() == 1);
	CHECK(inv.payment.accounts[0].iban == "FR20 1254 2547 2569 8542 5874 698");
	CHECK(inv.payment.accounts[0].name == "MON COMPTE BANCAIRE");
	CHECK(inv.payment.accounts[0].bic == "BIC_MONCOMPTE");
	CHECK(inv.payment.card_pan_last4 == "0265");               // ApplicableTradeSettlementFinancialCard/ID = 4970xx0265
	CHECK(inv.payment.card_holder == "MON NOM MA CARTE");
	CHECK(inv.payment.mandate_reference == "MANDATE PT");      // SpecifiedTradePaymentTerms/DirectDebitMandateID
	CHECK(inv.payment.creditor_id == "CREDID");                // ApplicableHeaderTradeSettlement/CreditorReferenceID
	CHECK(inv.payment.debtor_iban == "FRDEBIT");

	// preceding invoice (qdt:DateTimeString)
	REQUIRE(inv.preceding_invoices.size() == 1);
	CHECK(inv.preceding_invoices[0].number == "F20260003");
	CHECK(inv.preceding_invoices[0].issue_date == "2026-01-01");

	// VAT breakdown: ApplicableTradeTax under the settlement, 4 rows in document order
	REQUIRE(inv.vat_breakdown.size() == 4);
	auto &v0 = inv.vat_breakdown[0];
	CHECK(v0.category == "S");
	CHECK(v0.rate == "20.00");
	CHECK(v0.taxable == "11.00");
	CHECK(v0.tax == "2.20");
	CHECK(v0.exemption_reason.empty());
	auto &v1 = inv.vat_breakdown[1];
	CHECK(v1.category == "E");
	CHECK(v1.rate == "0.00");
	CHECK(v1.taxable == "60.00");
	CHECK(v1.tax == "0.00");
	CHECK(v1.exemption_reason == "DEBOURS");
	CHECK(v1.exemption_code == "VATEX-EU-79-C");
	auto &v2 = inv.vat_breakdown[2];
	CHECK(v2.category == "S");
	CHECK(v2.rate == "10.00");
	CHECK(v2.taxable == "27.00");
	CHECK(v2.tax == "2.70");
	auto &v3 = inv.vat_breakdown[3];
	CHECK(v3.category == "K");
	CHECK(v3.taxable == "2.00");
	CHECK(v3.exemption_reason == "LIVRAISON INTRACOMMUNAUTAIRE");
	CHECK(v3.exemption_code == "VATEX-EU-IC");

	// SpecifiedTradeSettlementHeaderMonetarySummation
	CHECK(inv.totals.line_net == "95.00");
	CHECK(inv.totals.charges == "14.00");
	CHECK(inv.totals.allowances == "9.00");
	CHECK(inv.totals.tax_exclusive == "100.00");
	CHECK(inv.totals.tax == "4.90");
	CHECK(inv.totals.tax_in_tax_currency.empty());
	CHECK(inv.totals.tax_inclusive == "104.90");
	CHECK(inv.totals.prepaid == "0.00");
	CHECK(inv.totals.rounding == "0.00");
	CHECK(inv.totals.payable == "104.90");

	// document-level allowances/charges: 4 allowances (false) then 4 charges (true)
	REQUIRE(inv.allowances_charges.size() == 8);
	auto &a0 = inv.allowances_charges[0];
	CHECK_FALSE(a0.is_charge);
	CHECK(a0.percent == "5.00");
	CHECK(a0.base_amount == "100.00");
	CHECK(a0.amount == "5.00");
	CHECK(a0.reason_code == "95");
	CHECK(a0.reason == "REMISE COMMERCIALE");
	CHECK(a0.vat_category == "S");
	CHECK(a0.vat_rate == "20.00");
	auto &c4 = inv.allowances_charges[4];
	CHECK(c4.is_charge);
	CHECK(c4.amount == "10.00");
	CHECK(c4.reason_code == "FC");
	CHECK(c4.reason == "FRAIS DEPLACEMENT");
	CHECK(inv.allowances_charges[6].vat_category == "K");
	CHECK(inv.allowances_charges[6].vat_rate == "0.00");

	// attachment: type 916 without binary content (URIID only); the 130/50 refs are not attachments
	REQUIRE(inv.attachments.size() == 1);
	CHECK(inv.attachments[0].id == "SUPPort doc");
	CHECK(inv.attachments[0].description == "DOCUMENT_ANNEXE");
	CHECK(inv.attachments[0].uri == "url:gffter");
	CHECK(inv.attachments[0].content.empty());

	// lines
	REQUIRE(inv.lines.size() == 3);
	auto &l = inv.lines[0];
	CHECK(l.id == "1");                                      // AssociatedDocumentLineDocument/LineID
	CHECK(l.note == "DONT 0,50 EUR de DEEE");
	CHECK(l.quantity == "1.0000");                           // SpecifiedLineTradeDelivery/BilledQuantity
	CHECK(l.unit == "C62");
	CHECK(l.net_amount == "60.00");                          // SpecifiedTradeSettlementLineMonetarySummation/LineTotalAmount
	CHECK(l.item.name == "PRESTATION SUPPORT");
	CHECK(l.item.description == "Description");
	CHECK(l.item.seller_id == "ART_1254");
	CHECK(l.item.buyer_id == "REF5487");
	CHECK(l.item.standard_id.scheme == "0160");
	CHECK(l.item.standard_id.id == "598785412598745");
	REQUIRE(l.item.classifications.size() == 1);
	CHECK(l.item.classifications[0].scheme == "SK");
	CHECK(l.item.classifications[0].id == "SKU2578");
	REQUIRE(l.item.attributes.size() == 1);
	CHECK(l.item.attributes[0].name == "CATEGORIE");
	CHECK(l.item.attributes[0].value == "JOUR 8H-20H");
	CHECK(l.vat.category == "E");                            // SpecifiedLineTradeSettlement/ApplicableTradeTax
	CHECK(l.vat.rate == "0.00");
	CHECK(l.price.net == "60.0000");                         // NetPriceProductTradePrice/ChargeAmount
	CHECK(l.price.gross == "65.0000");                       // GrossPriceProductTradePrice/ChargeAmount
	CHECK(l.price.base_quantity == "1.0000");
	CHECK(l.price.base_unit == "C62");
	CHECK(l.order_line_reference == "1");                    // SpecifiedLineTradeAgreement/BuyerOrderReferencedDocument/LineID
	CHECK(l.period_start == "2026-01-01");
	CHECK(l.period_end == "2026-01-31");
	// line 1 has 8 SpecifiedTradeAllowanceCharge (4 allowances, 4 charges)
	REQUIRE(l.allowances_charges.size() == 8);
	CHECK_FALSE(l.allowances_charges[0].is_charge);
	CHECK(l.allowances_charges[0].percent == "1.00");
	CHECK(l.allowances_charges[0].base_amount == "100.00");
	CHECK(l.allowances_charges[0].amount == "1.00");
	CHECK(l.allowances_charges[0].reason_code == "71");
	CHECK(l.allowances_charges[0].reason == "REMISE VOLUME");
	CHECK(l.allowances_charges[4].is_charge);
	CHECK(l.allowances_charges[4].reason == "FRAIS PALETTE");

	// line 2: OriginTradeCountry/ID, BasisQuantity 3.0000, 2 characteristics, line-2 net 28.00
	auto &l2 = inv.lines[1];
	CHECK(l2.id == "2");
	CHECK(l2.item.origin_country == "FR");
	CHECK(l2.item.attributes.size() == 2);
	CHECK(l2.price.base_quantity == "3.0000");
	CHECK(l2.net_amount == "28.00");
	CHECK(l2.vat.rate == "10.00");
	CHECK(l2.allowances_charges.size() == 7);
	// line 3: no GlobalID / attributes
	CHECK(inv.lines[2].item.standard_id.id.empty());
	CHECK(inv.lines[2].price.base_quantity.empty());
	CHECK(inv.lines[2].net_amount == "7.00");
	CHECK(inv.lines[2].vat.rate == "20.00");
}

TEST_CASE("CII MINIMUM profile: header and totals, no lines", "[map][cii]") {
	std::vector<Diagnostic> w;
	auto inv = MapFile(FX + "factur-x-minimum.xml", w);
	CHECK(w.empty());
	CHECK(inv.number == "F20260023");
	CHECK(inv.type_code == "380");
	CHECK(inv.issue_date == "2026-01-31");
	CHECK(inv.currency == "EUR");
	CHECK(inv.buyer_reference == "SERVEXEC");
	CHECK(inv.order_reference == "PO201925478");
	CHECK(inv.seller.name == "LE FOURNISSEUR");
	CHECK(inv.seller.vat_id == "FR11123456782");
	CHECK(inv.seller.address.country == "FR");
	CHECK(inv.seller.address.city.empty());
	CHECK(inv.seller.legal_id.id == "123456782");
	CHECK(inv.buyer.name == "LE CLIENT");
	CHECK(inv.buyer.legal_id.id == "987654321");
	// SpecifiedTradeSettlementHeaderMonetarySummation (MINIMUM: no LineTotalAmount)
	CHECK(inv.totals.line_net.empty());
	CHECK(inv.totals.tax_exclusive == "100.00");
	CHECK(inv.totals.tax == "4.90");
	CHECK(inv.totals.tax_inclusive == "104.90");
	CHECK(inv.totals.payable == "104.90");
	CHECK(inv.lines.empty());
	CHECK(inv.vat_breakdown.empty());
	CHECK(inv.payment.means_code.empty());
	CHECK(inv.notes.empty());
}

TEST_CASE("CII BASIC WL profile: no lines, VAT breakdown present", "[map][cii]") {
	auto inv = MapFile(FX + "factur-x-basicwl.xml");
	CHECK(inv.number == "F20260023");
	CHECK(inv.lines.empty());
	REQUIRE(inv.vat_breakdown.size() == 4);
	CHECK(inv.vat_breakdown[0].taxable == "11.00");
	CHECK(inv.vat_breakdown[2].tax == "2.70");
	CHECK(inv.totals.line_net == "95.00");
	CHECK(inv.totals.payable == "104.90");
	CHECK(inv.allowances_charges.size() == 8);
	CHECK(inv.notes.size() == 6);
	CHECK(inv.payment.means_code == "30");
	CHECK(inv.contract_reference == "CT2018120802");
}

TEST_CASE("CII BASIC and EXTENDED Factur-X profiles map", "[map][cii]") {
	auto basic = MapFile(FX + "factur-x-basic.xml");
	CHECK(basic.number == "F20260023");
	CHECK(basic.lines.size() == 3);
	CHECK(basic.totals.payable == "104.90");
	auto ext = MapFile(FX + "factur-x-extended.xml");
	CHECK(ext.number == "F20260023");
	CHECK(ext.lines.size() == 3);
	CHECK(ext.totals.payable == "104.90");
}

TEST_CASE("CII XRechnung 01.01a: Leitweg-ID, electronic address, SEPA transfer", "[map][cii][xrechnung]") {
	std::vector<Diagnostic> w;
	auto inv = MapFile(KOSIT + "01.01a-INVOICE_uncefact.xml", w);
	CHECK(w.empty());
	CHECK(inv.number == "123456XX");                         // ExchangedDocument/ID
	CHECK(inv.type_code == "380");
	CHECK(inv.issue_date == "2016-04-04");
	CHECK(inv.currency == "EUR");
	CHECK(inv.buyer_reference == "04011000-12345-03");       // BuyerReference (Leitweg-ID)
	CHECK(inv.seller.name == "[Seller name]");
	CHECK(inv.seller.trading_name == "[Seller trading name]");
	CHECK(inv.seller.legal_id.id == "[HRA-Eintrag]");
	CHECK(inv.seller.legal_id.scheme.empty());
	CHECK(inv.seller.electronic_address.scheme == "EM");     // SellerTradeParty/URIUniversalCommunication/URIID
	CHECK(inv.seller.electronic_address.id == "seller@email.de");
	CHECK(inv.seller.vat_id == "DE 123456789");
	CHECK(inv.seller.contact.name == "nicht vorhanden");
	CHECK(inv.seller.contact.phone == "+49 1234-5678");
	CHECK(inv.seller.contact.email == "seller@email.de");
	CHECK(inv.seller.address.country == "DE");
	CHECK(inv.seller.address.lines.size() == 1);
	CHECK(inv.buyer.name == "[Buyer name]");
	REQUIRE(inv.buyer.ids.size() == 1);
	CHECK(inv.buyer.ids[0].id == "[Buyer identifier]");
	CHECK(inv.buyer.electronic_address.id == "buyer@info.de");
	CHECK(inv.payment.means_code == "58");
	REQUIRE(inv.payment.accounts.size() == 1);
	CHECK(inv.payment.accounts[0].iban == "DE79000000001234567890");
	CHECK(inv.payment.terms == "Zahlbar sofort ohne Abzug.");
	CHECK(inv.due_date.empty());
	REQUIRE(inv.notes.size() == 1);
	CHECK(inv.notes[0].subject == "ADU");
	REQUIRE(inv.vat_breakdown.size() == 1);
	CHECK(inv.vat_breakdown[0].rate == "7");                 // as written, no normalisation to 7.00
	CHECK(inv.vat_breakdown[0].taxable == "314.86");
	CHECK(inv.vat_breakdown[0].tax == "22.04");
	CHECK(inv.totals.line_net == "314.86");
	CHECK(inv.totals.tax_exclusive == "314.86");
	CHECK(inv.totals.tax == "22.04");
	CHECK(inv.totals.tax_inclusive == "336.9");
	CHECK(inv.totals.payable == "336.9");
	REQUIRE(inv.lines.size() == 2);
	CHECK(inv.lines[0].id == "Zeitschrift [...]");
	CHECK(inv.lines[0].quantity == "1");
	CHECK(inv.lines[0].unit == "XPP");
	CHECK(inv.lines[0].net_amount == "288.79");
	CHECK(inv.lines[0].price.net == "288.79");
	CHECK(inv.lines[0].item.seller_id == "246");
	CHECK(inv.lines[0].item.classifications.at(0).scheme == "IB");
	CHECK(inv.lines[0].item.classifications.at(0).id == "0721-880X");
	CHECK(inv.lines[0].order_line_reference == "6171175.1");
	CHECK(inv.lines[0].period_start == "2016-01-01");
	CHECK(inv.lines[0].period_end == "2016-12-31");
	CHECK(inv.lines[1].id == "Porto + Versandkosten");
	CHECK(inv.lines[1].net_amount == "26.07");
	CHECK(inv.lines[1].vat.rate == "7");
}

TEST_CASE("CII credit note (type 389 self-billed) keeps amounts positive", "[map][cii]") {
	// The corpus has no 381 file at all; EN16931_Gutschrift is TypeCode 389.
	auto inv = MapFile(CORPUS + "EN16931_Gutschrift.cii.xml");
	CHECK(inv.number == "471102");
	CHECK(inv.type_code == "389");                           // ExchangedDocument/TypeCode
	CHECK(inv.issue_date == "2018-03-05");
	CHECK(inv.seller.name == "Lieferant GmbH");
	CHECK(inv.currency == "EUR");
	REQUIRE(inv.lines.size() == 2);
	CHECK(inv.lines[0].item.name == "Trennblätter A4");
	CHECK(inv.lines[0].net_amount == "198.00");
	CHECK(inv.lines[1].net_amount == "275.00");
	CHECK(inv.totals.line_net == "473.00");
	CHECK(inv.totals.tax == "56.87");
	CHECK(inv.totals.tax_inclusive == "529.87");
	CHECK(inv.totals.payable == "529.87");                   // not negated
	REQUIRE(inv.notes.size() == 2);
	CHECK(inv.notes[0].subject.empty());
	CHECK(inv.notes[0].text == "Rechnung gemäß Bestellung vom 01.03.2018.");
	CHECK(inv.notes[1].subject == "REG");
	CHECK(inv.notes[1].text.rfind("Lieferant GmbH", 0) == 0);
	// trailing whitespace is trimmed
	CHECK(inv.notes[1].text.find_last_of(" \t\r\n") != inv.notes[1].text.size() - 1);
}

TEST_CASE("CII credit-note-like documents in the Mustang set keep their type codes", "[map][cii]") {
	// Stornogutschrift (X16_01): type code read from ExchangedDocument/TypeCode of the file.
	auto files = ListXml(MUSTANG, "X16_01_Stornogutschrift_zu_RE.xml");
	if (files.empty()) {
		WARN("mustang-zf252 not present; skipped");
		return;
	}
	auto inv = MapFile(files[0]);
	CHECK_FALSE(inv.type_code.empty());
	CHECK_FALSE(inv.totals.payable.empty());
}

TEST_CASE("CII Rabatte: document-level allowances and charges with reasons and amounts", "[map][cii]") {
	auto inv = MapFile(CORPUS + "EN16931_Rabatte.cii.xml");
	CHECK(inv.number == "471102");
	CHECK(inv.type_code == "380");
	CHECK(inv.issue_date == "2018-06-05");
	// ApplicableHeaderTradeSettlement/SpecifiedTradeAllowanceCharge x3
	REQUIRE(inv.allowances_charges.size() == 3);
	auto &a = inv.allowances_charges[0];
	CHECK_FALSE(a.is_charge);
	CHECK(a.base_amount == "10.00");
	CHECK(a.amount == "1.00");
	CHECK(a.reason == "Sondernachlass");
	CHECK(a.vat_category == "S");
	CHECK(a.vat_rate == "19.00");
	auto &b = inv.allowances_charges[1];
	CHECK_FALSE(b.is_charge);
	CHECK(b.base_amount == "137.30");
	CHECK(b.amount == "13.73");
	CHECK(b.vat_rate == "7.00");
	auto &c = inv.allowances_charges[2];
	CHECK(c.is_charge);
	CHECK(c.base_amount == "137.30");
	CHECK(c.amount == "5.80");
	CHECK(c.reason == "Versandkosten");
	CHECK(c.vat_rate == "7.00");
	CHECK(c.percent.empty());
	// totals
	CHECK(inv.totals.line_net == "202.70");
	CHECK(inv.totals.charges == "5.80");
	CHECK(inv.totals.allowances == "14.73");
	CHECK(inv.totals.tax_exclusive == "193.77");
	CHECK(inv.totals.tax == "21.30");
	CHECK(inv.totals.tax_inclusive == "215.07");
	CHECK(inv.totals.payable == "165.07");                   // DuePayableAmount (prepaid 50.00)
	REQUIRE(inv.lines.size() == 4);
	CHECK(inv.lines[0].net_amount == "10.00");
	CHECK(inv.lines[1].net_amount == "27.50");
	CHECK(inv.lines[2].net_amount == "109.80");
	CHECK(inv.lines[3].net_amount == "55.40");
}

TEST_CASE("CII EXTENDED sub-lines: parent/child linking", "[map][cii][extended]") {
	auto files = ListXml(MUSTANG + "/4. EXTENDED/X02_SubInvoiceLines_Buero_Material_Bsp3", ".xml");
	if (files.empty()) {
		WARN("mustang-zf252 not present; skipped");
		return;
	}
	auto inv = MapFile(files[0]);
	// 8 lines in document order: 0101 0102 0103 01 0201 0202 0203 02 (children precede their parent)
	REQUIRE(inv.lines.size() == 8);
	CHECK(inv.lines[0].id == "0101");
	CHECK(inv.lines[0].parent_line_id == "01");              // AssociatedDocumentLineDocument/ParentLineID
	CHECK(inv.lines[0].quantity == "2.00");
	CHECK(inv.lines[0].unit == "H87");
	CHECK(inv.lines[0].net_amount == "600.00");
	CHECK(inv.lines[0].item.name == "Laser printer B/W");
	CHECK(inv.lines[0].item.standard_id.scheme == "0160");
	CHECK(inv.lines[0].item.standard_id.id == "88888886349852");
	CHECK(inv.lines[3].id == "01");
	CHECK(inv.lines[3].parent_line_id.empty());
	CHECK(inv.lines[3].item.name == "Subtotal hardware");
	CHECK(inv.lines[3].net_amount == "1000.00");
	CHECK(inv.lines[3].sub_lines == std::vector<std::string> {"0101", "0102", "0103"});
	CHECK(inv.lines[7].id == "02");
	CHECK(inv.lines[7].sub_lines == std::vector<std::string> {"0201", "0202", "0203"});
	CHECK(inv.lines[1].sub_lines.empty());
	// header: ExchangedDocument/IssueDateTime 20260530; totals
	CHECK(inv.issue_date == "2026-05-30");
	CHECK(inv.totals.line_net == "1405.00");
	CHECK(inv.totals.payable == "1671.95");
	// two SpecifiedTradePaymentTerms: the first (20260606) has ApplicableTradePaymentDiscountTerms (Skonto),
	// the second (20260613, "ohne Abzug") is the net due date
	CHECK(inv.due_date == "2026-06-13");
}

TEST_CASE("CII foreign currency: tax in invoice currency and in tax currency", "[map][cii][extended]") {
	auto files = ListXml(MUSTANG + "/4. EXTENDED/X07_Fremdwaehrung", ".xml");
	if (files.empty()) {
		WARN("mustang-zf252 not present; skipped");
		return;
	}
	auto inv = MapFile(files[0]);
	CHECK(inv.currency == "GBP");                            // InvoiceCurrencyCode
	CHECK(inv.tax_currency == "EUR");                        // TaxCurrencyCode
	CHECK(inv.totals.tax == "163.16");                       // TaxTotalAmount currencyID="GBP"
	CHECK(inv.totals.tax_in_tax_currency == "183.14");       // TaxTotalAmount currencyID="EUR"
	CHECK(inv.totals.tax_exclusive == "858.75");
	CHECK(inv.totals.tax_inclusive == "1021.91");
	CHECK(inv.totals.payable == "521.91");
}

TEST_CASE("CII attachment with binary content is decoded", "[map][cii]") {
	std::vector<Diagnostic> w;
	auto inv = MapFile(KOSIT + "01.15a-INVOICE_uncefact.xml", w);
	CHECK(w.empty());
	REQUIRE(inv.attachments.size() == 1);
	auto &a = inv.attachments[0];
	CHECK(a.id == "01_15_Anhang_01.pdf");                    // AdditionalReferencedDocument/IssuerAssignedID
	CHECK(a.description == "Aufschlüsselung der einzelnen Leistungspositionen");
	CHECK(a.mime == "application/pdf");                      // AttachmentBinaryObject@mimeCode
	CHECK(a.filename == "01_15_Anhang_01.pdf");
	// base64 text is 200172 chars (no whitespace, 1 '=') ->
	// `grep -o '>JVBER[^<]*' | tr -d '>\n\r ' | base64 -d | wc -c` = 150128
	CHECK(a.content.size() == 150128);
	CHECK(a.content.rfind("%PDF-1.5", 0) == 0);              // "JVBERi0xLjU" decodes to "%PDF-1.5"
	CHECK(inv.number == "0000123456");
	CHECK(inv.project_reference == "Entwicklung System");    // SpecifiedProcuringProject/ID
	CHECK(inv.order_reference == "10520");
	CHECK(inv.contract_reference == "0000000752");
}

TEST_CASE("CII corpus sweep: every fixture maps with the mandatory fields", "[map][cii][sweep]") {
	std::vector<std::string> files;
	size_t kosit = 0, corpus = 0, mustang = 0;
	for (auto &f : ListXml(KOSIT, "_uncefact.xml")) {
		files.push_back(f);
		kosit++;
	}
	for (auto &f : ListXml(CORPUS, ".xml")) {
		files.push_back(f);
		corpus++;
	}
	for (auto &f : ListXml(MUSTANG, ".xml")) {
		files.push_back(f);
		mustang++;
	}
	CHECK(kosit == 33); // the brief said 36; `ls *_uncefact.xml | wc -l` = 33
	CHECK(corpus == 27);
	if (mustang == 0)
		WARN("mustang-zf252 not present; sweep covers committed fixtures only");
	else
		CHECK(mustang == 61);

	// Files whose source genuinely lacks a field, keyed by file name -> reason.
	const std::vector<std::pair<std::string, std::string>> lacking = {
	    // none: every swept file carries number, issue date, currency and DuePayableAmount
	};
	auto is_excused = [&](const std::string &path) {
		for (auto &l : lacking)
			if (path.size() >= l.first.size() && path.compare(path.size() - l.first.size(), l.first.size(), l.first) == 0)
				return true;
		return false;
	};

	std::vector<std::string> arith_mismatch, naive_mismatch, warned;
	size_t with_lines = 0;
	for (auto &f : files) {
		INFO(f);
		std::vector<Diagnostic> w;
		Invoice inv;
		REQUIRE_NOTHROW(inv = MapFile(f, w));
		if (!is_excused(f)) {
			CHECK_FALSE(inv.number.empty());
			CHECK_FALSE(inv.issue_date.empty());
			CHECK_FALSE(inv.currency.empty());
			CHECK_FALSE(inv.totals.payable.empty());
		}
		for (auto &d : w)
			warned.push_back(f + ": " + d.rule + " at " + d.location);
		// arithmetic report: sum of top-level line nets vs. totals.line_net (0.01 tolerance)
		if (!inv.lines.empty() && !inv.totals.line_net.empty()) {
			long double sum = 0, naive = 0;
			for (auto &l : inv.lines) {
				long double v = std::strtold(l.net_amount.c_str(), nullptr);
				naive += v;
				if (l.parent_line_id.empty())
					sum += v;
			}
			long double want = std::strtold(inv.totals.line_net.c_str(), nullptr);
			auto diff = [](long double a, long double b) { return a > b ? a - b : b - a; };
			with_lines++;
			if (diff(naive, want) > 0.01L)
				naive_mismatch.push_back(f);
			if (diff(sum, want) > 0.01L) {
				std::ostringstream os;
				os << f << ": sum(top-level lines)=" << (double)sum << " (all lines " << (double)naive
				   << ") totals.line_net=" << inv.totals.line_net;
				arith_mismatch.push_back(os.str());
			}
		}
	}
	std::cout << "ARITH-REPORT: " << arith_mismatch.size() << " of " << files.size()
	          << " files with sum(lines.net_amount) != totals.line_net\n";
	for (auto &m : arith_mismatch)
		std::cout << "ARITH-REPORT: " << m << "\n";
	std::cout << "ARITH-REPORT: " << with_lines << " files have lines and totals.line_net; summing ALL lines (sub-lines "
	          << "double count) would mismatch in " << naive_mismatch.size() << ":\n";
	for (auto &m : naive_mismatch)
		std::cout << "ARITH-REPORT:   " << m << "\n";
	std::cout << "SWEEP-WARNINGS: " << warned.size() << "\n";
	for (auto &m : warned)
		std::cout << "SWEEP-WARNINGS:   " << m << "\n";
}

TEST_CASE("CII unsupported date format yields a warning with an XPath location", "[map][cii]") {
	std::string xml = Slurp(FX + "factur-x-minimum.xml");
	auto pos = xml.find("format=\"102\">20260131");
	REQUIRE(pos != std::string::npos);
	xml.replace(pos, std::string("format=\"102\"").size(), "format=\"203\"");
	std::vector<Diagnostic> w;
	auto inv = MapString(xml, w);
	CHECK(inv.issue_date.empty());
	CHECK(inv.number == "F20260023");
	REQUIRE(w.size() == 1);
	CHECK(w[0].kind == DiagKind::Mapping);
	CHECK(w[0].severity == Severity::Warning);
	CHECK(w[0].rule == "map.date");
	CHECK(w[0].location == "/rsm:CrossIndustryInvoice/rsm:ExchangedDocument/ram:IssueDateTime");
}

TEST_CASE("CII invalid base64 in an attachment warns and continues", "[map][cii]") {
	std::string xml = Slurp(KOSIT + "01.15a-INVOICE_uncefact.xml");
	auto pos = xml.find(">JVBERi0xLjUNCiW1");
	REQUIRE(pos != std::string::npos);
	xml.replace(pos + 1, 4, "!!!!");
	std::vector<Diagnostic> w;
	auto inv = MapString(xml, w);
	REQUIRE(inv.attachments.size() == 1);
	CHECK(inv.attachments[0].content.empty());
	CHECK(inv.attachments[0].filename == "01_15_Anhang_01.pdf");
	REQUIRE(w.size() == 1);
	CHECK(w[0].rule == "map.base64");
	CHECK(w[0].severity == Severity::Warning);
	CHECK(w[0].location.find("ram:AttachmentBinaryObject") != std::string::npos);
	CHECK(inv.number == "0000123456");
}

TEST_CASE("CII robustness: wrong root and missing structure", "[map][cii][hostile]") {
	SECTION("wrong root element") {
		std::string xml = "<?xml version=\"1.0\"?><Invoice xmlns=\"urn:oasis:names:specification:ubl:schema:xsd:Invoice-2\"/>";
		std::vector<Diagnostic> w;
		try {
			MapString(xml, w);
			FAIL("expected map.root");
		} catch (EdiError &e) {
			CHECK(e.diag.kind == DiagKind::Mapping);
			CHECK(e.diag.rule == "map.root");
		}
	}
	SECTION("right local name, wrong namespace") {
		std::string xml = "<rsm:CrossIndustryInvoice xmlns:rsm=\"urn:example:other\"/>";
		std::vector<Diagnostic> w;
		try {
			MapString(xml, w);
			FAIL("expected map.root");
		} catch (EdiError &e) {
			CHECK(e.diag.rule == "map.root");
		}
	}
	SECTION("ZUGFeRD 1.0 is rejected by name") {
		auto files = ListXml("test/data/committed/akretion/xml", "zugferd-basic.xml");
		REQUIRE(files.size() == 1);
		std::vector<Diagnostic> w;
		try {
			MapFile(files[0], w);
			FAIL("expected map.root");
		} catch (EdiError &e) {
			CHECK(e.diag.rule == "map.root");
			CHECK(e.diag.message.find("ZUGFeRD 1.0") != std::string::npos);
		}
	}
	SECTION("no ExchangedDocument, no transaction") {
		std::string xml = "<rsm:CrossIndustryInvoice xmlns:rsm=\"urn:un:unece:uncefact:data:standard:CrossIndustryInvoice:100\"/>";
		std::vector<Diagnostic> w;
		auto inv = MapString(xml, w);
		CHECK(inv.number.empty());
		CHECK(inv.issue_date.empty());
		CHECK(inv.lines.empty());
		CHECK(inv.totals.payable.empty());
		CHECK(inv.seller.name.empty());
	CHECK(inv.seller.address.country.empty());
		CHECK(w.empty());
	}
	SECTION("real invoice with ExchangedDocument removed") {
		std::string xml = Slurp(FX + "factur-x-minimum.xml");
		auto b = xml.find("<rsm:ExchangedDocument>");
		auto e = xml.find("</rsm:ExchangedDocument>");
		REQUIRE(b != std::string::npos);
		REQUIRE(e != std::string::npos);
		xml.erase(b, e + std::string("</rsm:ExchangedDocument>").size() - b);
		std::vector<Diagnostic> w;
		auto inv = MapString(xml, w);
		CHECK(inv.number.empty());
		CHECK(inv.type_code.empty());
		CHECK(inv.issue_date.empty());
		CHECK(inv.seller.name == "LE FOURNISSEUR");
		CHECK(inv.totals.payable == "104.90");
	}
}

// ---------------------------------------------------------------------------
// Sub-line resolution (parent_line_id -> sub_lines) is one linear pass.
// ---------------------------------------------------------------------------
namespace {

// The en16931 fixture with its line items replaced by `lines_xml` (the rest of the document is kept).
std::string WithLines(const std::string &lines_xml) {
	std::string xml = Slurp(FX + "factur-x-en16931.xml");
	const std::string open = "<ram:IncludedSupplyChainTradeLineItem>";
	const std::string close = "</ram:IncludedSupplyChainTradeLineItem>";
	auto b = xml.find(open);
	auto e = xml.rfind(close);
	REQUIRE(b != std::string::npos);
	REQUIRE(e != std::string::npos);
	xml.replace(b, e + close.size() - b, lines_xml);
	return xml;
}

std::string LineXml(const std::string &id, const std::string &parent) {
	return "<ram:IncludedSupplyChainTradeLineItem><ram:AssociatedDocumentLineDocument><ram:LineID>" + id +
	       "</ram:LineID>" + (parent.empty() ? "" : "<ram:ParentLineID>" + parent + "</ram:ParentLineID>") +
	       "</ram:AssociatedDocumentLineDocument><ram:SpecifiedTradeProduct><ram:Name>x</ram:Name>"
	       "</ram:SpecifiedTradeProduct></ram:IncludedSupplyChainTradeLineItem>";
}

} // namespace

TEST_CASE("CII sub-line resolution semantics", "[map][cii][sublines]") {
	SECTION("a child may precede its parent") {
		auto xml = WithLines(LineXml("2", "1") + LineXml("1", ""));
		std::vector<Diagnostic> w;
		auto inv = MapString(xml, w);
		REQUIRE(inv.lines.size() == 2);
		CHECK(inv.lines[0].sub_lines.empty());
		REQUIRE(inv.lines[1].sub_lines.size() == 1);
		CHECK(inv.lines[1].sub_lines[0] == "2");
	}
	SECTION("duplicate ids: the child goes to the first line with that id") {
		auto xml = WithLines(LineXml("1", "") + LineXml("1", "") + LineXml("3", "1"));
		std::vector<Diagnostic> w;
		auto inv = MapString(xml, w);
		REQUIRE(inv.lines.size() == 3);
		REQUIRE(inv.lines[0].sub_lines.size() == 1);
		CHECK(inv.lines[0].sub_lines[0] == "3");
		CHECK(inv.lines[1].sub_lines.empty());
	}
	SECTION("a line that is its own parent is not its own child") {
		auto xml = WithLines(LineXml("1", "1") + LineXml("2", ""));
		std::vector<Diagnostic> w;
		auto inv = MapString(xml, w);
		REQUIRE(inv.lines.size() == 2);
		CHECK(inv.lines[0].sub_lines.empty());
		CHECK(inv.lines[1].sub_lines.empty());
	}
	SECTION("self-reference with a duplicate id: the next match is used") {
		// line 0 (id 1, parent 1) is its own first match; the next line with id 1 takes it.
		auto xml = WithLines(LineXml("1", "1") + LineXml("1", ""));
		std::vector<Diagnostic> w;
		auto inv = MapString(xml, w);
		REQUIRE(inv.lines.size() == 2);
		CHECK(inv.lines[0].sub_lines.empty());
		REQUIRE(inv.lines[1].sub_lines.size() == 1);
		CHECK(inv.lines[1].sub_lines[0] == "1");
	}
	SECTION("a parent that does not exist is ignored") {
		auto xml = WithLines(LineXml("1", "99"));
		std::vector<Diagnostic> w;
		auto inv = MapString(xml, w);
		REQUIRE(inv.lines.size() == 1);
		CHECK(inv.lines[0].sub_lines.empty());
	}
}

TEST_CASE("CII sub-line resolution is linear: 50,000 lines", "[map][cii][sublines]") {
	auto build = [](size_t n) {
		std::string lines;
		for (size_t i = 0; i < n; i++) {
			std::string parent;
			if (i % 3 == 0) {
				parent = "L" + std::to_string(i + 1); // child before its parent
			} else if (i % 3 == 1) {
				parent = "ABSENT" + std::to_string(i); // parent does not exist
			}
			lines += LineXml("L" + std::to_string(i), parent);
		}
		return WithLines(lines);
	};
	// Best of three, in microseconds: the time to map a document of n lines.
	auto time_us = [](const XmlDocument &doc) {
		long long best = -1;
		for (int run = 0; run < 3; run++) {
			std::vector<Diagnostic> w;
			auto t0 = std::chrono::steady_clock::now();
			auto inv = MapCiiInvoice(doc, w);
			auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
			best = best < 0 || us < best ? us : best;
		}
		return best;
	};
	const size_t N = 50000;
	auto xml = build(N);
	auto small_xml = build(N / 4);
	ParseContext pctx;
	auto doc = ParseXml(ByteView(xml), pctx);
	ParseContext pctx_small;
	auto small_doc = ParseXml(ByteView(small_xml), pctx_small);

	std::vector<Diagnostic> w;
	auto inv = MapCiiInvoice(doc, w);
	REQUIRE(inv.lines.size() == N);
	size_t with_subs = 0;
	for (size_t i = 0; i < N; i++) {
		if (!inv.lines[i].sub_lines.empty()) {
			with_subs++;
			// line i (i % 3 == 1) is the parent of the child line i - 1 (i % 3 == 0)
			REQUIRE(i % 3 == 1);
			REQUIRE(inv.lines[i].sub_lines.size() == 1);
			CHECK(inv.lines[i].sub_lines[0] == "L" + std::to_string(i - 1));
		}
	}
	size_t expected = 0;
	for (size_t i = 0; i + 1 < N; i += 3) {
		expected++;
	}
	CHECK(with_subs == expected);

	// Linear: four times the lines take about four times as long (quadratic: sixteen times). A ratio,
	// not a wall-clock limit, so sanitizer and debug builds measure the same thing.
	auto t_small = time_us(small_doc), t_big = time_us(doc);
	double ratio = static_cast<double>(t_big) / static_cast<double>(t_small > 0 ? t_small : 1);
	INFO("12,500 lines: " << t_small << " us, 50,000 lines: " << t_big << " us, ratio " << ratio);
	CHECK(ratio < 8.0);
}

TEST_CASE("CII line mapping polls cancellation", "[map][cii][sublines]") {
	std::string lines;
	for (int i = 0; i < 1000; i++) {
		lines += LineXml("L" + std::to_string(i), "");
	}
	auto xml = WithLines(lines);
	ParseContext pctx;
	auto doc = ParseXml(ByteView(xml), pctx);
	std::atomic<bool> cancel(true);
	ParseContext cancelled(Limits(), &cancel);
	std::vector<Diagnostic> w;
	try {
		MapCiiInvoice(doc, w, &cancelled);
		FAIL("expected the mapping to be cancelled");
	} catch (const EdiError &e) {
		CHECK(e.diag.rule == "limit.cancelled");
	}
}
