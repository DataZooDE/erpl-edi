// EDIFACT INVOIC and X12 810 -> invoice model (ADR 0006, decision 8). Every expected value is read by hand from the
// committed file; the segment it comes from is quoted next to it.
#include "catch.hpp"
#include "edi_groups.hpp"
#include "edi_map.hpp"
#include "edi_map_common.hpp"
#include "edi_document.hpp"
#include "edi_validate.hpp"
#include "edi_structure.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>

using namespace edi;

namespace {

std::string Slurp(const std::string &path) {
	std::ifstream f(path, std::ios::binary);
	REQUIRE(f.good());
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

struct Mapped {
	std::vector<Invoice> invoices;
	std::vector<std::vector<Diagnostic>> warnings;
};

Mapped MapFile(const std::string &path, bool x12) {
	auto bytes = Slurp("test/data/committed/" + path);
	ParseContext ctx;
	auto interchanges = x12 ? ParseX12(ByteView(bytes), ctx) : ParseEdifact(ByteView(bytes), ctx);
	Mapped out;
	for (auto &ic : interchanges) {
		for (auto &m : ic.messages) {
			REQUIRE_FALSE(m.failed);
			out.warnings.emplace_back();
			out.invoices.push_back(x12 ? MapX12Invoice(ic, m, out.warnings.back())
			                           : MapEdifactInvoic(ic, m, out.warnings.back()));
		}
	}
	return out;
}

const Diagnostic *Find(const std::vector<Diagnostic> &ws, const std::string &rule, const std::string &in_message = "") {
	for (auto &w : ws) {
		if (w.rule == rule && w.message.find(in_message) != std::string::npos) {
			return &w;
		}
	}
	return nullptr;
}

} // namespace

TEST_CASE("INVOIC D97B: the AP clerk's invoice, values by qualifier", "[edi_map]") {
	auto r = MapFile("staedi/invoic_d97b.edi", false);
	REQUIRE(r.invoices.size() == 1);
	auto &v = r.invoices[0];
	CHECK(v.type_code == "380");            // BGM+380+342459+9
	CHECK(v.number == "342459");
	CHECK(v.issue_date == "2006-05-15");    // DTM+3:20060515:102 (no DTM+137)
	CHECK(v.purchase_order_reference == "521052"); // RFF+ON:521052
	CHECK(v.currency == "USD");             // CUX+1:USD
	CHECK(v.buyer.name == "CUMMINS MID-RANGE ENGINE PLANT");
	REQUIRE(v.buyer.ids.size() == 1);       // NAD+BY+792820524::16  (16 = D-U-N-S)
	CHECK(v.buyer.ids[0].scheme == "0060");
	CHECK(v.buyer.ids[0].id == "792820524");
	CHECK(v.seller.name == "BÜTTNER WIDGET COMPANY");
	REQUIRE(v.lines.size() == 2);
	CHECK(v.lines[0].id == "1");
	CHECK(v.lines[0].item.buyer_item_id == "157870"); // LIN+1++157870:IN
	CHECK(v.lines[0].item.name == "WIDGET");          // IMD+F++:::WIDGET
	CHECK(v.lines[0].quantity == "1020");             // QTY+47:1020:EA
	CHECK(v.lines[0].unit == "EA");
	CHECK(v.lines[0].net_amount == "1202.58");        // MOA+203:1202.58
	CHECK(v.lines[0].price.net == "1.179");           // PRI+INV:1.179
	CHECK(v.lines[1].net_amount == "410");            // MOA+203:410
	REQUIRE(v.allowances_charges.size() == 1);        // UNS+S ... ALC+C+ABG / MOA+8:525
	CHECK(v.allowances_charges[0].is_charge);
	CHECK(v.allowances_charges[0].amount == "525");
	CHECK(v.totals.payable == "2137.58");             // MOA+39:2137.58 = 1202.58 + 410 + 525
	CHECK(Find(r.warnings[0], "map.totals") == nullptr);
	CHECK(Find(r.warnings[0], "map.not_carried", "ALI") != nullptr); // ALI+US: country of origin, not in EN 16931 lines
}

TEST_CASE("INVOIC D93A: decimal comma, VAT in the summary, an impossible order date", "[edi_map]") {
	auto r = MapFile("staedi/invoic_d93a_una.edi", false); // UNA:+,? '
	REQUIRE(r.invoices.size() == 1);
	auto &v = r.invoices[0];
	CHECK(v.number == "9908001");
	CHECK(v.issue_date == "1999-08-02");             // DTM+3:19990802:102
	CHECK(v.seller.name == "Fahrradhandel Pedal");   // NAD+SE++Fahrradhandel Pedal++Wagingerstr. 5+München++81549
	CHECK(v.seller.address.lines == std::vector<std::string> {"Wagingerstr. 5"});
	CHECK(v.seller.address.city == "München");
	CHECK(v.seller.address.postcode == "81549");
	CHECK(v.buyer.name == "Huber GmbH");
	REQUIRE(v.lines.size() == 3);
	CHECK(v.lines[0].item.seller_item_id == "4711.001"); // LIN+1++4711.001 (no type: the seller's number)
	CHECK(v.lines[1].net_amount == "19.9");              // MOA+66:19,9
	CHECK(v.lines[1].price.net == "19.9");               // PRI+AAA:19,9
	CHECK(v.lines[2].quantity == "3");
	CHECK(v.totals.line_net == "777.4");                 // MOA+79:777,4 = 750 + 19,9 + 7,5
	CHECK(v.totals.tax == "124.38");                     // MOA+124:124,38
	CHECK(v.totals.tax_inclusive == "901.78");           // MOA+128:901,78
	CHECK(v.totals.payable == "901.78");
	REQUIRE(v.vat_breakdown.size() == 1);                // TAX+7+VAT+++:::16+S
	CHECK(v.vat_breakdown[0].rate == "16");
	CHECK(v.vat_breakdown[0].category == "S");
	CHECK(Find(r.warnings[0], "map.totals") == nullptr);
	auto *date = Find(r.warnings[0], "map.value", "19999715"); // RFF+ON:O0010001 / DTM+4:19999715:102 (month 97)
	REQUIRE(date != nullptr);
	CHECK(date->location.find("DTM+4") != std::string::npos);
	CHECK(Find(r.warnings[0], "map.not_carried", "DTM+4") == nullptr); // reported once, as the bad date
}

TEST_CASE("INVOIC D03B (smooks): released apostrophe, GLN, VAT ids under the party", "[edi_map]") {
	auto r = MapFile("smooks/invoic.txt", false);
	REQUIRE(r.invoices.size() >= 1);
	auto &v = r.invoices[0];
	CHECK(v.number == "539602");          // BGM+380+539602
	CHECK(v.issue_date == "1999-04-20");  // DTM+137:19990420:102
	REQUIRE(v.buyer.ids.size() == 1);     // NAD+BY+5708601000836::9 (9 = GS1)
	CHECK(v.buyer.ids[0].scheme == "0088");
	CHECK(v.buyer.ids[0].id == "5708601000836");
	CHECK(v.seller.name == "IBM UK");     // NAD+SU++IBM UK
	CHECK(v.seller.vat_id == "UK19430839"); // RFF+VA:UK19430839 under NAD+SU
	CHECK(v.buyer.vat_id == "UK37499919");
	CHECK(v.delivery.party.name == "MyCompany"); // NAD+DP+++MyCompany+MyStreet+MyTown++1234+UK
	CHECK(v.delivery.party.address.country == "UK");
	REQUIRE(v.lines.size() >= 1);
	CHECK(v.lines[0].item.name == "Collectors edition of The Hobbit with Tolkien's original colours on sleeve");
	CHECK(v.lines[0].net_amount == "49.15");     // MOA+66:49.15:GBP
	CHECK(v.lines[0].price.net == "9.83");       // PRI+AAA:9.83:CT::1:PCE
	CHECK(v.lines[0].price.base_quantity == "1");
	REQUIRE(v.lines[0].allowances_charges.size() == 1); // ALC+C / MOA+23:13.6:GBP
	CHECK(v.lines[0].allowances_charges[0].amount == "13.6");
}

TEST_CASE("X12 810 (stupidedi IN810): line amounts from quantity and price, TDS with two implied places",
          "[edi_map]") {
	auto r = MapFile("stupidedi/004010__IN810__pass__1.edi", true);
	REQUIRE(r.invoices.size() == 1);
	auto &v = r.invoices[0];
	CHECK(v.number == "00237058");                   // BIG|20211118|00237058|20211102|0691-0014403
	CHECK(v.issue_date == "2021-11-18");
	CHECK(v.purchase_order_reference == "0691-0014403");
	CHECK(v.delivery.party.name == "Store Shipping Address"); // N1|ST|Store Shipping Address|ZZ|1091581
	CHECK(v.delivery.party.address.city == "SAVANNAH");       // N4|SAVANNAH|GA|314014245
	REQUIRE(v.lines.size() == 2);
	CHECK(v.lines[0].quantity == "4");                         // IT1||4||70||||EN|9781501331978
	CHECK(v.lines[0].price.net == "70");
	CHECK(v.lines[0].net_amount == "280.00");
	CHECK(v.lines[0].item.standard_id.id == "9781501331978");
	CHECK(v.lines[0].item.name == "Retail Buying From Basics to Fashion"); // PID|F||||...
	CHECK(v.lines[1].net_amount == "5.66");
	CHECK(v.totals.payable == "285.66");                       // TDS|28566
	CHECK(Find(r.warnings[0], "map.totals") == nullptr);
}

TEST_CASE("X12 810 (staedi simple810): the second invoice's lines disagree with its total", "[edi_map]") {
	auto r = MapFile("staedi/simple810.edi", true);
	REQUIRE(r.invoices.size() == 2);
	CHECK(r.invoices[0].seller.name == "FOODSELLER"); // N1*RE*FOODSELLER (remit-to, no N1*SE)
	CHECK(r.invoices[0].buyer.name == "BUYSNACKS");   // N1*BT*BUYSNACKS
	CHECK(r.invoices[0].lines.size() == 7);
	CHECK(r.invoices[0].totals.payable == "2554.38");   // TDS*255438 = 207 × 12.34
	CHECK(Find(r.warnings[0], "map.totals") == nullptr);
	CHECK(r.invoices[1].lines.size() == 2);
	CHECK(r.invoices[1].totals.payable == "2554.38");   // kept as stated
	auto *w = Find(r.warnings[1], "map.totals");        // 50 × 12.34 + 100 × 12.34 = 1851.00
	REQUIRE(w != nullptr);
	CHECK(w->message.find("1851.00") != std::string::npos);
	CHECK(w->message.find("2554.38") != std::string::npos);
}

// ---- crew review 2026-12-15 (E1a): each case is a small hand-written message ---------------------------------------

namespace {
Mapped MapText(const std::string &text, bool x12) {
	ParseContext ctx;
	auto interchanges = x12 ? ParseX12(ByteView(text), ctx) : ParseEdifact(ByteView(text), ctx);
	Mapped out;
	for (auto &ic : interchanges) {
		for (auto &m : ic.messages) {
			REQUIRE_FALSE(m.failed);
			out.warnings.emplace_back();
			out.invoices.push_back(x12 ? MapX12Invoice(ic, m, out.warnings.back())
			                           : MapEdifactInvoic(ic, m, out.warnings.back()));
		}
	}
	REQUIRE(out.invoices.size() == 1);
	return out;
}

//! UNB..UNZ around the segments, with a correct UNT count.
std::string Invoic(const std::vector<std::string> &body) {
	std::string m = "UNH+1+INVOIC:D:96A:UN'";
	for (auto &s : body) {
		m += s + "'";
	}
	m += "UNT+" + std::to_string(body.size() + 2) + "+1'";
	return "UNB+UNOC:3+S:14+R:14+260110:0900+1'" + m + "UNZ+1+1'";
}

std::string X12(const std::vector<std::string> &body) {
	std::string isa = "ISA*00*          *00*          *ZZ*SENDER         *ZZ*RECEIVER       *260110*0900*U*00401*000000001*0*P*>~";
	std::string st = "ST*810*0001~";
	for (auto &s : body) {
		st += s + "~";
	}
	st += "SE*" + std::to_string(body.size() + 2) + "*0001~";
	return isa + "GS*IN*S*R*20260110*0900*1*X*004010~" + st + "GE*1*1~IEA*1*000000001~";
}

size_t Count(const std::vector<Diagnostic> &ws, const std::string &rule) {
	return std::count_if(ws.begin(), ws.end(), [&](const Diagnostic &w) { return w.rule == rule; });
}
} // namespace

TEST_CASE("F1: only the seller's and payee's bank accounts are payment accounts", "[edi_map]") {
	auto r = MapText(Invoic({"BGM+380+1+9", "DTM+137:20260110:102", "NAD+SU+++Seller", "FII+RB+DE02100500000024290661",
	                         "NAD+BY+++Buyer", "FII+RB+DE89370400440532013000", "CUX+2:EUR:4", "UNS+S", "MOA+9:10"}),
	                 false);
	auto &accounts = r.invoices[0].payment.accounts;
	REQUIRE(accounts.size() == 1);
	CHECK(accounts[0].iban == "DE02100500000024290661");
	CHECK(Find(r.warnings[0], "map.not_carried", "FII+RB") != nullptr); // the buyer's FII is reported, not paid to
}

TEST_CASE("F2: every stated total relationship is checked on its own", "[edi_map]") {
	SECTION("the line total matches, the invoice total does not") {
		// lines 100 = MOA+79, tax 19, but MOA+77 says 900
		auto r = MapText(Invoic({"BGM+380+1+9", "CUX+2:EUR:4", "LIN+1", "QTY+47:1", "MOA+203:100", "UNS+S", "MOA+79:100",
		                         "MOA+124:19", "MOA+77:900", "MOA+9:900"}),
		                 false);
		CHECK(Find(r.warnings[0], "map.totals", "900") != nullptr);
	}
	SECTION("prepaid amounts are subtracted before the amount due") {
		// 100 + 19 = 119 inclusive, 20 prepaid, 99 due: correct, no warning
		auto r = MapText(Invoic({"BGM+380+1+9", "CUX+2:EUR:4", "LIN+1", "QTY+47:1", "MOA+203:100", "UNS+S", "MOA+79:100",
		                         "MOA+124:19", "MOA+77:119", "MOA+113:20", "MOA+9:99"}),
		                 false);
		CHECK(Count(r.warnings[0], "map.totals") == 0);
	}
	SECTION("a summary ALC repeating a header ALC is not counted twice") {
		auto r = MapText(Invoic({"BGM+380+1+9", "CUX+2:EUR:4", "ALC+C++++FC", "MOA+8:10", "LIN+1", "QTY+47:1",
		                         "MOA+203:100", "UNS+S", "MOA+79:100", "MOA+9:110", "ALC+C++++FC", "MOA+8:10"}),
		                 false);
		CHECK(r.invoices[0].allowances_charges.size() == 1);
		CHECK(Count(r.warnings[0], "map.totals") == 0);
	}
}

TEST_CASE("F3: repeated values are reported, never silently replaced", "[edi_map]") {
	auto r = MapText(Invoic({"BGM+380+FIRST+9", "BGM+380+LAST+9", "CUX+2:EUR:4", "LIN+1", "QTY+47:1", "MOA+203:5",
	                         "MOA+106:7", "UNS+S", "MOA+9:5", "MOA+9:6"}),
	                 false);
	CHECK(r.invoices[0].number == "FIRST");
	CHECK(Find(r.warnings[0], "map.repeated", "number") != nullptr);
	CHECK(r.invoices[0].totals.payable == "5");
	CHECK(Find(r.warnings[0], "map.repeated", "MOA+9") != nullptr);
	CHECK(Find(r.warnings[0], "map.not_carried", "MOA+106") != nullptr); // a line amount nobody reads
}

TEST_CASE("F6: X12 taxes add up, line SAC and price basis count", "[edi_map]") {
	SECTION("two VAT TXI and one sales tax") {
		// lines 100; TXI VA 10 + VA 20 + ST 5 = 35; TDS 135.00
		auto r = MapText(X12({"BIG*20260110*INV1", "IT1*1*1*EA*100", "TDS*13500", "TXI*VA*10", "TXI*VA*20", "TXI*ST*5"}), true);
		CHECK(r.invoices[0].totals.tax == "30");
		CHECK(r.invoices[0].vat_breakdown.size() == 2);
		CHECK(Find(r.warnings[0], "map.other_tax", "TXI") != nullptr);
		CHECK(Count(r.warnings[0], "map.totals") == 0);
	}
	SECTION("IT105 HP: the price is per hundred") {
		// 250 × 4.00 per hundred = 10.00
		auto r = MapText(X12({"BIG*20260110*INV1", "IT1*1*250*EA*4*HP", "TDS*1000"}), true);
		CHECK(r.invoices[0].lines[0].net_amount == "10.00");
		CHECK(Count(r.warnings[0], "map.totals") == 0);
	}
	SECTION("an unknown price basis derives no line amount and skips the check") {
		auto r = MapText(X12({"BIG*20260110*INV1", "IT1*1*2*EA*4*ZZ", "TDS*999"}), true);
		CHECK(r.invoices[0].lines[0].net_amount.empty());
		CHECK(Count(r.warnings[0], "map.totals") == 0);
	}
	SECTION("a line SAC charge is part of the line") {
		// 1 × 100 + charge 5.00 = 105.00
		auto r = MapText(X12({"BIG*20260110*INV1", "IT1*1*1*EA*100", "SAC*C*D240***500", "TDS*10500"}), true);
		REQUIRE(r.invoices[0].lines[0].allowances_charges.size() == 1);
		CHECK(r.invoices[0].lines[0].allowances_charges[0].amount == "5"); // SAC05 500, N2
		CHECK(Count(r.warnings[0], "map.totals") == 0);
	}
}

TEST_CASE("F7: numbers are never read differently without a word", "[edi_map]") {
	SECTION("EDIFACT: a comma under the default point is read, with a warning") {
		auto r = MapText(Invoic({"BGM+380+1+9", "CUX+2:EUR:4", "UNS+S", "MOA+9:1,234"}), false);
		CHECK(r.invoices[0].totals.payable == "1.234");
		CHECK(Find(r.warnings[0], "map.value", "1,234") != nullptr);
	}
	SECTION("X12: a comma is not a decimal mark") {
		auto r = MapText(X12({"BIG*20260110*INV1", "IT1*1*1*EA*1,5", "TDS*150"}), true);
		CHECK(r.invoices[0].lines[0].price.net == "1,5"); // kept as text: the SQL layer reports map.value at the column
	}
	SECTION("X12: an N2 value with a decimal point is not two implied decimals") {
		auto r = MapText(X12({"BIG*20260110*INV1", "IT1*1*1*EA*12.34", "TDS*12.34"}), true);
		CHECK(r.invoices[0].totals.payable.empty());
		CHECK(Find(r.warnings[0], "map.value", "12.34") != nullptr);
	}
}

TEST_CASE("X12 without CUR is in US dollars, with a note", "[edi_map]") {
	auto r = MapText(X12({"BIG*20260110*INV1", "IT1*1*1*EA*10", "TDS*1000"}), true);
	CHECK(r.invoices[0].currency == "USD");
	auto *note = Find(r.warnings[0], "map.assumed", "USD");
	REQUIRE(note != nullptr);
	CHECK(note->severity == Severity::Info);
}

TEST_CASE("PRI: price and base quantity come from the same segment", "[edi_map]") {
	auto r = MapText(Invoic({"BGM+380+1+9", "CUX+2:EUR:4", "LIN+1", "QTY+47:100", "MOA+203:100", "PRI+AAA:100:::1:EA",
	                         "PRI+INV:200:::100:EA", "UNS+S", "MOA+9:100"}),
	                 false);
	auto &price = r.invoices[0].lines[0].price;
	CHECK(price.net == "100");
	CHECK(price.base_quantity == "1");
	CHECK(Find(r.warnings[0], "map.not_carried", "PRI+INV") != nullptr);
}

TEST_CASE("map.not_carried names a qualifier only where the segment has one", "[edi_map]") {
	auto r = MapText(X12({"BIG*20260110*INV1", "N1*BY*Buyer", "N2*Aaron Copeland", "N3*123 Symphony Street",
	                      "IT1*1*1*EA*10", "TDS*1000"}),
	                 true);
	CHECK(Find(r.warnings[0], "map.not_carried", "Aaron") == nullptr);
	CHECK(Find(r.warnings[0], "map.not_carried", "Symphony") == nullptr);
}

TEST_CASE("parties: the first per role wins, SF is not the seller, SO is a buyer", "[edi_map]") {
	SECTION("EDIFACT two suppliers") {
		auto r = MapText(Invoic({"BGM+380+1+9", "NAD+SU+++First", "NAD+SU+++Second", "CUX+2:EUR:4", "UNS+S", "MOA+9:1"}),
		                 false);
		CHECK(r.invoices[0].seller.name == "First");
		CHECK(Find(r.warnings[0], "map.repeated", "NAD+SU") != nullptr);
	}
	SECTION("X12 ship-from and sold-to") {
		auto r = MapText(X12({"BIG*20260110*INV1", "N1*SF*Warehouse", "N1*SE*Seller", "N1*SO*Sold To", "IT1*1*1*EA*10",
		                      "TDS*1000"}),
		                 true);
		CHECK(r.invoices[0].seller.name == "Seller");
		CHECK(r.invoices[0].buyer.name == "Sold To");
	}
	SECTION("X12 an N2 repeating the N1 name is not appended") {
		auto r = MapText(X12({"BIG*20260110*INV1", "N1*SE*XYZ Bank", "N2*XYZ Bank", "IT1*1*1*EA*10", "TDS*1000"}), true);
		CHECK(r.invoices[0].seller.name == "XYZ Bank");
	}
}

TEST_CASE("a skipped totals check says why", "[edi_map]") {
	auto r = MapText(Invoic({"BGM+380+1+9", "CUX+2:EUR:4", "LIN+1", "QTY+47:1", "LIN+2", "QTY+47:1", "MOA+203:5", "UNS+S",
	                         "MOA+9:999"}),
	                 false);
	auto *note = Find(r.warnings[0], "map.totals_unchecked", "");
	REQUIRE(note != nullptr);
	CHECK(note->severity == Severity::Info);
}

TEST_CASE("line RFF+CO is the line's order reference", "[edi_map]") {
	auto r = MapText(Invoic({"BGM+380+1+9", "CUX+2:EUR:4", "LIN+1", "QTY+47:1", "MOA+203:5", "PRI+AAA:5", "RFF+CO:PO-7:3",
	                         "UNS+S", "MOA+9:5"}),
	                 false);
	CHECK(r.invoices[0].lines[0].purchase_order_line_reference == "3");
	CHECK(Find(r.warnings[0], "map.not_carried", "RFF+CO") == nullptr);
}

TEST_CASE("mapper warning locations count segments from 0 like edi_segments", "[edi_map]") {
	auto r = MapText(Invoic({"BGM+380+1+9", "DTM+4:20261399:102", "CUX+2:EUR:4", "UNS+S", "MOA+9:1"}), false);
	// UNH is segment 0, BGM 1, DTM 2 (an order date the invoice has no column for, so the mapper checks it)
	REQUIRE(Find(r.warnings[0], "map.value", "20261399") != nullptr);
	CHECK(Find(r.warnings[0], "map.value", "20261399")->location == "segment 2 DTM+4");
}

TEST_CASE("mapper warnings are capped", "[edi_map]") {
	std::vector<std::string> body {"BGM+380+1+9", "CUX+2:EUR:4"};
	for (int i = 0; i < 500; i++) {
		body.push_back("ZZZ+Q" + std::to_string(i));
	}
	body.push_back("UNS+S");
	body.push_back("MOA+9:1");
	auto r = MapText(Invoic(body), false);
	CHECK(r.warnings[0].size() == kMaxEdiDiagnostics);
	CHECK(r.warnings[0].back().rule == "edi.diagnostics_capped");
}

TEST_CASE("X12 CTT01 is checked against the IT1 lines", "[edi_map]") {
	auto check = [](const std::string &file) {
		ParseContext ctx;
		auto ics = ParseX12(ByteView(file), ctx);
		std::vector<Diagnostic> found;
		CheckEdiStructure(ics.at(0).messages.at(0), found);
		return found;
	};
	CHECK(check(X12({"BIG*20260110*INV1", "IT1*1*1*EA*10", "TDS*1000", "CTT*1"})).empty());
	auto bad = check(X12({"BIG*20260110*INV1", "IT1*1*1*EA*10", "TDS*1000", "CTT*999"}));
	auto *w = Find(bad, "edi.structure.line_count", "999");
	REQUIRE(w != nullptr);
	CHECK(w->kind == DiagKind::EdiStructure);
	CHECK(EdiValidationError(w->rule)); // an error row in validate_document
}

// ---- follow-up crew 2026-12-15 (E1a fixes) -------------------------------------------------------------------------

TEST_CASE("follow-up F1: VAT stated only in the summary TAX groups is used for the check", "[edi_map]") {
	// 100 + TAX+7+VAT 19 (MOA+124 in the TAX group) = MOA+77 119: correct, no map.totals
	auto r = MapText(Invoic({"BGM+380+1+9", "CUX+2:EUR:4", "LIN+1", "QTY+47:1", "MOA+203:100", "UNS+S", "MOA+79:100",
	                         "MOA+77:119", "TAX+7+VAT+++:::19+S", "MOA+124:19"}),
	                 false);
	CHECK(Count(r.warnings[0], "map.totals") == 0);
	CHECK(r.invoices[0].totals.tax.empty()); // stated values are not corrected: no MOA+124 directly under UNS
}

TEST_CASE("follow-up F2: the amount due is checked without lines or allowances", "[edi_map]") {
	SECTION("no line amounts") {
		auto r = MapText(Invoic({"BGM+380+1+9", "CUX+2:EUR:4", "LIN+1", "QTY+47:1", "UNS+S", "MOA+77:119", "MOA+113:20",
		                         "MOA+9:999"}),
		                 false);
		CHECK(Find(r.warnings[0], "map.totals", "999") != nullptr); // 119 - 20 = 99, not 999
	}
	SECTION("a percentage-only allowance") {
		auto r = MapText(Invoic({"BGM+380+1+9", "CUX+2:EUR:4", "ALC+A+++95", "PCD+3:2", "LIN+1", "QTY+47:1",
		                         "MOA+203:100", "UNS+S", "MOA+79:100", "MOA+77:98", "MOA+113:0", "MOA+9:500"}),
		                 false);
		CHECK(Find(r.warnings[0], "map.totals_unchecked", "allowance") != nullptr);
		CHECK(Find(r.warnings[0], "map.totals", "500") != nullptr); // 98 - 0 = 98, not 500
	}
}

TEST_CASE("FTX+AAB is the payment terms, other FTX are notes (ADR 0006, E1b)", "[edi_map]") {
	auto r = MapText(Invoic({"BGM+380+1+9", "FTX+AAI+++Danke", "FTX+AAB+++Zahlbar in 30 Tagen:netto", "CUX+2:EUR:4",
	                         "LIN+1", "QTY+47:1", "MOA+203:100", "UNS+S", "MOA+79:100", "MOA+77:100"}),
	                 false);
	auto &v = r.invoices[0];
	CHECK(v.payment.terms == "Zahlbar in 30 Tagen netto");
	REQUIRE(v.notes.size() == 1);
	CHECK(v.notes[0].subject_code == "AAI");
}

TEST_CASE("X12 units are read as UN/ECE Rec 20 through the closed map; SAC02 ZZZZ is no reason code", "[edi_map]") {
	auto r = MapText(X12({"BIG*20260110*INV1", "IT1*1*2*EA*10", "IT1*2*1*XX*5", "TDS*2400",
	                      "SAC*A*ZZZZ***100**********Promo"}),
	                 true);
	auto &v = r.invoices[0];
	CHECK(v.lines[0].unit == "C62");
	CHECK(v.lines[1].unit.empty()); // XX is in no map: never passed on as if it were Rec 20
	CHECK(Find(r.warnings[0], "map.code", "XX") != nullptr);
	REQUIRE(v.allowances_charges.size() == 1);
	CHECK(v.allowances_charges[0].reason_code.empty());
	CHECK(v.allowances_charges[0].reason == "Promo");
}

TEST_CASE("follow-up F3: IT105 per hundred is the price's base quantity", "[edi_map]") {
	auto r = MapText(X12({"BIG*20260110*INV1", "IT1*1*250*EA*4*HP", "TDS*1000"}), true);
	auto &l = r.invoices[0].lines[0];
	CHECK(l.price.net == "4");
	CHECK(l.price.base_quantity == "100");
	CHECK(l.price.base_unit == "C62"); // X12 EA is Rec 20 C62 (the closed unit map, ADR 0006 decision 16)
	CHECK(l.net_amount == "10.00");
}

TEST_CASE("follow-up F4: a TXI VA amount that is not a number is not a tax of 0", "[edi_map]") {
	SECTION("line TXI") {
		auto r = MapText(X12({"BIG*20260110*INV1", "IT1*1*1*EA*100", "TXI*VA*bogus*19", "TDS*10000"}), true);
		CHECK(r.invoices[0].totals.tax.empty());
		CHECK(Find(r.warnings[0], "map.value", "bogus") != nullptr);
		CHECK(Count(r.warnings[0], "map.totals") == 0);
		CHECK(Find(r.warnings[0], "map.totals_unchecked", "TXI") != nullptr);
	}
	SECTION("summary TXI without an amount") {
		auto r = MapText(X12({"BIG*20260110*INV1", "IT1*1*1*EA*100", "TDS*11900", "TXI*VA**19"}), true);
		CHECK(r.invoices[0].totals.tax.empty());
		CHECK(Count(r.warnings[0], "map.totals") == 0);
	}
}

TEST_CASE("follow-up F5: CTT is a structure check, also without mapping", "[edi_map]") {
	auto file = X12({"BIG*20260110*INV1", "IT1*1*1*EA*10", "TDS*1000", "CTT*2"});
	ParseContext ctx;
	ParseOptions opts;
	opts.map = false;
	auto docs = ParseDocuments(ByteView(file), ctx, opts);
	REQUIRE(docs.size() == 1);
	CHECK(Find(docs[0].warnings, "edi.structure.line_count", "2") != nullptr);
	ParseContext vctx;
	auto v = ValidateDocuments(ByteView(file), vctx);
	bool error_row = false;
	for (auto &d : v) {
		for (auto &row : d.rows) {
			error_row |= row.rule == "edi.structure.line_count" && row.severity == "error";
		}
	}
	CHECK(error_row);
	ParseContext ok_ctx;
	auto ok = ParseDocuments(ByteView(X12({"BIG*20260110*INV1", "IT1*1*1*EA*10", "TDS*1000", "CTT*01"})), ok_ctx, opts);
	CHECK(Find(ok[0].warnings, "edi.structure.line_count") == nullptr); // 01 is 1
}

TEST_CASE("follow-up F6: a gross PRI never lends its base quantity to the net price", "[edi_map]") {
	auto r = MapText(Invoic({"BGM+380+1+9", "CUX+2:EUR:4", "LIN+1", "QTY+47:1", "MOA+203:10", "PRI+AAA:10",
	                         "PRI+AAB:1200:::100:EA", "UNS+S", "MOA+9:10"}),
	                 false);
	auto &p = r.invoices[0].lines[0].price;
	CHECK(p.net == "10");
	CHECK(p.base_quantity.empty());
	CHECK(Find(r.warnings[0], "map.value", "PRI+AAB") != nullptr);
}

TEST_CASE("follow-up F8: noise never crowds out a totals finding", "[edi_map]") {
	std::vector<std::string> body {"BGM+380+1+9", "CUX+2:EUR:4"};
	for (int i = 1; i <= 150; i++) {
		body.push_back("LIN+" + std::to_string(i));
		body.push_back("QTY+47:1");
		body.push_back("MOA+203:1,00"); // a decimal comma under the default point: one map.value each
	}
	body.push_back("UNS+S");
	body.push_back("MOA+79:999"); // the lines add up to 150
	auto file = Invoic(body);
	ParseContext ctx;
	auto docs = ParseDocuments(ByteView(file), ctx, ParseOptions());
	REQUIRE(docs.size() == 1);
	CHECK(Find(docs[0].warnings, "map.totals", "999") != nullptr);
}

TEST_CASE("follow-up F11: summary ALCs with another amount are kept", "[edi_map]") {
	auto r = MapText(Invoic({"BGM+380+1+9", "CUX+2:EUR:4", "ALC+C++++FC", "MOA+8:10", "LIN+1", "QTY+47:1",
	                         "MOA+203:100", "UNS+S", "MOA+79:100", "MOA+9:125", "ALC+C++++FC", "MOA+8:15"}),
	                 false);
	CHECK(r.invoices[0].allowances_charges.size() == 2);
	CHECK(Count(r.warnings[0], "map.totals") == 0);
}

TEST_CASE("follow-up F12: SAC*N is information, not an allowance", "[edi_map]") {
	auto r = MapText(X12({"BIG*20260110*INV1", "IT1*1*1*EA*100", "SAC*N*D240***500", "TDS*10000"}), true);
	CHECK(r.invoices[0].lines[0].allowances_charges.empty());
	CHECK(r.invoices[0].lines[0].net_amount == "100.00");
	CHECK(Find(r.warnings[0], "map.not_carried", "SAC+N") != nullptr);
}

TEST_CASE("follow-up F13: an interchange without messages still reports its envelope", "[edi_map]") {
	// interchange 2 has no message but UNZ says 1
	std::string file = Invoic({"BGM+380+1+9", "CUX+2:EUR:4", "UNS+S", "MOA+9:1"}) +
	                   "UNB+UNOC:3+S:14+R:14+260110:0900+2'UNZ+1+2'";
	ParseContext ctx;
	auto v = ValidateDocuments(ByteView(file), ctx);
	bool envelope = false;
	for (auto &d : v) {
		for (auto &row : d.rows) {
			envelope |= d.file_level && row.rule == "edi.syntax.count";
		}
	}
	CHECK(envelope);
}

// ---- second follow-up crew 2026-12-15 (N1-N6) ---------------------------------------------------------------------

TEST_CASE("N1: a summary ALC without a reason that repeats a header ALC is counted once", "[edi_map]") {
	auto r = MapText(Invoic({"BGM+380+1+9", "CUX+2:EUR:4", "ALC+C", "MOA+8:10", "LIN+1", "QTY+47:1", "MOA+203:100",
	                         "UNS+S", "MOA+79:100", "MOA+9:110", "ALC+C", "MOA+8:10"}),
	                 false);
	CHECK(r.invoices[0].allowances_charges.size() == 1);
	CHECK(Count(r.warnings[0], "map.totals") == 0);
	auto *w = Find(r.warnings[0], "map.repeated", "ALC");
	REQUIRE(w != nullptr);
	CHECK(w->severity == Severity::Info);
}

TEST_CASE("N2: a stated amount that is not a number is never read as 0", "[edi_map]") {
	SECTION("total tax") {
		auto r = MapText(Invoic({"BGM+380+1+9", "CUX+2:EUR:4", "LIN+1", "QTY+47:1", "MOA+203:100", "UNS+S",
		                         "MOA+124:bogus", "MOA+77:119"}),
		                 false);
		CHECK(Count(r.warnings[0], "map.totals") == 0);
		CHECK(Find(r.warnings[0], "map.totals_unchecked", "bogus") != nullptr);
	}
	SECTION("prepaid; the other relationships are still checked") {
		auto r = MapText(Invoic({"BGM+380+1+9", "CUX+2:EUR:4", "LIN+1", "QTY+47:1", "MOA+203:100", "UNS+S",
		                         "MOA+79:50", "MOA+77:119", "MOA+113:bogus", "MOA+9:99"}),
		                 false);
		CHECK(Find(r.warnings[0], "map.totals_unchecked", "bogus") != nullptr);
		CHECK(Find(r.warnings[0], "map.totals", "50.00") != nullptr); // (1) still runs: the lines are 100
		CHECK(Find(r.warnings[0], "map.totals", "99.00") == nullptr); // (3) is not compared
	}
}

TEST_CASE("N3: tokeniser noise never crowds out the CTT finding", "[edi_map]") {
	std::string noise;
	for (int i = 0; i < 120; i++) { // segments with invalid tags in the envelope: edi.syntax.tag each, past the cap
		noise += "ZZ" + std::to_string(100 + i) + "*X~";
	}
	auto file = X12({"BIG*20260110*INV1", "IT1*1*1*EA*10", "TDS*1000", "CTT*2"});
	file.insert(file.find("ST*810"), noise);
	ParseContext ctx;
	auto v = ValidateDocuments(ByteView(file), ctx);
	bool error_row = false;
	for (auto &d : v) {
		for (auto &row : d.rows) {
			error_row |= row.rule == "edi.structure.line_count" && row.severity == "error";
		}
	}
	CHECK(error_row);
}

TEST_CASE("N4: PRI bases are compared as numbers and with their units", "[edi_map]") {
	SECTION("no base and 1 are the same base") {
		auto r = MapText(Invoic({"BGM+380+1+9", "CUX+2:EUR:4", "LIN+1", "QTY+47:1", "MOA+203:10", "PRI+AAA:10",
		                         "PRI+AAB:12:::1:EA", "UNS+S", "MOA+9:10"}),
		                 false);
		CHECK(r.invoices[0].lines[0].price.gross == "12");
		CHECK(Find(r.warnings[0], "map.value", "PRI+AAB") == nullptr);
	}
	SECTION("another unit is another base") {
		auto r = MapText(Invoic({"BGM+380+1+9", "CUX+2:EUR:4", "LIN+1", "QTY+47:1", "MOA+203:10", "PRI+AAA:10:::1:KGM",
		                         "PRI+AAB:12000:::1:TNE", "UNS+S", "MOA+9:10"}),
		                 false);
		CHECK(r.invoices[0].lines[0].price.gross.empty());
		CHECK(Find(r.warnings[0], "map.value", "TNE") != nullptr);
	}
}

TEST_CASE("N5: an unreadable other tax leaves a known VAT total alone", "[edi_map]") {
	auto r = MapText(X12({"BIG*20260110*INV1", "IT1*1*1*EA*100", "TDS*11900", "TXI*VA*19*19", "TXI*ST*bogus"}), true);
	CHECK(r.invoices[0].totals.tax == "19");
	CHECK(Count(r.warnings[0], "map.totals") == 0);
	CHECK(Find(r.warnings[0], "map.totals_unchecked", "TXI") != nullptr);
}

TEST_CASE("N6: an empty TXI02 says why the tax total is empty", "[edi_map]") {
	auto r = MapText(X12({"BIG*20260110*INV1", "IT1*1*1*EA*100", "TDS*11900", "TXI*VA**19"}), true);
	CHECK(r.invoices[0].totals.tax.empty());
	CHECK(Find(r.warnings[0], "map.value", "TXI02") != nullptr);
}

TEST_CASE("SameTotals: what CheckTotals reads, compared as amounts", "[edi_map][totals]") {
	Invoice a;
	a.number = "1";
	a.totals.line_net = "150.50";
	a.totals.tax = "28.60";
	a.totals.payable = "179.10";
	a.lines.resize(2);
	a.lines[0].id = "1";
	a.lines[0].net_amount = "100.00";
	a.lines[1].id = "2";
	a.lines[1].net_amount = "50.50";
	a.vat_breakdown.resize(1);
	a.vat_breakdown[0].tax = "28.60";
	a.allowances_charges.resize(1);
	a.allowances_charges[0].is_charge = true;
	a.allowances_charges[0].amount = "0";
	Invoice b = a;

	SECTION("the same") {
		CHECK(SameTotals(a, b));
	}
	SECTION("another way to write an amount is no change") {
		b.lines[0].net_amount = "100";
		b.totals.payable = "179.1000";
		CHECK(SameTotals(a, b));
	}
	SECTION("what the check does not read is no change") {
		b.number = "2";
		b.issue_date = "2026-01-10";
		b.totals.tax_exclusive = "1";
		b.lines[0].quantity = "7";
		b.vat_breakdown[0].taxable = "1";
		b.allowances_charges[0].reason = "freight";
		CHECK(SameTotals(a, b));
	}
	SECTION("each amount the check reads") {
		auto changed = [&](const char *what, void (*change)(Invoice &)) {
			INFO(what);
			b = a;
			change(b);
			CHECK_FALSE(SameTotals(a, b));
			CHECK_FALSE(SameTotals(b, a));
		};
		changed("line_net", [](Invoice &v) { v.totals.line_net = "150.51"; });
		changed("allowances", [](Invoice &v) { v.totals.allowances = "1"; });
		changed("charges", [](Invoice &v) { v.totals.charges = "1"; });
		changed("tax", [](Invoice &v) { v.totals.tax = "28.61"; });
		changed("tax_inclusive", [](Invoice &v) { v.totals.tax_inclusive = "179.10"; });
		changed("prepaid", [](Invoice &v) { v.totals.prepaid = "1"; });
		changed("rounding", [](Invoice &v) { v.totals.rounding = "0.01"; });
		changed("payable", [](Invoice &v) { v.totals.payable = ""; });
		changed("a line's amount", [](Invoice &v) { v.lines[1].net_amount = "50.00"; });
		changed("a line's amount is gone", [](Invoice &v) { v.lines[1].net_amount = ""; });
		changed("a line is gone", [](Invoice &v) { v.lines.pop_back(); });
		changed("the tax of a rate", [](Invoice &v) { v.vat_breakdown[0].tax = "28.61"; });
		changed("a charge", [](Invoice &v) { v.allowances_charges[0].amount = "6.00"; });
		changed("a charge becomes an allowance", [](Invoice &v) { v.allowances_charges[0].is_charge = false; });
		changed("a charge no longer says what it is", [](Invoice &v) { v.allowances_charges[0].is_charge_unknown = true; });
		changed("a charge is gone", [](Invoice &v) { v.allowances_charges.clear(); });
	}
	SECTION("empty is not zero") {
		a.totals.prepaid = "0";
		CHECK_FALSE(SameTotals(a, b));
	}
	SECTION("text that is not an amount") {
		a.totals.tax = b.totals.tax = "n/a";
		CHECK(SameTotals(a, b));
		b.totals.tax = "none";
		CHECK_FALSE(SameTotals(a, b));
	}
}
