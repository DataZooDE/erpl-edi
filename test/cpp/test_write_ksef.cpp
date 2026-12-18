// KSeF FA(3) writer (ADR 0009 decisions 1-9). Expected element values are worked out by hand from the input rows
// (amounts, buckets, signs) and quoted with their FA(3) element; nothing is taken from the writer. Every written file
// must also pass the FA(3) schema inside WriteKsefInvoice (write.schema) and the read-back (write.internal).

#include "catch.hpp"
#include "edi_complete.hpp"
#include "edi_document.hpp"
#include "edi_map.hpp"
#include "edi_project_ksef.hpp"
#include "edi_write_ksef.hpp"
#include "edi_xml.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

using namespace edi;

namespace {

WriteRequest Ksef(bool lossy = false) {
	return ParseWriteRequest("ksef", "", lossy);
}

Party Pl(const std::string &name, const std::string &nip, const std::string &street, const std::string &postcode,
         const std::string &city) {
	Party p;
	p.name = name;
	p.vat_id = "PL" + nip;
	p.address.lines = {street};
	p.address.postcode = postcode;
	p.address.city = city;
	p.address.country = "PL";
	return p;
}

InvoiceLine Line(const std::string &id, const std::string &name, const std::string &qty, const std::string &price,
                 const std::string &category, const std::string &rate) {
	InvoiceLine l;
	l.id = id;
	l.item.name = name;
	l.quantity = qty;
	l.unit = "H87";
	l.price.net = price;
	l.vat = {category, rate};
	return l;
}

//! A domestic billing row: 10 x 120.00 at 23 % and 4 x 50.00 at 8 %, paid by transfer.
Invoice Billing() {
	Invoice v;
	v.number = "FV/2026/12/001";
	v.issue_date = "2026-12-15";
	v.due_date = "2027-01-14";
	v.currency = "PLN";
	v.delivery.date = "2026-12-10";
	v.seller = Pl("Tekstylia Domowe Sp. z o.o.", "1111111111", "ul. Marszałkowska 10/12", "00-590", "Warszawa");
	v.buyer = Pl("Hotel Pod Lipami", "2222222222", "ul. Lipowa 7", "31-001", "Kraków");
	v.payment.means_code = "58";
	v.payment.accounts.push_back({"PL61109010140000071219812874", "", "", ""});
	v.lines.push_back(Line("1", "Zasłony", "10", "120.00", "S", "23"));
	v.lines.push_back(Line("2", "Pościel", "4", "50.00", "S", "8"));
	v.ksef.generated_at = "2026-12-16 09:00:00";
	return v;
}

KsefOptions Options() {
	return KsefOptions();
}

const Diagnostic *Find(const std::vector<Diagnostic> &w, const std::string &rule, const std::string &location = "") {
	for (auto &d : w) {
		if (d.rule == rule && (location.empty() || d.location == location)) {
			return &d;
		}
	}
	return nullptr;
}

size_t Count(const std::vector<Diagnostic> &w, const std::string &rule) {
	return size_t(std::count_if(w.begin(), w.end(), [&](const Diagnostic &d) { return d.rule == rule; }));
}

bool Has(const std::string &xml, const std::string &part) {
	return xml.find(part) != std::string::npos;
}

std::string Errors(const WriteOutcome &o) {
	std::string s;
	for (auto &d : o.problems) {
		if (d.severity == Severity::Error) {
			s += d.rule + " " + d.location + ": " + d.message + "\n";
		}
	}
	return s;
}

Invoice ReadBack(const std::string &xml, std::vector<Diagnostic> &w) {
	ParseContext ctx;
	auto doc = ParseXml(ByteView(reinterpret_cast<const uint8_t *>(xml.data()), xml.size()), ctx);
	return MapKsefInvoice(doc, w);
}

//! WriteKsefInvoice; with ERPL_EDI_ORACLE_DIR set, every file written is kept there for xmllint (scripts/oracle_ksef.sh).
WriteOutcome Kept(const Invoice &v, const WriteRequest &r, const KsefOptions &o) {
	auto out = WriteKsefInvoice(v, r, o);
	static int n = 0;
	const char *dir = std::getenv("ERPL_EDI_ORACLE_DIR");
	if (dir != nullptr && out.ok()) {
		std::ofstream f(std::string(dir) + "/ksef_" + std::to_string(++n) + ".xml", std::ios::binary);
		f << out.payload;
	}
	return out;
}

std::string Slurp(const std::string &path) {
	std::ifstream f(path, std::ios::binary);
	std::stringstream s;
	s << f.rdbuf();
	return s.str();
}

} // namespace

TEST_CASE("KSeF write: a domestic billing row in two buckets, schema-valid and read back", "[ksef][write]") {
	auto o = Kept(Billing(), Ksef(), Options());
	INFO(Errors(o));
	REQUIRE(o.ok());
	auto &x = o.payload;
	CHECK(Has(x, "<Faktura xmlns=\"http://crd.gov.pl/wzor/2025/06/25/13775/\">"));
	CHECK(Has(x, "<KodFormularza kodSystemowy=\"FA (3)\" wersjaSchemy=\"1-0E\">FA</KodFormularza>"));
	CHECK(Has(x, "<DataWytworzeniaFa>2026-12-16T09:00:00Z</DataWytworzeniaFa>"));
	CHECK(Has(x, "<SystemInfo>erpl_edi</SystemInfo>"));
	// decision 7: NIP from vat_id without the PL prefix
	CHECK(Has(x, "<NIP>1111111111</NIP>"));
	CHECK(Has(x, "<NIP>2222222222</NIP>"));
	// decision 2: AdresL1 = the lines, AdresL2 = postcode city
	CHECK(Has(x, "<AdresL1>ul. Marszałkowska 10/12</AdresL1>"));
	CHECK(Has(x, "<AdresL2>00-590 Warszawa</AdresL2>"));
	CHECK(Has(x, "<P_2>FV/2026/12/001</P_2>"));
	CHECK(Has(x, "<P_6>2026-12-10</P_6>"));
	// decision 4: 10 x 120.00 = 1200.00 at 23 % (276.00), 4 x 50.00 = 200.00 at 8 % (16.00); P_15 = 1692.00
	CHECK(Has(x, "<P_13_1>1200.00</P_13_1>"));
	CHECK(Has(x, "<P_14_1>276.00</P_14_1>"));
	CHECK(Has(x, "<P_13_2>200.00</P_13_2>"));
	CHECK(Has(x, "<P_14_2>16.00</P_14_2>"));
	CHECK(Has(x, "<P_15>1692.00</P_15>"));
	CHECK(Has(x, "<RodzajFaktury>VAT</RodzajFaktury>"));
	CHECK(Has(x, "<P_12>23</P_12>"));
	CHECK(Has(x, "<P_12>8</P_12>"));
	// decision 8: 58 is a transfer, 6
	CHECK(Has(x, "<FormaPlatnosci>6</FormaPlatnosci>"));
	CHECK(Has(x, "<NrRB>PL61109010140000071219812874</NrRB>"));
	CHECK(Has(x, "<Termin>2027-01-14</Termin>"));
	// decision 6, step 4: every annotation no fact decides is "no", each with Info write.defaulted
	CHECK(Has(x, "<P_16>2</P_16>"));
	CHECK(Has(x, "<P_17>2</P_17>"));
	CHECK(Has(x, "<P_18>2</P_18>"));
	CHECK(Has(x, "<P_18A>2</P_18A>"));
	CHECK(Has(x, "<P_19N>1</P_19N>"));
	CHECK(Has(x, "<P_22N>1</P_22N>"));
	CHECK(Has(x, "<P_23>2</P_23>"));
	CHECK(Has(x, "<P_PMarzyN>1</P_PMarzyN>"));
	CHECK(Has(x, "<JST>2</JST>"));
	CHECK(Has(x, "<GV>2</GV>"));
	CHECK(Count(o.problems, "write.defaulted") == 10);
	auto *d = Find(o.problems, "write.defaulted", "ksef.annotations.cash_accounting");
	REQUIRE(d);
	CHECK(d->severity == Severity::Info);
	CHECK(d->message.find("not tax advice") != std::string::npos);
	// read back
	std::vector<Diagnostic> w;
	auto back = ReadBack(x, w);
	CHECK(back.number == "FV/2026/12/001");
	CHECK(back.type_code == "380");
	CHECK(back.totals.payable == "1692.00");
	REQUIRE(back.vat_breakdown.size() == 2);
	CHECK(back.vat_breakdown[0].rate == "23");
	CHECK(back.payment.means_code == "30");
	CHECK(back.seller.address.postcode == "00-590");
	CHECK(back.seller.address.city == "Warszawa");
}

TEST_CASE("KSeF write: the invoice's envelope is provenance, like profile: no note, no problem", "[ksef][write]") {
	auto v = Billing();
	v.envelope.sender = {"LS", "S4DCLNT100"};
	v.envelope.control_reference = "0000000000421337";
	v.envelope.test = true;
	auto o = Kept(v, Ksef(), Options());
	INFO(Errors(o));
	REQUIRE(o.ok());
	for (auto &d : o.problems) {
		CHECK(d.location.rfind("envelope", 0) != 0);
	}
	CHECK(!Has(o.payload, "S4DCLNT100"));
}

TEST_CASE("KSeF write: the guide 05 routing fields are write.not_carried until drop names them", "[ksef][write]") {
	auto v = Billing();
	v.buyer_reference = "04011000-12345-34";
	v.seller.electronic_address = {"EM", "rechnung@tekstylia.example"};
	v.buyer.electronic_address = {"EM", "eingang@podlipami.example"};
	auto o = Kept(v, Ksef(), Options());
	CHECK_FALSE(o.ok());
	auto *br = Find(o.problems, "write.not_carried", "buyer_reference");
	REQUIRE(br);
	CHECK(br->severity == Severity::Error);
	CHECK(br->message.find("drop ['buyer_reference']") != std::string::npos);
	CHECK(Find(o.problems, "write.not_carried", "seller.electronic_address"));
	CHECK(Find(o.problems, "write.not_carried", "buyer.electronic_address"));

	auto opt = Options();
	opt.drop = {"buyer_reference", "seller.electronic_address", "buyer.electronic_address"};
	auto dropped = Kept(v, Ksef(), opt);
	INFO(Errors(dropped));
	REQUIRE(dropped.ok());
	CHECK(Count(dropped.problems, "write.dropped") == 3);
	CHECK(Find(dropped.problems, "write.dropped", "buyer_reference")->severity == Severity::Info);
	CHECK_FALSE(Has(dropped.payload, "04011000-12345-34"));
	// allow_lossy instead of drop: a warning, written without it
	auto lossy = Kept(v, Ksef(true), Options());
	REQUIRE(lossy.ok());
	CHECK(Find(lossy.problems, "write.not_carried", "buyer_reference")->severity == Severity::Warning);
	CHECK(KsefDroppable("lines[].item.description"));
	CHECK_FALSE(KsefDroppable("number"));
}

TEST_CASE("KSeF write: a 381 credit note becomes KOR with negative amounts and reads back as 381", "[ksef][write]") {
	auto v = Billing();
	v.type_code = "381";
	v.number = "FK/2026/12/001";
	v.lines = {Line("1", "Zasłony, zwrot", "1", "90.00", "S", "23")};
	v.preceding_invoices.push_back({"FV/2026/09/017", "2026-09-15", ""});
	v.ksef.correction.reason = "Zwrot towaru";
	auto o = Kept(v, Ksef(), Options());
	INFO(Errors(o));
	REQUIRE(o.ok());
	auto &x = o.payload;
	// decision 3: every amount negated, the price stays positive (brochure example 23)
	CHECK(Has(x, "<RodzajFaktury>KOR</RodzajFaktury>"));
	CHECK(Has(x, "<P_8B>-1</P_8B>"));
	CHECK(Has(x, "<P_9A>90.00</P_9A>"));
	CHECK(Has(x, "<P_11>-90.00</P_11>"));
	CHECK(Has(x, "<P_13_1>-90.00</P_13_1>"));
	CHECK(Has(x, "<P_14_1>-20.70</P_14_1>"));
	CHECK(Has(x, "<P_15>-110.70</P_15>"));
	CHECK(Has(x, "<PrzyczynaKorekty>Zwrot towaru</PrzyczynaKorekty>"));
	CHECK(Has(x, "<NrFaKorygowanej>FV/2026/09/017</NrFaKorygowanej>"));
	CHECK(Has(x, "<NrKSeFN>1</NrKSeFN>"));
	std::vector<Diagnostic> w;
	auto back = ReadBack(x, w);
	CHECK(back.type_code == "381");
	CHECK(back.totals.payable == "110.70");
	CHECK(back.lines[0].quantity == "1");
	// no preceding invoice: a KOR needs one
	v.preceding_invoices.clear();
	auto missing = Kept(v, Ksef(), Options());
	CHECK(Find(missing.problems, "write.missing", "preceding_invoices"));
}

TEST_CASE("KSeF write: a document allowance becomes a marked line and reads back as the allowance", "[ksef][write]") {
	auto v = Billing();
	AllowanceCharge a;
	a.amount = "140.00";
	a.base_amount = "1400.00";
	a.percent = "10";
	a.reason = "Rabat sezonowy";
	a.reason_code = "95";
	a.vat_category = "S";
	a.vat_rate = "23";
	v.allowances_charges.push_back(a);
	auto o = Kept(v, Ksef(), Options());
	INFO(Errors(o));
	REQUIRE(o.ok());
	auto &x = o.payload;
	// decision 5: line 3 = the allowance, P_8B -1, P_9A the amount, P_11 negative; bucket 1 = 1200 - 140 = 1060.00,
	// VAT 23 % = 243.80; P_15 = 1060.00 + 243.80 + 200.00 + 16.00 = 1519.80
	CHECK(Has(x, "<NrWierszaFa>3</NrWierszaFa>"));
	CHECK(Has(x, "<P_7>Rabat sezonowy</P_7>"));
	CHECK(Has(x, "<P_8B>-1</P_8B>"));
	CHECK(Has(x, "<P_9A>140.00</P_9A>"));
	CHECK(Has(x, "<P_11>-140.00</P_11>"));
	CHECK(Has(x, "<P_13_1>1060.00</P_13_1>"));
	CHECK(Has(x, "<P_14_1>243.80</P_14_1>"));
	CHECK(Has(x, "<P_15>1519.80</P_15>"));
	CHECK(Has(x, "<NrWiersza>3</NrWiersza>"));
	CHECK(Has(x, "<Klucz>erpl-edi:v1:BG-20</Klucz>"));
	CHECK(Has(x, "<Wartosc>reason=Rabat%20sezonowy;code=95;base=1400.00;percent=10</Wartosc>"));
	auto *c = Find(o.problems, "write.converted", "allowances_charges[1]");
	REQUIRE(c);
	CHECK(c->severity == Severity::Info);
	CHECK(c->message.find("line 3") != std::string::npos);
	// read back: the allowance again, Info map.converted
	std::vector<Diagnostic> w;
	auto back = ReadBack(x, w);
	REQUIRE(back.lines.size() == 2);
	REQUIRE(back.allowances_charges.size() == 1);
	auto &r = back.allowances_charges[0];
	CHECK_FALSE(r.is_charge);
	CHECK(r.amount == "140.00");
	CHECK(r.reason == "Rabat sezonowy");
	CHECK(r.reason_code == "95");
	CHECK(r.base_amount == "1400.00");
	CHECK(r.percent == "10");
	CHECK(r.vat_category == "S");
	CHECK(r.vat_rate == "23");
	CHECK(back.totals.allowances == "140.00");
	CHECK(back.totals.line_net == "1400.00");
	CHECK(Find(w, "map.converted"));
	// the same file with the marker edited: P_9A no longer the amount -> kept as a line, map.converted_kept
	auto edited = x;
	auto at = edited.find("<P_9A>140.00</P_9A>");
	REQUIRE(at != std::string::npos);
	edited.replace(at, 19, "<P_9A>141.00</P_9A>");
	std::vector<Diagnostic> w2;
	auto kept = ReadBack(edited, w2);
	CHECK(kept.lines.size() == 3);
	CHECK(kept.allowances_charges.empty());
	auto *k = Find(w2, "map.converted_kept");
	REQUIRE(k);
	CHECK(k->message.find("P_9A") != std::string::npos);
	// another issuer's line with the same name and no marker is never touched
	auto plain = x;
	auto m = plain.find("erpl-edi:v1:BG-20");
	plain.replace(m, 17, "Uwagi-z-systemu-X");
	std::vector<Diagnostic> w3;
	CHECK(ReadBack(plain, w3).lines.size() == 3);
	CHECK_FALSE(Find(w3, "map.converted"));
}

TEST_CASE("KSeF write: line allowances are P_10 with one marker each", "[ksef][write]") {
	auto v = Billing();
	AllowanceCharge a;
	a.amount = "100.00";
	a.reason = "Rabat ilościowy";
	v.lines[0].allowances_charges.push_back(a);
	auto o = Kept(v, Ksef(), Options());
	INFO(Errors(o));
	REQUIRE(o.ok());
	// 10 x 120.00 - 100.00 = 1100.00
	CHECK(Has(o.payload, "<P_10>100.00</P_10>"));
	CHECK(Has(o.payload, "<P_11>1100.00</P_11>"));
	CHECK(Has(o.payload, "<Klucz>erpl-edi:v1:BG-27</Klucz>"));
	std::vector<Diagnostic> w;
	auto back = ReadBack(o.payload, w);
	REQUIRE(back.lines[0].allowances_charges.size() == 1);
	CHECK(back.lines[0].allowances_charges[0].reason == "Rabat ilościowy");
	CHECK(back.lines[0].allowances_charges[0].amount == "100.00");
	CHECK(back.lines[0].notes.empty());
	// a line charge has no place
	AllowanceCharge ch;
	ch.is_charge = true;
	ch.amount = "5.00";
	ch.reason = "Montaż";
	v.lines[1].allowances_charges.push_back(ch);
	auto c = Kept(v, Ksef(), Options());
	CHECK(Find(c.problems, "write.not_carried", "lines[2].allowances_charges[1]"));
}

TEST_CASE("KSeF write: reverse charge to a German buyer is np II with P_18 1", "[ksef][write]") {
	auto v = Billing();
	v.buyer.vat_id = "DE123456789";
	v.buyer.address = Address();
	v.buyer.address.lines = {"Hauptstraße 1"};
	v.buyer.address.postcode = "10115";
	v.buyer.address.city = "Berlin";
	v.buyer.address.country = "DE";
	v.lines = {Line("1", "Projekt wnętrza", "1", "4000.00", "AE", "0")};
	auto o = Kept(v, Ksef(), Options());
	INFO(Errors(o));
	REQUIRE(o.ok());
	CHECK(Has(o.payload, "<KodUE>DE</KodUE>"));
	CHECK(Has(o.payload, "<NrVatUE>123456789</NrVatUE>"));
	CHECK(Has(o.payload, "<P_12>np II</P_12>"));
	CHECK(Has(o.payload, "<P_13_9>4000.00</P_13_9>"));
	CHECK(Has(o.payload, "<P_18>1</P_18>"));
	CHECK(Has(o.payload, "<AdresL2>10115 Berlin</AdresL2>"));
	CHECK_FALSE(Find(o.problems, "write.defaulted", "ksef.annotations.reverse_charge"));
	// the same to a Polish buyer is oo (P_13_10)
	auto pl = Billing();
	pl.lines = {Line("1", "Złom stalowy", "1", "12000.00", "AE", "0")};
	auto p = Kept(pl, Ksef(), Options());
	REQUIRE(p.ok());
	CHECK(Has(p.payload, "<P_12>oo</P_12>"));
	CHECK(Has(p.payload, "<P_13_10>12000.00</P_13_10>"));
	// no buyer country: the bucket cannot be told
	auto none = v;
	none.buyer.address.country.clear();
	none.buyer.vat_id.clear();
	none.buyer.tax_number.clear();
	CHECK(Find(Kept(none, Ksef(), Options()).problems, "write.missing", "buyer.address.country"));
}

TEST_CASE("KSeF write: annex-15 goods over 15 000 PLN in EUR need the exchange rate; with it P_18A 1 and P_14_1W",
          "[ksef][write]") {
	auto v = Billing();
	v.currency = "EUR";
	v.lines = {Line("1", "Stal zbrojeniowa", "1", "4000.00", "S", "23")};
	v.lines[0].ksef.annex15 = "true";
	auto o = Kept(v, Ksef(), Options());
	CHECK_FALSE(o.ok());
	// one report for the field, though both the VAT in PLN and the split-payment threshold need it
	CHECK(std::count_if(o.problems.begin(), o.problems.end(), [](const Diagnostic &d) {
		      return d.rule == "write.missing" && d.location == "ksef.exchange_rate";
	      }) == 1);
	v.ksef.exchange_rate = "4.2651";
	auto ok = Kept(v, Ksef(), Options());
	INFO(Errors(ok));
	REQUIRE(ok.ok());
	// gross 4920.00 EUR x 4.2651 = 20984.29 PLN > 15 000: split payment; VAT in PLN 920.00 x 4.2651 = 3923.89
	CHECK(Has(ok.payload, "<P_18A>1</P_18A>"));
	CHECK(Has(ok.payload, "<P_12_Zal_15>1</P_12_Zal_15>"));
	CHECK(Has(ok.payload, "<P_14_1W>3923.89</P_14_1W>"));
	CHECK(Has(ok.payload, "<KodWaluty>EUR</KodWaluty>"));
	CHECK_FALSE(Find(ok.problems, "write.defaulted", "ksef.annotations.split_payment"));
	// below the threshold: no split payment, defaulted
	v.lines[0].price.net = "1000.00";
	auto small = Kept(v, Ksef(), Options());
	REQUIRE(small.ok());
	CHECK(Has(small.payload, "<P_18A>2</P_18A>"));
	// a row saying no while the fact says yes
	v.lines[0].price.net = "4000.00";
	v.ksef.annotations.split_payment = "false";
	CHECK(Find(Kept(v, Ksef(), Options()).problems, "write.value", "ksef.annotations.split_payment"));
}

TEST_CASE("KSeF write: vat_pln parts add up to BT-111 by the largest remainder", "[ksef][write]") {
	auto v = Billing();
	v.currency = "EUR";
	v.ksef.exchange_rate = "4.3333";
	// tax 276.00 and 16.00 EUR; BT-111 = round(292.00 x 4.3333, 2) = 1265.32; parts 1195.99 (1195.9908) and 69.33
	// (69.3328): sum 1265.32, nothing to distribute
	auto o = Kept(v, Ksef(), Options());
	INFO(Errors(o));
	REQUIRE(o.ok());
	CHECK(Has(o.payload, "<P_14_1W>1195.99</P_14_1W>"));
	CHECK(Has(o.payload, "<P_14_2W>69.33</P_14_2W>"));
	// a given tax_in_tax_currency 1265.33: the cent goes to the larger remainder (69.3328 -> .33 has .28, 1195.9908 ->
	// .99 has .08), so 69.34
	v.tax_currency = "PLN";
	v.totals.tax_in_tax_currency = "1265.33";
	auto given = Kept(v, Ksef(), Options());
	REQUIRE(given.ok());
	CHECK(Has(given.payload, "<P_14_1W>1195.99</P_14_1W>"));
	CHECK(Has(given.payload, "<P_14_2W>69.34</P_14_2W>"));
	// neither rate nor vat_pln
	v.ksef.exchange_rate.clear();
	v.tax_currency.clear();
	v.totals.tax_in_tax_currency.clear();
	CHECK(Find(Kept(v, Ksef(), Options()).problems, "write.missing", "ksef.exchange_rate"));
}

TEST_CASE("KSeF write: a bad row writes nothing and names each problem", "[ksef][write]") {
	auto v = Billing();
	v.seller.vat_id = "PL1111111112";                    // NIP check digit
	v.lines.push_back(Line("3", "Koc", "1", "10.00", "S", "19")); // S 19 without oss
	v.type_code = "381";
	v.preceding_invoices.push_back({"FV/1", "2026-01-01", ""});
	v.ksef.kind = "ROZ"; // ROZ needs 380
	auto o = Kept(v, Ksef(), Options());
	CHECK_FALSE(o.ok());
	CHECK(o.payload.empty());
	CHECK(Find(o.problems, "write.value", "seller.vat_id"));
	auto *code = Find(o.problems, "write.code", "lines[3].vat");
	REQUIRE(code);
	CHECK(code->message.find("np II") != std::string::npos); // the table is in the message
	CHECK(Find(o.problems, "write.code", "ksef.kind"));
	CHECK(ValidNip("1111111111"));
	CHECK(ValidNip("5260250274"));
	CHECK_FALSE(ValidNip("1111111112"));
	CHECK_FALSE(ValidNip("111111111"));
}

TEST_CASE("KSeF write: annotations from facts, the row, the options, then no", "[ksef][write]") {
	auto v = Billing();
	v.type_code = "389";
	auto opt = Options();
	opt.cash_accounting = "true";
	opt.triangular = "false";
	auto o = Kept(v, Ksef(), opt);
	INFO(Errors(o));
	REQUIRE(o.ok());
	CHECK(Has(o.payload, "<P_16>1</P_16>")); // option
	CHECK(Has(o.payload, "<P_17>1</P_17>")); // 389
	CHECK(Has(o.payload, "<P_23>2</P_23>")); // option, not defaulted
	CHECK_FALSE(Find(o.problems, "write.defaulted", "ksef.annotations.cash_accounting"));
	CHECK_FALSE(Find(o.problems, "write.defaulted", "ksef.annotations.self_billing"));
	CHECK_FALSE(Find(o.problems, "write.defaulted", "ksef.annotations.triangular"));
	// the row wins over the option
	v.ksef.annotations.cash_accounting = "false";
	auto row = Kept(v, Ksef(), opt);
	REQUIRE(row.ok());
	CHECK(Has(row.payload, "<P_16>2</P_16>"));
	// a row that says no while 389 says self-billing
	v.ksef.annotations.self_billing = "false";
	CHECK(Find(Kept(v, Ksef(), opt).problems, "write.value", "ksef.annotations.self_billing"));
	// exempt lines need a legal basis
	auto e = Billing();
	e.lines.push_back(Line("3", "Szkolenie", "1", "500.00", "E", "0"));
	CHECK(Find(Kept(e, Ksef(), Options()).problems, "write.missing", "ksef.annotations.exemption_basis_act"));
	e.ksef.annotations.exemption_basis_act = "art. 43 ust. 1 pkt 29 lit. c";
	auto ex = Kept(e, Ksef(), Options());
	INFO(Errors(ex));
	REQUIRE(ex.ok());
	CHECK(Has(ex.payload, "<P_19>1</P_19>"));
	CHECK(Has(ex.payload, "<P_19A>art. 43 ust. 1 pkt 29 lit. c</P_19A>"));
	CHECK(Has(ex.payload, "<P_13_7>500.00</P_13_7>"));
}

TEST_CASE("KSeF write: DataWytworzeniaFa and SystemInfo: the row, then the option; none is write.missing",
          "[ksef][write]") {
	auto v = Billing();
	v.ksef.generated_at.clear();
	auto opt = Options();
	opt.generated_at = "2026-12-16 08:00:00.5";
	opt.system_info = "ERP 4.2";
	auto o = Kept(v, Ksef(), opt);
	REQUIRE(o.ok());
	CHECK(Has(o.payload, "<DataWytworzeniaFa>2026-12-16T08:00:00.5Z</DataWytworzeniaFa>"));
	CHECK(Has(o.payload, "<SystemInfo>ERP 4.2</SystemInfo>"));
	v.ksef.generated_at = "2026-12-01 10:00:00";
	v.ksef.system_info = "Kasa 1";
	auto row = Kept(v, Ksef(), opt);
	CHECK(Has(row.payload, "<DataWytworzeniaFa>2026-12-01T10:00:00Z</DataWytworzeniaFa>"));
	CHECK(Has(row.payload, "<SystemInfo>Kasa 1</SystemInfo>"));
	v.ksef.generated_at.clear();
	CHECK(Find(Kept(v, Ksef(), Options()).problems, "write.missing", "ksef.generated_at"));
}

TEST_CASE("KSeF write: every committed and hand-written FA(3) sample reads, writes, validates and reads back the same",
          "[ksef][write][roundtrip]") {
	std::vector<std::string> files;
	for (auto *dir : {"test/data/committed/ksef/fa3/", "test/data/ksef/"}) {
		for (auto &e : std::filesystem::directory_iterator(dir)) {
			if (e.path().extension() == ".xml") {
				files.push_back(e.path().string());
			}
		}
	}
	std::sort(files.begin(), files.end());
	REQUIRE(files.size() == 23);
	for (auto &f : files) {
		INFO(f);
		auto bytes = Slurp(f);
		std::vector<Diagnostic> w;
		auto inv = ReadBack(bytes, w);
		auto o = Kept(inv, Ksef(), Options());
		INFO(Errors(o));
		REQUIRE(o.ok());
		std::vector<Diagnostic> w2;
		auto back = ReadBack(o.payload, w2);
		CHECK(back.number == inv.number);
		CHECK(back.type_code == inv.type_code);
		CHECK(back.ksef.kind == inv.ksef.kind);
		CHECK(back.totals.payable == inv.totals.payable);
		CHECK(back.lines.size() == inv.lines.size());
		REQUIRE(back.vat_breakdown.size() == inv.vat_breakdown.size());
		for (size_t i = 0; i < inv.vat_breakdown.size(); i++) {
			CHECK(back.vat_breakdown[i].category == inv.vat_breakdown[i].category);
			CHECK(back.vat_breakdown[i].taxable == inv.vat_breakdown[i].taxable);
		}
		CHECK(Count(w2, "map.totals") == Count(w, "map.totals"));
	}
}

TEST_CASE("KSeF write hostile: limits and lengths are write.value, not schema errors", "[ksef][write][hostile]") {
	auto v = Billing();
	v.lines[0].item.name = std::string(600, 'x'); // P_7 holds 512
	auto o = Kept(v, Ksef(), Options());
	CHECK(Find(o.problems, "write.value", "lines[1].item.name"));
	CHECK_FALSE(Find(o.problems, "write.schema"));
	auto many = Billing();
	many.lines.clear();
	for (int i = 0; i < 10000; i++) {
		many.lines.push_back(Line(std::to_string(i + 1), "Guzik", "1", "0.10", "S", "23"));
	}
	AllowanceCharge a;
	a.amount = "1.00";
	a.reason = "Rabat";
	a.vat_category = "S";
	a.vat_rate = "23";
	many.allowances_charges.push_back(a); // the 10 001st line after conversion
	auto big = Kept(many, Ksef(), Options());
	CHECK(Find(big.problems, "write.value", "lines"));
}

TEST_CASE("KSeF write: ksef numbers come as DECIMAL columns give them; too many decimals are write.value",
          "[ksef][write]") {
	// a DECIMAL(28,10) gross price and DECIMAL(19,4) amounts arrive with their whole scale: the same numbers
	auto v = Billing();
	v.lines.resize(1);
	v.lines[0].ksef.gross_price = "147.6000000000";
	v.lines[0].ksef.gross_amount = "1476.0000";
	v.lines[0].ksef.vat_amount = "276.0000";
	auto o = Kept(v, Ksef(), Options());
	INFO(Errors(o));
	REQUIRE(o.ok());
	CHECK(o.payload.find("<P_9B>147.60</P_9B>") != std::string::npos);
	CHECK(o.payload.find("<P_11A>1476.00</P_11A>") != std::string::npos);
	CHECK(o.payload.find("<P_11Vat>276.00</P_11Vat>") != std::string::npos);
	// what the FA(3) type cannot hold is the user's value, not a schema error of ours: P_9B has 8 decimals
	v.lines[0].ksef.gross_price = "0.123456789";
	auto bad = Kept(v, Ksef(), Options());
	INFO(Errors(bad));
	CHECK(Find(bad.problems, "write.value", "lines[1].ksef.gross_price"));
	CHECK_FALSE(Find(bad.problems, "write.schema"));
	v.lines[0].ksef.gross_price = "0.12345678";
	CHECK(Kept(v, Ksef(), Options()).ok());
}

// FA(3) XSD, Platnosc/ZnacznikZaplatyCzesciowej (etd:TWybor1_2), annotation: "Znacznik informujący, że należność
// wynikająca z faktury została zapłacona w części lub w całości: 1 - zapłacono w części; 2 - zapłacono w całości,
// jeśli należność wynikająca z faktury została zapłacona w dwóch lub więcej częściach, a ostatnia płatność jest
// płatnością końcową". The schema puts it in a sequence with ZaplataCzesciowa: it is there exactly when partial
// payments are, 1 while something is still due, 2 when the parts paid the invoice in full (ksef.payment.paid).
TEST_CASE("KSeF write: ZnacznikZaplatyCzesciowej is 1 for a part paid, 2 for paid in full in parts, absent otherwise",
          "[ksef][write][payment]") {
	auto none = Kept(Billing(), Ksef(), Options()); // 1200.00 + 276.00 + 200.00 + 16.00 = 1692.00
	REQUIRE(none.ok());
	CHECK_FALSE(Has(none.payload, "ZnacznikZaplatyCzesciowej"));

	auto part = Billing();
	part.ksef.payment.partial.push_back({"500.00", "2026-12-16", "58"});
	auto o = Kept(part, Ksef(), Options());
	INFO(Errors(o));
	REQUIRE(o.ok());
	CHECK(Has(o.payload, "<ZnacznikZaplatyCzesciowej>1</ZnacznikZaplatyCzesciowej>"));
	std::vector<Diagnostic> w;
	CHECK(ReadBack(o.payload, w).ksef.payment.paid.empty());

	auto full = Billing();
	full.ksef.payment.paid = "true";
	full.ksef.payment.partial.push_back({"1000.00", "2026-12-16", "58"});
	full.ksef.payment.partial.push_back({"692.00", "2027-01-10", "58"});
	auto f = Kept(full, Ksef(), Options());
	INFO(Errors(f));
	REQUIRE(f.ok());
	CHECK(Has(f.payload, "<ZnacznikZaplatyCzesciowej>2</ZnacznikZaplatyCzesciowej>"));
	CHECK_FALSE(Has(f.payload, "<Zaplacono>"));
	auto back = ReadBack(f.payload, w);
	CHECK(back.ksef.payment.paid == "true");
	CHECK(back.ksef.payment.partial.size() == 2);

	// "in two or more parts": one part that pays all is Zaplacono with its date, not a partial payment
	auto one = Billing();
	one.ksef.payment.paid = "true";
	one.ksef.payment.partial.push_back({"1692.00", "2026-12-16", "58"});
	CHECK(Find(Kept(one, Ksef(), Options()).problems, "write.value", "ksef.payment.partial"));
}

TEST_CASE("KSeF write: the read-back compares every bucket, so swapped buckets fail though the totals match",
          "[ksef][write]") {
	auto inv = Billing(); // P_13_1 1200.00 / P_14_1 276.00, P_13_2 200.00 / P_14_2 16.00
	auto problems = CompleteInvoice(inv, Ksef());
	std::vector<Diagnostic> w;
	auto projection = ProjectKsef(inv, Options(), false, w);
	auto xml = SerialiseKsef(projection);
	REQUIRE(Has(xml, "<P_13_1>1200.00</P_13_1>"));
	REQUIRE(Has(xml, "<P_13_2>200.00</P_13_2>"));
	CHECK(KsefReadBackCheck(inv, projection, xml).empty());
	// 100.00 moved from the 23 % bucket to the 8 % one: P_13 and P_15 still add up, so do the lines' totals
	auto moved = xml;
	moved.replace(moved.find("<P_13_1>1200.00</P_13_1>"), 24, "<P_13_1>1100.00</P_13_1>");
	moved.replace(moved.find("<P_13_2>200.00</P_13_2>"), 23, "<P_13_2>300.00</P_13_2>");
	auto check = KsefReadBackCheck(inv, projection, moved);
	auto *d = Find(check, "write.internal", "vat_breakdown");
	REQUIRE(d != nullptr);
	CHECK(d->message.find("P_13_1") != std::string::npos);
	CHECK(d->message.find("1100.00") != std::string::npos);
}

// ---- crew review of 03cc60c (F1, F4, F5, F10, F13) ------------------------------------------------------------------

namespace {
//! A correction of FV/2026/09/017 with the given type code and lines.
Invoice Correction(const std::string &type_code, std::vector<InvoiceLine> lines) {
	auto v = Billing();
	v.type_code = type_code;
	v.number = "FK/2026/12/002";
	v.lines = std::move(lines);
	v.preceding_invoices.push_back({"FV/2026/09/017", "2026-09-15", ""});
	v.ksef.correction.reason = "Korekta ceny";
	return v;
}
} // namespace

// F1 (decided by the user): a 384 is written as given, whatever its sign; a 381 states positive amounts and is
// negated on write. The reader types a KOR by P_15: below zero 381 (amounts made positive), else 384, a zero sum
// included. The read-back compares that normalised form, so a negative 384 that reads back as a positive 381 is equal.
TEST_CASE("KSeF write: 384 and 381 normalise by the sign of the total; a 381 with negative amounts is refused",
          "[ksef][write][kor]") {
	std::vector<Diagnostic> w;
	// a 384 lowering the price: -1 x 90.00 at 23 % = P_11 -90.00, P_15 -110.70, read back as a 381 of 110.70
	auto neg = Kept(Correction("384", {Line("1", "Zasłony, rabat", "-1", "90.00", "S", "23")}), Ksef(), Options());
	INFO(Errors(neg));
	REQUIRE(neg.ok());
	CHECK(Has(neg.payload, "<RodzajFaktury>KOR</RodzajFaktury>"));
	CHECK(Has(neg.payload, "<P_8B>-1</P_8B>"));
	CHECK(Has(neg.payload, "<P_15>-110.70</P_15>"));
	auto back = ReadBack(neg.payload, w);
	CHECK(back.type_code == "381");
	CHECK(back.totals.payable == "110.70");
	CHECK(back.lines[0].quantity == "1");

	// a zero-sum 384 (one line out, one line in at the same amount): P_15 0.00, read back as 384
	auto zero = Kept(Correction("384", {Line("1", "Zasłony", "-1", "90.00", "S", "23"),
	                                    Line("2", "Zasłony lniane", "1", "90.00", "S", "23")}),
	                 Ksef(), Options());
	INFO(Errors(zero));
	REQUIRE(zero.ok());
	CHECK(Has(zero.payload, "<P_15>0.00</P_15>"));
	CHECK(ReadBack(zero.payload, w).type_code == "384");

	// a 381 with positive amounts: negated, read back as 381 (the case above this section)
	auto pos = Kept(Correction("381", {Line("1", "Zasłony, zwrot", "1", "90.00", "S", "23")}), Ksef(), Options());
	INFO(Errors(pos));
	REQUIRE(pos.ok());
	CHECK(Has(pos.payload, "<P_15>-110.70</P_15>"));
	CHECK(ReadBack(pos.payload, w).type_code == "381");

	// a 381 with negative amounts would be written as an increase: write.value on type_code naming 384
	auto bad = Kept(Correction("381", {Line("1", "Zasłony, zwrot", "-1", "90.00", "S", "23")}), Ksef(), Options());
	CHECK_FALSE(bad.ok());
	auto *d = Find(bad.problems, "write.value", "type_code");
	REQUIRE(d != nullptr);
	CHECK(d->message.find("384") != std::string::npos);
	CHECK_FALSE(Find(bad.problems, "write.internal"));
}

// F5: StanPrzed and the other FA(3) "1 or absent" flags have no "no"; an explicit false reads back as absent.
TEST_CASE("KSeF write: false and NULL flags are the same; before_correction true, false and NULL all write",
          "[ksef][write][kor]") {
	for (auto *after : {"false", ""}) {
		INFO(after);
		auto v = Correction("381", {Line("1", "Zasłony", "3", "90.00", "S", "23"), Line("1", "Zasłony", "-2", "90.00", "S", "23")});
		v.lines[0].ksef.before_correction = "true";
		v.lines[1].ksef.before_correction = after;
		v.lines[1].ksef.annex15 = after;
		auto o = Kept(v, Ksef(), Options());
		INFO(Errors(o));
		REQUIRE(o.ok());
		CHECK(Has(o.payload, "<StanPrzed>1</StanPrzed>"));
	}
	auto v = Billing();
	v.ksef.fiscal_receipt = "false";
	v.ksef.related_parties = "false";
	v.lines[0].ksef.oss = "false";
	auto o = Kept(v, Ksef(), Options());
	INFO(Errors(o));
	REQUIRE(o.ok());
}

// F13: on a correction the split-payment duty follows the corrected invoice, which the correction's own P_15 does
// not show (ADR 0009, a question for the tax adviser): with annex-15 lines the row or the option must say it.
TEST_CASE("KSeF write: a KOR with annex-15 lines needs split_payment from the row or the option", "[ksef][write][kor]") {
	auto v = Correction("381", {Line("1", "Stal zbrojeniowa, zwrot", "1", "200.00", "S", "23")});
	v.lines[0].ksef.annex15 = "true";
	auto o = Kept(v, Ksef(), Options());
	CHECK_FALSE(o.ok());
	CHECK(Find(o.problems, "write.missing", "ksef.annotations.split_payment"));
	auto opt = Options();
	opt.split_payment = "true";
	auto yes = Kept(v, Ksef(), opt);
	INFO(Errors(yes));
	REQUIRE(yes.ok());
	CHECK(Has(yes.payload, "<P_18A>1</P_18A>"));
	v.ksef.annotations.split_payment = "false";
	auto no = Kept(v, Ksef(), Options());
	INFO(Errors(no));
	REQUIRE(no.ok());
	CHECK(Has(no.payload, "<P_18A>2</P_18A>"));
}

// F4: what only the FA(3) schema would catch is the row's problem: write.value on the model path, never write.schema.
// TNrNIP is [1-9]((\d[1-9])|([1-9]\d))\d{7}; TDataT 2006-01-01..2050-01-01 (P_1, P_6, DataWystFaKorygowanej, P_6Z,
// P_6A); TData 2016-07-01..2050-01-01 (DataZaplaty, DataZaplatyCzesciowej, Termin); TAdresEmail (.)+@(.)+, 3 to 255.
TEST_CASE("KSeF write: NIP pattern, date ranges, the generated_at format and e-mail are write.value",
          "[ksef][write][hostile]") {
	CHECK(ValidNip("1111111111"));
	CHECK_FALSE(ValidNip("1001234568")); // check digit right, digits 2-3 are 00
	CHECK_FALSE(ValidNip("0000000000")); // check digit right, starts with 0
	auto at = [](void (*edit)(Invoice &), const char *path) {
		auto v = Billing();
		edit(v);
		auto o = Kept(v, Ksef(), Options());
		INFO(path << "\n" << Errors(o));
		CHECK(Find(o.problems, "write.value", path));
		CHECK_FALSE(Find(o.problems, "write.schema"));
	};
	at([](Invoice &v) { v.seller.vat_id = "PL1001234568"; }, "seller.vat_id");
	at([](Invoice &v) { v.buyer.vat_id = "PL1001234568"; }, "buyer.vat_id");
	at([](Invoice &v) { v.issue_date = "2000-01-01"; }, "issue_date");
	at([](Invoice &v) { v.delivery.date = "2051-01-01"; }, "delivery.date");
	at([](Invoice &v) { v.due_date = "2010-01-01"; }, "due_date");
	at([](Invoice &v) {
		v.ksef.payment.paid = "true";
		v.ksef.payment.paid_date = "2015-01-01";
	}, "ksef.payment.paid_date");
	at([](Invoice &v) { v.ksef.generated_at = "2026-99-99 00:00:00"; }, "ksef.generated_at");
	at([](Invoice &v) { v.ksef.generated_at = "2026-02-30 10:00:00"; }, "ksef.generated_at");
	at([](Invoice &v) { v.ksef.generated_at = "2026-12-16 25:00:00"; }, "ksef.generated_at");
	at([](Invoice &v) { v.ksef.generated_at = "2026-12-16 10:00:00+00"; }, "ksef.generated_at");
	at([](Invoice &v) { v.seller.contact.email = "faktury"; }, "seller.contact.email");
	// a fraction of a second is a dateTime FA(3) takes
	auto v = Billing();
	v.ksef.generated_at = "2026-12-16 09:00:00.123456";
	auto o = Kept(v, Ksef(), Options());
	INFO(Errors(o));
	REQUIRE(o.ok());
	CHECK(Has(o.payload, "<DataWytworzeniaFa>2026-12-16T09:00:00.123456Z</DataWytworzeniaFa>"));
}

// F10: payment.terms that does not read "<number> <unit> <event>" is kept as a note (Klucz erpl-edi:v1:BT-20) and
// reads back as payment.terms, not as a note.
TEST_CASE("KSeF write: free-form payment terms are a marked note and read back as payment.terms",
          "[ksef][write][payment]") {
	auto v = Billing();
	v.payment.terms = "Pay within thirty days; 2 % discount within 10 days";
	auto o = Kept(v, Ksef(), Options());
	INFO(Errors(o));
	REQUIRE(o.ok());
	CHECK(Has(o.payload, "<Klucz>erpl-edi:v1:BT-20</Klucz>"));
	CHECK(Has(o.payload, "<Wartosc>Pay within thirty days; 2 % discount within 10 days</Wartosc>"));
	CHECK_FALSE(Has(o.payload, "<TerminOpis>"));
	std::vector<Diagnostic> w;
	auto back = ReadBack(o.payload, w);
	CHECK(back.payment.terms == v.payment.terms);
	CHECK(back.notes.empty());
	// the structured form stays TerminOpis
	v.payment.terms = "30 dni od daty wystawienia";
	auto s = Kept(v, Ksef(), Options());
	REQUIRE(s.ok());
	CHECK(Has(s.payload, "<Ilosc>30</Ilosc>"));
	CHECK_FALSE(Has(s.payload, "erpl-edi:v1:BT-20"));
	// a note holds 256 characters
	v.payment.terms = std::string(300, 'x');
	CHECK(Find(Kept(v, Ksef(), Options()).problems, "write.value", "payment.terms"));
}

// ---- crew F2, F9, F11: one classification of every model path ------------------------------------------------------

// F11: one table classifies every model path (test/sql/model.test checks it against erpl_edi_model()); the drop
// list, the sweep and the read-back come from it.
TEST_CASE("KSeF paths: one rule per pattern; drop names only paths FA(3) may leave out", "[ksef][write][paths]") {
	std::set<std::string> seen;
	for (auto &r : KsefPathRules()) {
		INFO(r.pattern);
		CHECK(seen.insert(r.pattern).second);
		CHECK((r.cls == KsefPathClass::NotCarried || r.cls == KsefPathClass::Conditional || !r.droppable));
	}
	CHECK(KsefRuleFor("lines[].item.name")->cls == KsefPathClass::Written);
	CHECK(KsefRuleFor("totals.payable")->cls == KsefPathClass::Derived);
	CHECK(KsefRuleFor("envelope.sender.id")->cls == KsefPathClass::Routing);
	CHECK(KsefRuleFor("payee.address.city")->cls == KsefPathClass::NotCarried);
	CHECK(KsefRuleFor("no_such_field") == nullptr);
	// carried paths are no drop entries: they are written (payment.terms as TerminOpis or a note)
	for (auto *p : {"payment.terms", "tax_representative", "lines[].ksef.exchange_rate", "ksef.advance.invoices", "number"}) {
		INFO(p);
		CHECK_FALSE(KsefDroppable(p));
	}
	// conditional ones stay drop entries where FA(3) may leave them out
	for (auto *p : {"preceding_invoices", "ksef.correction", "other_parties", "payee", "lines[].item.classifications",
	                "ksef.exchange_rate", "buyer_reference"}) {
		INFO(p);
		CHECK(KsefDroppable(p));
	}
}

// F2: a drop entry naming a path the projection writes is write.usage, not a silent no-op.
TEST_CASE("KSeF write: drop on a path that is written is write.usage", "[ksef][write][paths]") {
	auto kor = Correction("381", {Line("1", "Zasłony, zwrot", "1", "90.00", "S", "23")});
	auto opt = Options();
	opt.drop = {"preceding_invoices", "ksef.correction"};
	auto o = Kept(kor, Ksef(), opt);
	CHECK_FALSE(o.ok());
	auto *d = Find(o.problems, "write.usage", "preceding_invoices[1]");
	REQUIRE(d != nullptr);
	CHECK(d->message.find("written to FA(3)") != std::string::npos);
	CHECK(Find(o.problems, "write.usage", "ksef.correction"));
	// a third party FA(3) writes (Podmiot3, Rola 5 issuer) is not left out by drop
	auto v = Billing();
	OtherParty issuer;
	issuer.role = "II";
	issuer.party = Pl("Biuro Rachunkowe Sp. z o.o.", "5260250274", "ul. Długa 1", "00-001", "Warszawa");
	v.other_parties.push_back(issuer);
	opt.drop = {"other_parties"};
	auto p = Kept(v, Ksef(), opt);
	CHECK_FALSE(p.ok());
	CHECK(Find(p.problems, "write.usage", "other_parties[1]"));
	// where FA(3) has no place, drop still leaves it out: preceding invoices of a plain VAT invoice
	auto plain = Billing();
	plain.preceding_invoices.push_back({"FV/2026/09/017", "2026-09-15", ""});
	opt.drop = {"preceding_invoices"};
	auto ok = Kept(plain, Ksef(), opt);
	INFO(Errors(ok));
	REQUIRE(ok.ok());
	CHECK(Find(ok.problems, "write.dropped", "preceding_invoices[1]"));
	CHECK_FALSE(Has(ok.payload, "FV/2026/09/017"));
}

// F9: the read-back compares the paths it skipped before: accounts (NrRB), each line's bucket (category, supply,
// oss), classifications.
TEST_CASE("KSeF write: the read-back compares accounts, line buckets and classifications", "[ksef][write][paths]") {
	auto inv = Billing();
	inv.lines[0].item.classifications.push_back({"PKWiU", "", "13.92.15.0"});
	auto problems = CompleteInvoice(inv, Ksef());
	std::vector<Diagnostic> w;
	auto projection = ProjectKsef(inv, Options(), false, w);
	auto xml = SerialiseKsef(projection);
	CHECK(KsefReadBackCheck(inv, projection, xml).empty());
	auto tampered = [&](const std::string &from, const std::string &to) {
		auto x = xml;
		auto at = x.find(from);
		REQUIRE(at != std::string::npos);
		x.replace(at, from.size(), to);
		return KsefReadBackCheck(inv, projection, x);
	};
	CHECK(Find(tampered("<NrRB>PL61109010140000071219812874</NrRB>", "<NrRB>PL61109010140000071219812875</NrRB>"),
	           "write.internal", "payment.accounts[1].iban"));
	CHECK(Find(tampered("<P_12>23</P_12>", "<P_12>8</P_12>"), "write.internal", "lines[1].vat.category"));
	CHECK(Find(tampered("<PKWiU>13.92.15.0</PKWiU>", "<PKWiU>13.92.16.0</PKWiU>"), "write.internal",
	           "lines[1].item.classifications"));
}
