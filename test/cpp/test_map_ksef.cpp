// KSeF FA(3) reader (ADR 0009 decisions 1-4, 7-9). Every expected value below was read by hand from the XML text of
// the committed MIT samples (test/data/committed/ksef/fa3) or of our hand-written samples (test/data/ksef, each
// validated with xmllint against the FA(3) XSD); the element path is quoted next to it. Nothing is taken from the
// mapper. Paths are relative to /Faktura.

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

namespace {

const std::string OFFICIAL = "test/data/committed/ksef/fa3/";
const std::string OURS = "test/data/ksef/";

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
	return MapKsefInvoice(doc, w);
}

Invoice MapFile(const std::string &path, std::vector<Diagnostic> &w) {
	return MapString(Slurp(path), w);
}

void ReplaceOnce(std::string &s, const std::string &from, const std::string &to) {
	auto at = s.find(from);
	REQUIRE(at != std::string::npos);
	s.replace(at, from.size(), to);
}

const Diagnostic *Find(const std::vector<Diagnostic> &w, const std::string &rule) {
	for (auto &d : w) {
		if (d.rule == rule) {
			return &d;
		}
	}
	return nullptr;
}

//! No diagnostic above Info.
bool NoWarnings(const std::vector<Diagnostic> &w) {
	return std::all_of(w.begin(), w.end(), [](const Diagnostic &d) { return d.severity == Severity::Info; });
}

} // namespace

TEST_CASE("KSeF FA(3) through ParseDocuments: format ksef, version FA(3), mapped", "[ksef][document]") {
	auto bytes = Slurp(OFFICIAL + "cs-KSeF.Client.Tests-invoice-template-fa-3.xml");
	ParseContext ctx;
	auto docs = ParseDocuments(ByteView(bytes), ctx, ParseOptions());
	REQUIRE(docs.size() == 1);
	CHECK(docs[0].detection.format == "ksef");
	CHECK(docs[0].detection.version == "FA(3)");
	CHECK(docs[0].detection.document_class == "invoice");
	REQUIRE(docs[0].invoice);
	CHECK(docs[0].invoice->number == "FA/GRQMB-1/05/2025");
	CHECK(!Find(docs[0].warnings, "map.not_yet"));
}

TEST_CASE("KSeF FA(2) stays detected and unmapped, with a message that says so", "[ksef][document]") {
	auto bytes = Slurp(OURS + "kor_increase.xml");
	ReplaceOnce(bytes, "http://crd.gov.pl/wzor/2025/06/25/13775/", "http://crd.gov.pl/wzor/2023/06/29/12648/");
	ParseContext ctx;
	auto docs = ParseDocuments(ByteView(bytes), ctx, ParseOptions());
	REQUIRE(docs.size() == 1);
	CHECK(docs[0].detection.version == "FA(2)");
	CHECK(!docs[0].invoice);
	auto *w = Find(docs[0].warnings, "map.not_yet");
	REQUIRE(w);
	CHECK(w->message.find("FA(2) is detected and kept in raw") != std::string::npos);
	CHECK(w->message.find("on request") != std::string::npos);
}

TEST_CASE("KSeF: a root that is not an FA(3) Faktura is map.root", "[ksef][map]") {
	std::vector<Diagnostic> w;
	ParseContext ctx;
	std::string xml = "<Faktura xmlns=\"http://crd.gov.pl/wzor/2023/06/29/12648/\"/>";
	auto doc = ParseXml(ByteView(xml), ctx);
	try {
		MapKsefInvoice(doc, w);
		FAIL("expected map.root");
	} catch (const EdiError &e) {
		CHECK(e.diag.rule == "map.root");
	}
}

TEST_CASE("KSeF official sample: header, parties, bucket, settlement, payment", "[ksef][map]") {
	std::vector<Diagnostic> w;
	auto inv = MapFile(OFFICIAL + "cs-KSeF.Client.Tests-invoice-template-fa-3.xml", w);
	CHECK(NoWarnings(w));
	// Fa/P_2, P_1, KodWaluty, RodzajFaktury VAT (P_17 2: not self-billing)
	CHECK(inv.number == "FA/GRQMB-1/05/2025");
	CHECK(inv.issue_date == "2025-12-08");
	CHECK(inv.currency == "PLN");
	CHECK(inv.type_code == "380");
	CHECK(inv.ksef.kind == "VAT");
	// Fa/P_1M; Naglowek/DataWytworzeniaFa 2025-09-01T00:00:00Z; Naglowek/SystemInfo
	CHECK(inv.ksef.issue_place == "Warszawa");
	CHECK(inv.ksef.generated_at == "2025-09-01 00:00:00");
	CHECK(inv.ksef.system_info == "SamploFaktur");
	// Fa/OkresFa/P_6_Od, P_6_Do
	CHECK(inv.period_start == "2026-01-01");
	CHECK(inv.period_end == "2026-02-28");
	// Podmiot1/DaneIdentyfikacyjne/NIP 1111111111, Nazwa; Adres KodKraju PL, AdresL1, AdresL2 "00-001 Warszawa"
	CHECK(inv.seller.vat_id == "PL1111111111");
	CHECK(inv.seller.tax_number == "1111111111");
	CHECK(inv.seller.name == "Elektrownia S.A.");
	REQUIRE(inv.seller.address.lines.size() == 2);
	CHECK(inv.seller.address.lines[0] == "ul. Kwiatowa 1 m. 2");
	CHECK(inv.seller.address.lines[1] == "00-001 Warszawa");
	CHECK(inv.seller.address.postcode == "00-001");
	CHECK(inv.seller.address.city == "Warszawa");
	CHECK(inv.seller.address.country == "PL");
	// Podmiot1/DaneKontaktowe/Email, Telefon
	CHECK(inv.seller.contact.email == "elektrownia@elektrownia.pl");
	CHECK(inv.seller.contact.phone == "667444555");
	// Podmiot2: NIP, Nazwa, NrKlienta 99999999, JST 2, GV 2
	CHECK(inv.buyer.vat_id == "PL1111111111");
	CHECK(inv.buyer.name == "F.H.U. Jan Kowalski");
	CHECK(inv.buyer.contact.email == "jan@kowalski.pl");
	CHECK(inv.ksef.buyer_customer_number == "99999999");
	CHECK(inv.ksef.buyer_jst == "false");
	CHECK(inv.ksef.buyer_vat_group == "false");
	// Fa/P_13_1 43.60, P_14_1 10.03; the lines' P_12 23
	REQUIRE(inv.vat_breakdown.size() == 1);
	CHECK(inv.vat_breakdown[0].category == "S");
	CHECK(inv.vat_breakdown[0].rate == "23");
	CHECK(inv.vat_breakdown[0].taxable == "43.60");
	CHECK(inv.vat_breakdown[0].tax == "10.03");
	// P_15 53.63; Rozliczenie/DoZaplaty 53.63; line P_11 18.00 + 25.60
	CHECK(inv.totals.tax_exclusive == "43.60");
	CHECK(inv.totals.tax == "10.03");
	CHECK(inv.totals.tax_inclusive == "53.63");
	CHECK(inv.totals.payable == "53.63");
	CHECK(inv.totals.line_net == "43.60");
	// Adnotacje: P_16..P_23 all 2, P_19N, P_22N, P_PMarzyN
	CHECK(inv.ksef.annotations.cash_accounting == "false");
	CHECK(inv.ksef.annotations.self_billing == "false");
	CHECK(inv.ksef.annotations.reverse_charge == "false");
	CHECK(inv.ksef.annotations.split_payment == "false");
	CHECK(inv.ksef.annotations.triangular == "false");
	CHECK(inv.ksef.annotations.new_transport == "false");
	CHECK(inv.ksef.annotations.margin_scheme.empty());
	CHECK(inv.ksef.annotations.exemption_basis_act.empty());
	// Fa/DodatkowyOpis without NrWiersza: Klucz -> subject_code, Wartosc -> text
	REQUIRE(inv.notes.size() == 1);
	CHECK(inv.notes[0].subject_code == "Informacja o akcyzie");
	CHECK(inv.notes[0].text.rfind("Od 20 kWh energii", 0) == 0);
	// Fa/FaWiersz[1]: NrWierszaFa 1, P_7, P_8A kWh, P_8B 20.00, P_9A 0.90, P_11 18.00, P_12 23
	REQUIRE(inv.lines.size() == 2);
	CHECK(inv.lines[0].id == "1");
	CHECK(inv.lines[0].item.name == "Razem za energię czynną");
	CHECK(inv.lines[0].unit == "kWh");
	CHECK(inv.lines[0].quantity == "20.00");
	CHECK(inv.lines[0].price.net == "0.90");
	CHECK(inv.lines[0].net_amount == "18.00");
	CHECK(inv.lines[0].vat.category == "S");
	CHECK(inv.lines[0].vat.rate == "23");
	CHECK(inv.lines[1].id == "2");
	CHECK(inv.lines[1].net_amount == "25.60");
	// Rozliczenie/Obciazenia {0.00, Odsetki}, Odliczenia {0.00, Nadpłata}: not the prepaid marker
	REQUIRE(inv.ksef.settlement.charges.size() == 1);
	CHECK(inv.ksef.settlement.charges[0].amount == "0.00");
	CHECK(inv.ksef.settlement.charges[0].reason == "Odsetki");
	REQUIRE(inv.ksef.settlement.deductions.size() == 1);
	CHECK(inv.ksef.settlement.deductions[0].reason == "Nadpłata");
	CHECK(inv.totals.prepaid.empty());
	// Platnosc/TerminPlatnosci/Termin, FormaPlatnosci 6 (transfer -> 30), RachunekBankowy NrRB (not an IBAN), NazwaBanku
	CHECK(inv.due_date == "2026-03-15");
	CHECK(inv.payment.means_code == "30");
	REQUIRE(inv.payment.accounts.size() == 1);
	CHECK(inv.payment.accounts[0].account_number == "73111111111111111111111111");
	CHECK(inv.payment.accounts[0].iban.empty());
	CHECK(inv.payment.accounts[0].name == "Bank Bankowości Bankowej S. A.");
	// Stopka/Informacje/StopkaFaktury -> seller legal_info
	CHECK(inv.seller.legal_info == "Kapiał zakładowy 5 000 000");
	// Stopka/Rejestry has no column: in raw, said once as Info
	auto *nc = Find(w, "map.not_carried");
	REQUIRE(nc);
	CHECK(nc->severity == Severity::Info);
}

TEST_CASE("KSeF official sample: self-billing is 389, paid, line ids from UU_ID", "[ksef][map]") {
	std::vector<Diagnostic> w;
	auto inv = MapFile(OFFICIAL + "java-invoices-invoice_template_v3_self_invoicing.xml", w);
	CHECK(NoWarnings(w));
	// Adnotacje/P_17 1 with RodzajFaktury VAT
	CHECK(inv.type_code == "389");
	CHECK(inv.ksef.annotations.self_billing == "true");
	// Naglowek/DataWytworzeniaFa 2026-06-05T02:45:33.422866Z
	CHECK(inv.ksef.generated_at == "2026-06-05 02:45:33.422866");
	// Fa/P_6
	CHECK(inv.delivery.date == "2025-07-11");
	// Podmiot1/Adres/AdresL2 "87-607 Środa Śląska"
	CHECK(inv.seller.address.postcode == "87-607");
	CHECK(inv.seller.address.city == "Środa Śląska");
	// Podmiot2/NIP 3333333333, NrKlienta KL-2936
	CHECK(inv.buyer.vat_id == "PL3333333333");
	CHECK(inv.buyer.tax_number == "3333333333");
	CHECK(inv.ksef.buyer_customer_number == "KL-2936");
	// FaWiersz[1]/UU_ID differs from NrWierszaFa 1
	REQUIRE(inv.lines.size() == 6);
	CHECK(inv.lines[0].id == "66465935-48e0-b7d9-ea88-d9d7ff4c6023");
	CHECK(inv.lines[5].net_amount == "2389.44");
	// Platnosc/Zaplacono 1, DataZaplaty, FormaPlatnosci 7 (mobile -> 68)
	CHECK(inv.ksef.payment.paid == "true");
	CHECK(inv.ksef.payment.paid_date == "2025-07-17");
	CHECK(inv.payment.means_code == "68");
	// P_13_1 10652.38, P_14_1 2450.05, P_15 13102.43; no Rozliczenie: payable = P_15
	CHECK(inv.vat_breakdown.size() == 1);
	CHECK(inv.totals.payable == "13102.43");
}

TEST_CASE("KSeF official sample: Podmiot3 roles, references, per-unit P_10, a deduction, a factor account", "[ksef][map]") {
	std::vector<Diagnostic> w;
	auto inv = MapFile(OFFICIAL + "cs-KSeF.Client.Tests.Core-invoice-template-fa-3-with-multiple-Subject3.xml", w);
	// Podmiot3 x2, Rola 8 (JST recipient): no UNTDID 3035 code
	REQUIRE(inv.other_parties.size() == 2);
	CHECK(inv.other_parties[0].role == "KSEF-8");
	CHECK(inv.other_parties[0].ksef.role_code == "8");
	CHECK(inv.other_parties[0].party.name == "Szkoła Podstawowa w Bzdziszewie");
	CHECK(inv.other_parties[0].party.vat_id == "PL5555555555");
	CHECK(inv.other_parties[0].party.address.postcode == "00-007");
	CHECK(inv.other_parties[0].party.address.city == "Bzdziszewo");
	CHECK(inv.other_parties[0].party.contact.email == "sp@bzdziszewo.p");
	CHECK(inv.other_parties[1].party.name == "Szkoła Podstawowa w Przykładowie");
	// Fa/WZ, WarunkiTransakcji/Zamowienia/NrZamowienia
	CHECK(inv.despatch_advice_reference == "44343434/2026");
	CHECK(inv.purchase_order_reference == "4354343");
	// FaWiersz[1]: UU_ID, P_6A, CN
	REQUIRE(inv.lines.size() == 3);
	CHECK(inv.lines[0].id == "aaaa111133339990");
	CHECK(inv.lines[0].period_start == "2026-01-03");
	CHECK(inv.lines[0].period_end == "2026-01-03");
	REQUIRE(inv.lines[0].item.classifications.size() == 1);
	CHECK(inv.lines[0].item.classifications[0].scheme == "CN");
	CHECK(inv.lines[0].item.classifications[0].id == "8418 21 91");
	// FaWiersz[2]: P_8B 20, P_9A 1000, P_10 100, P_11 18000: 20 x 1000 - 100 != 18000 but 20 x (1000 - 100) = 18000,
	// so P_10 is read per unit: an allowance of 2000, said as map.assumed
	REQUIRE(inv.lines[1].allowances_charges.size() == 1);
	CHECK(!inv.lines[1].allowances_charges[0].is_charge);
	CHECK(inv.lines[1].allowances_charges[0].amount == "2000");
	CHECK(inv.lines[1].net_amount == "18000");
	auto *assumed = Find(w, "map.assumed");
	REQUIRE(assumed);
	CHECK(assumed->location == "/Faktura/Fa/FaWiersz[2]/P_10");
	// Rozliczenie/Odliczenia {1000, "nadwyżka salda nierozliczonych środków"}, DoZaplaty 63279.92; P_15 64279.92.
	// The deduction is not the prepaid marker: it is settlement. The XSD documents DoZaplaty as "Kwota należności do
	// zapłaty równa polu P_15 powiększonemu o Obciazenia i pomniejszonemu o Odliczenia": 64279.92 - 1000 = 63279.92
	// holds, so there is no map.totals.
	REQUIRE(inv.ksef.settlement.deductions.size() == 1);
	CHECK(inv.ksef.settlement.deductions[0].amount == "1000");
	CHECK(inv.totals.tax_inclusive == "64279.92");
	CHECK(inv.totals.payable == "63279.92");
	CHECK(inv.totals.prepaid.empty());
	CHECK_FALSE(Find(w, "map.totals"));
	// Platnosc/RachunekBankowyFaktora
	REQUIRE(inv.ksef.payment.factor_accounts.size() == 1);
	CHECK(inv.ksef.payment.factor_accounts[0].account_number == "73111111111111111111111111");
	CHECK(inv.ksef.payment.factor_accounts[0].name == "Bank Bankowości Bankowej S. A.");
	CHECK(inv.payment.accounts.empty());
}

TEST_CASE("KSeF ours: KOR reduction with StanPrzed is a 381 with positive amounts", "[ksef][map][kor]") {
	std::vector<Diagnostic> w;
	auto inv = MapFile(OURS + "kor_reduction.xml", w);
	CHECK(NoWarnings(w));
	// RodzajFaktury KOR, P_15 -405.90 <= 0
	CHECK(inv.type_code == "381");
	CHECK(inv.ksef.kind == "KOR");
	// Every amount negated: P_13_1 -330.00, P_14_1 -75.90, P_15 -405.90
	REQUIRE(inv.vat_breakdown.size() == 1);
	CHECK(inv.vat_breakdown[0].taxable == "330.00");
	CHECK(inv.vat_breakdown[0].tax == "75.90");
	CHECK(inv.totals.tax_inclusive == "405.90");
	CHECK(inv.totals.payable == "405.90");
	// Four FaWiersz, numbered 1, 1, 2, 2. A before line (StanPrzed 1: 3 x 90 = 270) is removed (-3, -270), then the
	// whole KOR is negated for 381: (3, 270). The after line (2, 180) becomes (-2, -180). Prices stay positive.
	REQUIRE(inv.lines.size() == 4);
	CHECK(inv.lines[0].id == "1");
	CHECK(inv.lines[0].ksef.before_correction == "true");
	CHECK(inv.lines[0].quantity == "3");
	CHECK(inv.lines[0].net_amount == "270");
	CHECK(inv.lines[0].price.net == "90");
	CHECK(inv.lines[1].id == "1");
	CHECK(inv.lines[1].ksef.before_correction.empty());
	CHECK(inv.lines[1].quantity == "-2");
	CHECK(inv.lines[1].net_amount == "-180");
	CHECK(inv.lines[2].quantity == "5");
	CHECK(inv.lines[2].net_amount == "600");
	CHECK(inv.lines[3].quantity == "-3");
	CHECK(inv.lines[3].net_amount == "-360");
	// so the lines add up to the bucket (BR-CO-10): 270 - 180 + 600 - 360 = 330
	CHECK(inv.totals.line_net == "330");
	// DaneFaKorygowanej: DataWystFaKorygowanej, NrFaKorygowanej, NrKSeFFaKorygowanej
	REQUIRE(inv.preceding_invoices.size() == 1);
	CHECK(inv.preceding_invoices[0].number == "FV/2026/09/017");
	CHECK(inv.preceding_invoices[0].issue_date == "2026-09-15");
	CHECK(inv.preceding_invoices[0].ksef_number == "1111111111-20260915-0A1B2C-3D4E5F-A1");
	// PrzyczynaKorekty, TypKorekty
	CHECK(inv.ksef.correction.reason == "Zwrot towaru");
	CHECK(inv.ksef.correction.type == "2");
	// Platnosc/RachunekBankowy: NrRB, SWIFT, NazwaBanku
	REQUIRE(inv.payment.accounts.size() == 1);
	CHECK(inv.payment.accounts[0].bic == "WBKPPLPP");
	// Podmiot2/Adres/AdresL2 "30-002 Kraków"
	CHECK(inv.buyer.address.city == "Kraków");
}

// the user's decision on the crew's F1: below zero is a 381, a zero sum (a data-only or balanced correction) a 384
TEST_CASE("KSeF: a KOR with P_15 exactly 0 is a 384, as written", "[ksef][map][kor]") {
	auto xml = Slurp(OURS + "kor_reduction.xml");
	ReplaceOnce(xml, "<P_15>-405.90</P_15>", "<P_15>0.00</P_15>");
	std::vector<Diagnostic> w;
	auto inv = MapString(xml, w);
	CHECK(inv.type_code == "384");
	CHECK(inv.totals.tax_inclusive == "0.00");
}

TEST_CASE("KSeF ours: KOR increase with separately numbered StanPrzed is a 384 of differences", "[ksef][map][kor]") {
	std::vector<Diagnostic> w;
	auto inv = MapFile(OURS + "kor_increase.xml", w);
	CHECK(NoWarnings(w));
	// P_15 216.00 > 0
	CHECK(inv.type_code == "384");
	// P_13_2 200.00, P_14_2 16.00; lines P_12 8
	REQUIRE(inv.vat_breakdown.size() == 1);
	CHECK(inv.vat_breakdown[0].category == "S");
	CHECK(inv.vat_breakdown[0].rate == "8");
	CHECK(inv.vat_breakdown[0].taxable == "200.00");
	CHECK(inv.vat_breakdown[0].tax == "16.00");
	// before (StanPrzed, NrWierszaFa 1): 10 x 100 = 1000 removed -> (-10, -1000); after (NrWierszaFa 2): (10, 1200)
	REQUIRE(inv.lines.size() == 2);
	CHECK(inv.lines[0].id == "1");
	CHECK(inv.lines[0].quantity == "-10");
	CHECK(inv.lines[0].net_amount == "-1000");
	CHECK(inv.lines[0].ksef.before_correction == "true");
	CHECK(inv.lines[1].id == "2");
	CHECK(inv.lines[1].net_amount == "1200");
	// DaneFaKorygowanej/NrKSeFN 1: no KSeF number
	REQUIRE(inv.preceding_invoices.size() == 1);
	CHECK(inv.preceding_invoices[0].number == "FV/2026/09/031");
	CHECK(inv.preceding_invoices[0].ksef_number.empty());
	CHECK(inv.ksef.correction.type == "1");
	CHECK(inv.totals.payable == "216.00");
}

TEST_CASE("KSeF ours: ZAL without lines takes the bucket rate from Zamowienie/P_12Z", "[ksef][map]") {
	std::vector<Diagnostic> w;
	auto inv = MapFile(OURS + "zal.xml", w);
	CHECK(NoWarnings(w));
	CHECK(inv.type_code == "386");
	CHECK(inv.ksef.kind == "ZAL");
	CHECK(inv.lines.empty());
	// P_13_1 1000.00, P_14_1 230.00, Zamowienie/ZamowienieWiersz/P_12Z 23
	REQUIRE(inv.vat_breakdown.size() == 1);
	CHECK(inv.vat_breakdown[0].category == "S");
	CHECK(inv.vat_breakdown[0].rate == "23");
	CHECK(inv.vat_breakdown[0].taxable == "1000.00");
	CHECK(inv.totals.tax_inclusive == "1230.00");
	CHECK(inv.totals.payable == "1230.00");
	CHECK(inv.delivery.date == "2026-08-08");
	CHECK(inv.ksef.payment.paid == "true");
	// Zamowienie has no column: raw, Info
	auto *nc = Find(w, "map.not_carried");
	REQUIRE(nc);
	CHECK(nc->message.find("Zamowienie") != std::string::npos);
}

TEST_CASE("KSeF: a bucket without lines takes its rate from P_14/P_13, else map.ksef_rate", "[ksef][map]") {
	auto xml = Slurp(OURS + "zal.xml");
	auto start = xml.find("\t\t<Zamowienie>");
	auto end = xml.find("</Zamowienie>");
	REQUIRE(start != std::string::npos);
	xml.erase(start, end + std::string("</Zamowienie>\n").size() - start);
	std::vector<Diagnostic> w;
	auto inv = MapString(xml, w); // 230.00 / 1000.00 = 0.23: only 23 of bucket 1 (23, 22) fits within 0.01
	REQUIRE(inv.vat_breakdown.size() == 1);
	CHECK(inv.vat_breakdown[0].rate == "23");
	CHECK(!Find(w, "map.ksef_rate"));

	ReplaceOnce(xml, "<P_14_1>230.00</P_14_1>", "<P_14_1>225.00</P_14_1>"); // 22.5 %: neither 23 nor 22
	w.clear();
	inv = MapString(xml, w);
	REQUIRE(inv.vat_breakdown.size() == 1);
	CHECK(inv.vat_breakdown[0].category == "S");
	CHECK(inv.vat_breakdown[0].rate.empty());
	auto *r = Find(w, "map.ksef_rate");
	REQUIRE(r);
	CHECK(r->location == "/Faktura/Fa/P_14_1");
}

TEST_CASE("KSeF ours: ROZ shows the full value in lines, the remaining value in buckets", "[ksef][map]") {
	std::vector<Diagnostic> w;
	auto inv = MapFile(OURS + "roz.xml", w);
	CHECK(NoWarnings(w));
	CHECK(inv.type_code == "380");
	CHECK(inv.ksef.kind == "ROZ");
	// FaWiersz: 1 x 5000, P_11 5000.00, P_12 23 -> vat_breakdown from the lines
	REQUIRE(inv.vat_breakdown.size() == 1);
	CHECK(inv.vat_breakdown[0].taxable == "5000.00");
	CHECK(inv.vat_breakdown[0].tax == "1150.00");
	CHECK(inv.totals.tax_inclusive == "6150.00");
	// P_13_1 4000.00 / P_14_1 920.00 -> ksef.remaining
	REQUIRE(inv.ksef.remaining.size() == 1);
	CHECK(inv.ksef.remaining[0].category == "S");
	CHECK(inv.ksef.remaining[0].rate == "23");
	CHECK(inv.ksef.remaining[0].taxable == "4000.00");
	CHECK(inv.ksef.remaining[0].tax == "920.00");
	// prepaid = full gross 6150.00 - P_15 4920.00
	CHECK(inv.totals.prepaid == "1230.00");
	CHECK(inv.totals.payable == "4920.00");
	// FakturaZaliczkowa/NrKSeFFaZaliczkowej
	REQUIRE(inv.ksef.advance.invoices.size() == 1);
	CHECK(inv.ksef.advance.invoices[0].ksef_number == "1111111111-20260810-1F2E3D-4C5B6A-7E");
	CHECK(inv.ksef.advance.invoices[0].number.empty());
}

TEST_CASE("KSeF ours: EUR invoice with the tax in PLN", "[ksef][map]") {
	std::vector<Diagnostic> w;
	auto inv = MapFile(OURS + "eur.xml", w);
	CHECK(NoWarnings(w));
	// KodWaluty EUR, P_14_1W 980.97
	CHECK(inv.currency == "EUR");
	CHECK(inv.tax_currency == "PLN");
	CHECK(inv.totals.tax_in_tax_currency == "980.97");
	REQUIRE(inv.ksef.vat_pln.size() == 1);
	CHECK(inv.ksef.vat_pln[0].category == "S");
	CHECK(inv.ksef.vat_pln[0].rate == "23");
	CHECK(inv.ksef.vat_pln[0].tax == "980.97");
	// FaWiersz/KursWaluty 4.2651 on both lines
	CHECK(inv.ksef.exchange_rate == "4.2651");
	REQUIRE(inv.lines.size() == 2);
	CHECK(inv.lines[0].ksef.exchange_rate == "4.2651");
	// FaWiersz[1]/Indeks, GTIN
	CHECK(inv.lines[0].item.seller_item_id == "RF-70140");
	CHECK(inv.lines[0].item.standard_id.scheme == "0160");
	CHECK(inv.lines[0].item.standard_id.id == "05901234123457");
	// RachunekBankowy/NrRB PL61..., SWIFT: an IBAN this time
	REQUIRE(inv.payment.accounts.size() == 1);
	CHECK(inv.payment.accounts[0].iban == "PL61109010140000071219812874");
	CHECK(inv.payment.accounts[0].bic == "WBKPPLPP");
}

TEST_CASE("KSeF ours: np II to a German VAT payer is AE with reverse charge", "[ksef][map][buckets]") {
	std::vector<Diagnostic> w;
	auto inv = MapFile(OURS + "rc_eu.xml", w);
	CHECK(NoWarnings(w));
	// Podmiot2/DaneIdentyfikacyjne/KodUE DE, NrVatUE 123456789; Adres KodKraju DE, AdresL2 "80331 München"
	CHECK(inv.buyer.vat_id == "DE123456789");
	CHECK(inv.buyer.tax_number.empty());
	CHECK(inv.buyer.address.country == "DE");
	REQUIRE(inv.buyer.address.lines.size() == 2);
	CHECK(inv.buyer.address.lines[1] == "80331 München");
	CHECK(inv.buyer.address.postcode.empty()); // the split is only for PL
	CHECK(inv.buyer.address.city.empty());
	// P_13_9 4000.00, line P_12 np II, Adnotacje/P_18 1
	REQUIRE(inv.vat_breakdown.size() == 1);
	CHECK(inv.vat_breakdown[0].category == "AE");
	CHECK(inv.vat_breakdown[0].rate == "0");
	CHECK(inv.vat_breakdown[0].taxable == "4000.00");
	CHECK(inv.vat_breakdown[0].tax == "0");
	REQUIRE(inv.lines.size() == 1);
	CHECK(inv.lines[0].vat.category == "AE");
	CHECK(inv.lines[0].ksef.supply == "services");
	CHECK(inv.ksef.annotations.reverse_charge == "true");
	CHECK(inv.totals.payable == "4000.00");
}

TEST_CASE("KSeF ours: oo is domestic reverse charge AE", "[ksef][map][buckets]") {
	std::vector<Diagnostic> w;
	auto inv = MapFile(OURS + "rc_pl.xml", w);
	CHECK(NoWarnings(w));
	// P_13_10 12000.00, P_12 oo
	REQUIRE(inv.vat_breakdown.size() == 1);
	CHECK(inv.vat_breakdown[0].category == "AE");
	CHECK(inv.vat_breakdown[0].taxable == "12000.00");
	CHECK(inv.lines[0].vat.category == "AE");
	CHECK(inv.lines[0].vat.rate == "0");
	CHECK(inv.ksef.annotations.reverse_charge == "true");
}

TEST_CASE("KSeF ours: OSS bucket 5 with P_12_XII", "[ksef][map][buckets]") {
	std::vector<Diagnostic> w;
	auto inv = MapFile(OURS + "oss.xml", w);
	CHECK(NoWarnings(w));
	// P_13_5 200.00, P_14_5 38.00, FaWiersz/P_12_XII 19, Procedura WSTO_EE
	REQUIRE(inv.vat_breakdown.size() == 1);
	CHECK(inv.vat_breakdown[0].category == "S");
	CHECK(inv.vat_breakdown[0].rate == "19");
	CHECK(inv.vat_breakdown[0].taxable == "200.00");
	CHECK(inv.vat_breakdown[0].tax == "38.00");
	REQUIRE(inv.lines.size() == 1);
	CHECK(inv.lines[0].vat.rate == "19");
	CHECK(inv.lines[0].ksef.oss == "true");
	CHECK(inv.lines[0].ksef.procedure == "WSTO_EE");
	// Podmiot2/DaneIdentyfikacyjne/BrakID 1: no identifier
	CHECK(inv.buyer.name == "Anna Schmidt");
	CHECK(inv.buyer.vat_id.empty());
	CHECK(inv.buyer.tax_number.empty());
}

TEST_CASE("KSeF ours: margin scheme is E with VATEX-EU-F and gross line values", "[ksef][map][buckets]") {
	std::vector<Diagnostic> w;
	auto inv = MapFile(OURS + "margin.xml", w);
	CHECK(NoWarnings(w));
	// P_13_11 1500.00, Adnotacje/PMarzy/P_PMarzy_3_1 (second-hand goods)
	REQUIRE(inv.vat_breakdown.size() == 1);
	CHECK(inv.vat_breakdown[0].category == "E");
	CHECK(inv.vat_breakdown[0].rate == "0");
	CHECK(inv.vat_breakdown[0].taxable == "1500.00");
	CHECK(inv.vat_breakdown[0].exemption_code == "VATEX-EU-F");
	CHECK(inv.ksef.annotations.margin_scheme == "second_hand");
	// FaWiersz: P_9B 1500, P_11A 1500.00, no P_11 and no P_12
	REQUIRE(inv.lines.size() == 1);
	CHECK(inv.lines[0].vat.category == "E");
	CHECK(inv.lines[0].net_amount == "1500.00");
	CHECK(inv.lines[0].price.net == "1500");
	CHECK(inv.lines[0].ksef.gross_price == "1500");
	CHECK(inv.lines[0].ksef.gross_amount == "1500.00");
}

TEST_CASE("KSeF ours: four buckets, Podmiot3 roles, prepaid in Rozliczenie, notes, references", "[ksef][map]") {
	std::vector<Diagnostic> w;
	auto inv = MapFile(OURS + "mixed.xml", w);
	// Podmiot1/NrEORI, DaneKontaktowe
	CHECK(inv.ksef.seller_eori == "PL111111111100000");
	CHECK(inv.seller.contact.phone == "+48221234567");
	// Podmiot2/Adres/AdresL2 "skr. poczt. 12, 31-001 Kraków" does not match ^\d{2}-\d{3} (.+)$: not split
	REQUIRE(inv.buyer.address.lines.size() == 2);
	CHECK(inv.buyer.address.lines[1] == "skr. poczt. 12, 31-001 Kraków");
	CHECK(inv.buyer.address.postcode.empty());
	CHECK(inv.buyer.address.city.empty());
	CHECK(inv.ksef.buyer_customer_number == "K-0042");
	CHECK(inv.ksef.buyer_id == "HPL-1");
	CHECK(inv.ksef.buyer_eori == "PL222222222200000");
	// Podmiot3[1] Rola 1 (factor), [2] Rola 6 (payer: UNTDID 3035 PR) in CZ, [3] Rola 4 Udzial 50, [4] RolaInna
	REQUIRE(inv.other_parties.size() == 4);
	CHECK(inv.other_parties[0].role == "KSEF-1");
	CHECK(inv.other_parties[0].party.vat_id == "PL4444444444");
	CHECK(inv.other_parties[1].role == "PR");
	CHECK(inv.other_parties[1].ksef.role_code == "6");
	CHECK(inv.other_parties[1].party.vat_id == "CZ12345678");
	CHECK(inv.other_parties[1].party.address.country == "CZ");
	CHECK(inv.other_parties[1].party.address.postcode.empty()); // "11-000 Praha 1" outside PL: not split
	CHECK(inv.other_parties[2].role == "KSEF-4");
	CHECK(inv.other_parties[2].ksef.share == "50");
	CHECK(inv.other_parties[2].ksef.customer_number == "K-0043");
	CHECK(inv.other_parties[2].ksef.buyer_id == "HPL-2");
	CHECK(inv.other_parties[3].role == "KSEF-OTHER");
	CHECK(inv.other_parties[3].ksef.role_code.empty());
	CHECK(inv.other_parties[3].ksef.role_text == "Biuro rachunkowe nabywcy");
	// PodmiotUpowazniony with RolaPU 3 -> tax_representative
	CHECK(inv.tax_representative.name == "Przedstawiciel Podatkowy Sp. z o.o.");
	CHECK(inv.tax_representative.vat_id == "PL5555555555");
	// Fa/WZ, WarunkiTransakcji/Umowy/NrUmowy, Zamowienia/NrZamowienia
	CHECK(inv.despatch_advice_reference == "WZ/2026/10/77");
	CHECK(inv.contract_reference == "UM/2026/7");
	CHECK(inv.purchase_order_reference == "ZAM/2026/118");
	// buckets in order 1 (23), 2 (8), 3 (5), 7 (zw, Zwolnienie/P_19A)
	REQUIRE(inv.vat_breakdown.size() == 4);
	CHECK(inv.vat_breakdown[0].rate == "23");
	CHECK(inv.vat_breakdown[0].tax == "2760.00");
	CHECK(inv.vat_breakdown[1].rate == "8");
	CHECK(inv.vat_breakdown[1].taxable == "800.00");
	CHECK(inv.vat_breakdown[2].rate == "5");
	CHECK(inv.vat_breakdown[2].tax == "10.00");
	CHECK(inv.vat_breakdown[3].category == "E");
	CHECK(inv.vat_breakdown[3].taxable == "500.00");
	CHECK(inv.vat_breakdown[3].exemption_reason == "art. 43 ust. 1 pkt 29 lit. c ustawy");
	CHECK(inv.ksef.annotations.exemption_basis_act == "art. 43 ust. 1 pkt 29 lit. c ustawy");
	CHECK(inv.ksef.annotations.split_payment == "true");
	// FP 1
	CHECK(inv.ksef.fiscal_receipt == "true");
	// Fa/DodatkowyOpis Klucz Uwagi -> a note without subject; the one with NrWiersza 2 goes to that line
	REQUIRE(inv.notes.size() == 1);
	CHECK(inv.notes[0].subject_code.empty());
	CHECK(inv.notes[0].text == "Dostawa w dwóch partiach");
	REQUIRE(inv.lines.size() == 4);
	REQUIRE(inv.lines[1].notes.size() == 1);
	CHECK(inv.lines[1].notes[0].subject_code == "Kolor nici");
	CHECK(inv.lines[1].notes[0].text == "granatowy");
	// FaWiersz[1]: UU_ID A-1, Indeks, PKWiU, P_12_Zal_15 1, GTU_06
	CHECK(inv.lines[0].id == "A-1");
	CHECK(inv.lines[0].item.seller_item_id == "TK-OB-140");
	REQUIRE(inv.lines[0].item.classifications.size() == 1);
	CHECK(inv.lines[0].item.classifications[0].scheme == "PKWiU");
	CHECK(inv.lines[0].item.classifications[0].id == "13.20.4");
	CHECK(inv.lines[0].ksef.annex15 == "true");
	CHECK(inv.lines[0].ksef.gtu == "GTU_06");
	// FaWiersz[2]: 10 x 85 - P_10 50 = P_11 800: one line allowance of 50
	REQUIRE(inv.lines[1].allowances_charges.size() == 1);
	CHECK(inv.lines[1].allowances_charges[0].amount == "50");
	CHECK(inv.lines[3].vat.category == "E");
	// Rozliczenie: Odliczenia "Zapłacono wcześniej (BT-113)" 1000.00 -> prepaid; Obciazenia -> settlement;
	// DoZaplaty 15359.00 = P_15 16334.00 + Obciazenia 25.00 - Odliczenia 1000.00 (the XSD's rule for DoZaplaty)
	CHECK(inv.totals.tax_inclusive == "16334.00");
	CHECK(inv.totals.prepaid == "1000.00");
	CHECK(inv.totals.payable == "15359.00");
	REQUIRE(inv.ksef.settlement.charges.size() == 1);
	CHECK(inv.ksef.settlement.charges[0].amount == "25.00");
	CHECK(inv.ksef.settlement.charges[0].reason == "Opłata za transport");
	CHECK(inv.ksef.settlement.deductions.empty());
	CHECK_FALSE(Find(w, "map.totals"));
	// Platnosc: RachunekBankowyFaktora, Skonto
	REQUIRE(inv.ksef.payment.factor_accounts.size() == 1);
	CHECK(inv.ksef.payment.factor_accounts[0].account_number == "27114020040000300201355387");
	CHECK(inv.ksef.payment.discount_terms == "zapłata w 7 dni");
	CHECK(inv.ksef.payment.discount_amount == "2%");
	// Stopka/Informacje/StopkaFaktury
	CHECK(inv.seller.legal_info.rfind("Sąd Rejonowy", 0) == 0);
}

TEST_CASE("KSeF payment means: the inverse of decision 8", "[ksef][map]") {
	auto base = Slurp(OURS + "kor_increase.xml");
	auto with = [&](const std::string &platnosc) {
		auto xml = base;
		ReplaceOnce(xml, "\t</Fa>", "\t\t<Platnosc>" + platnosc + "</Platnosc>\n\t</Fa>");
		std::vector<Diagnostic> w;
		return MapString(xml, w).payment;
	};
	CHECK(with("<FormaPlatnosci>1</FormaPlatnosci>").means_code == "10");
	CHECK(with("<FormaPlatnosci>2</FormaPlatnosci>").means_code == "48");
	CHECK(with("<FormaPlatnosci>4</FormaPlatnosci>").means_code == "20");
	auto voucher = with("<FormaPlatnosci>3</FormaPlatnosci>");
	CHECK(voucher.means_code.empty());
	CHECK(voucher.means_text == "Bon");
	CHECK(with("<FormaPlatnosci>5</FormaPlatnosci>").means_text == "Kredyt");
	auto other = with("<PlatnoscInna>1</PlatnoscInna><OpisPlatnosci>57 Standing agreement</OpisPlatnosci>");
	CHECK(other.means_code == "57");
	CHECK(other.means_text == "Standing agreement");
	auto free_text = with("<PlatnoscInna>1</PlatnoscInna><OpisPlatnosci>Kompensata</OpisPlatnosci>");
	CHECK(free_text.means_code.empty());
	CHECK(free_text.means_text == "Kompensata");
}

TEST_CASE("KSeF: every committed and hand-written sample maps without an error", "[ksef][map]") {
	for (auto &path : {OFFICIAL + "cs-KSeF.Client.Tests.Core-invoice-template-fa-3-with-attachment.xml",
	                   OFFICIAL + "cs-KSeF.Client.Tests.Core-invoice-template-fa-3-with-disallowed-unicode-characters.xml",
	                   OFFICIAL + "java-invoices-invoice-template-fa-3-with-custom-subject_3.xml",
	                   OFFICIAL + "java-invoices-invoice-template_v3.xml", OURS + "mixed.xml"}) {
		std::vector<Diagnostic> w;
		auto inv = MapFile(path, w);
		CHECK(!inv.number.empty());
		CHECK(!inv.vat_breakdown.empty());
		for (auto &d : w) {
			CHECK(d.severity != Severity::Error);
		}
	}
}

TEST_CASE("KSeF hostile: a Faktura without Fa or parties maps to an empty invoice, no crash", "[ksef][hostile]") {
	std::vector<Diagnostic> w;
	auto inv = MapString("<Faktura xmlns=\"http://crd.gov.pl/wzor/2025/06/25/13775/\"><Fa/></Faktura>", w);
	CHECK(inv.number.empty());
	CHECK(inv.lines.empty());
	CHECK(inv.vat_breakdown.empty());
	inv = MapString("<Faktura xmlns=\"http://crd.gov.pl/wzor/2025/06/25/13775/\"/>", w);
	CHECK(inv.lines.empty());
}

TEST_CASE("KSeF hostile: values that are not numbers, dates or codes stay text, never crash", "[ksef][hostile]") {
	auto xml = Slurp(OURS + "kor_reduction.xml");
	ReplaceOnce(xml, "<P_15>-405.90</P_15>", "<P_15>minus sto</P_15>");
	ReplaceOnce(xml, "<DataWytworzeniaFa>2026-10-02T08:30:00Z</DataWytworzeniaFa>",
	            "<DataWytworzeniaFa>2026-13-45T99:99:99+99:99</DataWytworzeniaFa>");
	ReplaceOnce(xml, "<P_12>23</P_12>", "<P_12>99</P_12>");
	ReplaceOnce(xml, "<P_8B>3</P_8B>", "<P_8B>1e5</P_8B>");
	std::vector<Diagnostic> w;
	auto inv = MapString(xml, w);
	CHECK(inv.ksef.generated_at == "2026-13-45T99:99:99+99:99"); // the SQL layer reports it (map.value)
	CHECK(inv.type_code == "384"); // P_15 is no number, so it is not <= 0
	auto *v = Find(w, "map.value");
	REQUIRE(v);
	CHECK(v->location == "/Faktura/Fa/FaWiersz[1]/P_12");
}

TEST_CASE("KSeF: a timestamp with an offset is converted to UTC, across midnight", "[ksef][map]") {
	auto xml = Slurp(OURS + "kor_increase.xml");
	ReplaceOnce(xml, "2026-10-02T08:30:00Z", "2026-01-01T00:30:00.5+02:00");
	std::vector<Diagnostic> w;
	CHECK(MapString(xml, w).ksef.generated_at == "2025-12-31 22:30:00.5");
}

TEST_CASE("KSeF hostile: 10 000 lines sharing a number and 10 000 line notes map in linear time", "[ksef][hostile]") {
	std::string xml = "<Faktura xmlns=\"http://crd.gov.pl/wzor/2025/06/25/13775/\"><Fa><KodWaluty>PLN</KodWaluty>"
	                  "<P_13_1>10000</P_13_1><P_14_1>2300</P_14_1><P_15>12300</P_15><RodzajFaktury>VAT</RodzajFaktury>";
	for (int i = 0; i < 10000; i++) {
		xml += "<DodatkowyOpis><NrWiersza>1</NrWiersza><Klucz>k</Klucz><Wartosc>v</Wartosc></DodatkowyOpis>";
	}
	for (int i = 0; i < 10000; i++) {
		xml += "<FaWiersz><NrWierszaFa>1</NrWierszaFa><P_8B>1</P_8B><P_9A>1</P_9A><P_11>1</P_11><P_12>23</P_12></FaWiersz>";
	}
	xml += "</Fa></Faktura>";
	std::vector<Diagnostic> w;
	auto inv = MapString(xml, w);
	REQUIRE(inv.lines.size() == 10000);
	CHECK(inv.lines[0].notes.size() == 10000);
	CHECK(inv.totals.line_net == "10000");
	CHECK(inv.vat_breakdown[0].rate == "23");
}

TEST_CASE("KSeF: map.totals only when DoZaplaty breaks the XSD's rule P_15 + Obciazenia - Odliczenia", "[ksef][map]") {
	// schemat_FA(3), DoZaplaty: "Kwota należności do zapłaty równa polu P_15 powiększonemu o Obciazenia i
	// pomniejszonemu o Odliczenia". mixed.xml: 16334.00 + 25.00 - 1000.00 = 15359.00.
	std::vector<Diagnostic> w;
	MapFile(OURS + "mixed.xml", w);
	CHECK_FALSE(Find(w, "map.totals"));
	// the same file with DoZaplaty 15000.00: 359.00 short, both values kept
	auto xml = Slurp(OURS + "mixed.xml");
	ReplaceOnce(xml, "<DoZaplaty>15359.00</DoZaplaty>", "<DoZaplaty>15000.00</DoZaplaty>");
	std::vector<Diagnostic> w2;
	auto inv = MapString(xml, w2);
	CHECK(inv.totals.payable == "15000.00");
	auto *t = Find(w2, "map.totals");
	REQUIRE(t);
	CHECK(t->location == "/Faktura/Fa/Rozliczenie/DoZaplaty");
	CHECK(t->message.find("15359.00") != std::string::npos);
	// a SumaOdliczen that is not the sum of its Odliczenia is a map.totals as well
	xml = Slurp(OURS + "mixed.xml");
	ReplaceOnce(xml, "<SumaOdliczen>1000.00</SumaOdliczen>", "<SumaOdliczen>900.00</SumaOdliczen>");
	std::vector<Diagnostic> w3;
	MapString(xml, w3);
	auto *s = Find(w3, "map.totals");
	REQUIRE(s);
	CHECK(s->location == "/Faktura/Fa/Rozliczenie/SumaOdliczen");
}

TEST_CASE("KSeF: no official template reads with map.totals", "[ksef][map]") {
	for (auto &e : std::filesystem::directory_iterator(OFFICIAL)) {
		std::vector<Diagnostic> w;
		MapFile(e.path().string(), w);
		INFO(e.path().string());
		CHECK_FALSE(Find(w, "map.totals"));
	}
}
