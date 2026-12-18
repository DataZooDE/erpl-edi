// Writing EDIFACT INVOIC and X12 810 (ADR 0006, decisions 11-18). The expected bytes are the golden files in
// test/data/edi_golden, written by hand from the D96A and 004010 segment layouts (see the comments in them) and checked
// with Smooks' D96A schema and stupidedi; they are never taken from the writer's own output.
#include "catch.hpp"
#include "edi_complete.hpp"
#include "edi_write_edi.hpp"
#include "edi_codelists.hpp"
#include "edi_decimal.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>

using namespace edi;

namespace {

std::string ReadFile(const std::string &path) {
	std::ifstream in(path, std::ios::binary);
	REQUIRE(in.good());
	std::ostringstream s;
	s << in.rdbuf();
	return s.str();
}

// The guide 05 billing row RE-2026-0101 (examples/05_billing_to_xrechnung.sql) as the SQL layer hands it over
// (DECIMAL and INTEGER columns as text), without buyer_reference (an EDI customer has no Leitweg-ID).
Invoice Billing() {
	Invoice v;
	v.number = "RE-2026-0101";
	v.issue_date = "2026-12-15";
	v.due_date = "2027-01-14";
	v.currency = "EUR";
	v.seller.name = "Muster Pumpen GmbH";
	v.seller.vat_id = "DE123456789";
	v.seller.address.lines = {"Industriestraße 5"};
	v.seller.address.postcode = "10115";
	v.seller.address.city = "Berlin";
	v.seller.address.country = "DE";
	v.seller.contact.name = "Erika Muster";
	v.seller.contact.phone = "+49 30 1234567";
	v.seller.contact.email = "rechnung@muster-pumpen.example";
	v.seller.electronic_address = {"EM", "rechnung@muster-pumpen.example"};
	v.buyer.name = "Stadtwerke Musterstadt";
	v.buyer.address.lines = {"Hafenstraße 1"};
	v.buyer.address.postcode = "20095";
	v.buyer.address.city = "Hamburg";
	v.buyer.address.country = "DE";
	v.buyer.electronic_address = {"EM", "eingang@stadtwerke.example"};
	v.payment.means_code = "58";
	PaymentAccount account;
	account.iban = "DE02120300000000202051";
	account.name = "Muster Pumpen GmbH";
	v.payment.terms = "Zahlbar innerhalb von 30 Tagen ohne Abzug.";
	v.payment.accounts = {account};
	auto line = [](const char *id, const char *qty, const char *unit, const char *price, const char *rate, const char *name) {
		InvoiceLine l;
		l.id = id;
		l.quantity = qty;
		l.unit = unit;
		l.price.net = price;
		l.vat.category = "S";
		l.vat.rate = rate;
		l.item.name = name;
		return l;
	};
	v.lines = {line("1", "4.0", "H87", "249.00", "19", "Kreiselpumpe KP-40"), line("2", "3.5", "HUR", "85.00", "19", "Montage"),
	           line("3", "1.0", "H87", "39.90", "7", "Fachbuch Pumpen")};
	return v;
}

// The US billing row INV-2026-0042 of test/sql/write_edi.test.
Invoice UsBilling() {
	Invoice v;
	v.number = "INV-2026-0042";
	v.issue_date = "2026-12-15";
	v.due_date = "2027-01-14";
	v.currency = "USD";
	v.purchase_order_reference = "PO-7781";
	v.payment.terms = "Net 30";
	v.seller.name = "Acme Pumps Inc";
	v.seller.ids = {{"0060", "123456789"}};
	v.seller.address.lines = {"100 Main Street"};
	v.seller.address.city = "Springfield";
	v.seller.address.subdivision = "IL";
	v.seller.address.postcode = "62701";
	v.seller.address.country = "US";
	v.buyer.name = "Riverside Water Co";
	v.buyer.address.lines = {"5 River Road"};
	v.buyer.address.city = "Riverside";
	v.buyer.address.subdivision = "CA";
	v.buyer.address.postcode = "92501";
	v.buyer.address.country = "US";
	InvoiceLine a;
	a.id = "1";
	a.quantity = "10";
	a.unit = "C62";
	a.price.net = "249.00";
	a.item.name = "Centrifugal pump CP-40";
	a.item.seller_item_id = "CP-40";
	a.item.standard_id = {"0160", "00012345678905"};
	InvoiceLine b;
	b.id = "2";
	b.quantity = "2.5";
	b.unit = "HUR";
	b.price.net = "85.00";
	b.item.name = "Installation";
	v.lines = {a, b};
	return v;
}

EdiWriteEnvelope EdifactEnvelope() {
	EdiWriteEnvelope e;
	e.sender = "4012345000009";
	e.sender_scheme = "14";
	e.receiver = "4098765000002";
	e.receiver_scheme = "14";
	e.control = "RE-2026-0101";
	e.date = "20261216";
	e.time = "0830";
	return e;
}

EdiWriteEnvelope X12Envelope() {
	EdiWriteEnvelope e;
	e.sender = "ACMEPUMPS";
	e.sender_scheme = "ZZ";
	e.receiver = "123456789";
	e.receiver_scheme = "01";
	e.control = "42";
	e.date = "20261216";
	e.time = "0830";
	return e;
}

WriteRequest Edifact(bool lossy = false) {
	return ParseWriteRequest("edifact", "", lossy);
}
WriteRequest X12(bool lossy = false) {
	return ParseWriteRequest("x12", "", lossy);
}

//! make oracle validates every interchange these tests write (Smooks for EDIFACT, stupidedi for X12): with
//! ERPL_EDI_ORACLE_DIR set, each one is kept there under `name`.
void Keep(const std::string &name, const WriteOutcome &o) {
	const char *dir = std::getenv("ERPL_EDI_ORACLE_DIR");
	if (dir == nullptr || !o.ok()) {
		return;
	}
	std::ofstream out(std::string(dir) + "/" + name, std::ios::binary);
	out << o.payload;
}

std::string Problems(const WriteOutcome &o, Severity at_least = Severity::Warning) {
	std::string out;
	for (auto &d : o.problems) {
		if (d.severity <= at_least) { // Error < Warning < Info
			out += "[" + d.rule + " " + d.location + "] " + d.message + "\n";
		}
	}
	return out;
}

bool Has(const WriteOutcome &o, const std::string &rule, const std::string &location, Severity severity = Severity::Error) {
	for (auto &d : o.problems) {
		if (d.rule == rule && d.location == location && d.severity == severity) {
			return true;
		}
	}
	return false;
}

} // namespace

TEST_CASE("EDIFACT: the guide 05 billing row is written byte for byte as the hand-made D96A golden file", "[write_edi]") {
	auto o = WriteEdiInvoice(Billing(), Edifact(), EdifactEnvelope());
	INFO(Problems(o));
	REQUIRE(o.ok());
	CHECK(o.payload == ReadFile("test/data/edi_golden/billing_RE-2026-0101.edi"));
	Keep("billing.edi", o);
	// routing metadata is an Info note, not an error (user decision 2026-12-16)
	CHECK(Has(o, "write.not_carried", "seller.electronic_address", Severity::Info));
	CHECK(Has(o, "write.not_carried", "buyer.electronic_address", Severity::Info));
}

TEST_CASE("EDI writers: the invoice's envelope is provenance, like profile: no note, no problem", "[write_edi]") {
	// an invoice read from an IDoc or an interchange carries the envelope it came in; the interchange written is
	// addressed by the COPY's options, and the read one is not reported
	auto v = Billing();
	v.envelope.sender = {"LS", "S4DCLNT100"};
	v.envelope.receiver = {"KU", "0000200100"};
	v.envelope.control_reference = "0000000000421337";
	v.envelope.prepared_at = "2026-12-15 10:15:00";
	v.envelope.test = true;
	auto o = WriteEdiInvoice(v, Edifact(), EdifactEnvelope());
	INFO(Problems(o));
	REQUIRE(o.ok());
	CHECK(o.payload == ReadFile("test/data/edi_golden/billing_RE-2026-0101.edi"));
	for (auto &d : o.problems) {
		CHECK(d.location.rfind("envelope", 0) != 0);
	}
}

TEST_CASE("X12: the US billing row is written byte for byte as the hand-made 004010 golden file", "[write_edi]") {
	auto o = WriteEdiInvoice(UsBilling(), X12(), X12Envelope());
	INFO(Problems(o));
	REQUIRE(o.ok());
	CHECK(o.payload == ReadFile("test/data/edi_golden/us_billing_INV-2026-0042.x12"));
	Keep("us_billing.x12", o);
}

TEST_CASE("EDI: content without a place fails the row unless allow_lossy; then it is a warning and listed", "[write_edi]") {
	auto v = Billing();
	v.buyer_reference = "04011000-12345-34";
	auto strict = WriteEdiInvoice(v, Edifact(), EdifactEnvelope());
	CHECK_FALSE(strict.ok());
	CHECK(Has(strict, "write.not_carried", "buyer_reference"));
	auto lossy = WriteEdiInvoice(v, Edifact(true), EdifactEnvelope());
	INFO(Problems(lossy));
	CHECK(lossy.ok());
	CHECK(Has(lossy, "write.not_carried", "buyer_reference", Severity::Warning));
	CHECK(std::find(lossy.dropped.begin(), lossy.dropped.end(), "buyer_reference") != lossy.dropped.end());
}

TEST_CASE("EDI: EN 16931's business rules do not apply (partner files: a charge without reason, a bare VAT number, "
          "a ZZ id, no due date)", "[write_edi]") {
	// as the staedi INVOIC D97B (ALC+C without a reason) and the stupidedi 810 (N104 under qualifier ZZ) are read
	auto v = Billing();
	v.due_date.clear();
	v.payment.terms.clear();
	v.seller.vat_id = "123456789";
	AllowanceCharge freight;
	freight.is_charge = true;
	freight.amount = "10.00";
	v.allowances_charges.push_back(freight);
	SchemeId zz;
	zz.scheme = "ZZ";
	zz.id = "STORE-0042";
	v.buyer.ids.push_back(zz);
	auto o = WriteEdiInvoice(v, Edifact(true), EdifactEnvelope());
	INFO(Problems(o, Severity::Info));
	CHECK(o.ok());
	CHECK_FALSE(Has(o, "write.missing", "allowances_charges[1].reason"));
	CHECK_FALSE(Has(o, "write.missing", "due_date", Severity::Warning));
	CHECK_FALSE(Has(o, "write.value", "seller.vat_id"));
	CHECK_FALSE(Has(o, "write.code", "buyer.ids[1].scheme"));
	// what EDIFACT has no place for is still named: C082 carries agencies 9 and 16 only
	CHECK(Has(o, "write.not_carried", "buyer.ids[1].scheme", Severity::Warning));
	CHECK(o.payload.find("ALC+C'MOA+8:10.00'") != std::string::npos);
	CHECK(o.payload.find("RFF+VA:123456789'") != std::string::npos);
	Keep("en_rules_off.edi", o);
	// and the same for X12 (ZZZZ: SAC02 with no code)
	auto us = WriteEdiInvoice(v, X12(true), X12Envelope());
	INFO(Problems(us, Severity::Info));
	CHECK_FALSE(Has(us, "write.missing", "allowances_charges[1].reason"));
	CHECK_FALSE(Has(us, "write.value", "seller.vat_id"));
}

TEST_CASE("EDIFACT: characters outside ISO 8859-1, or Latin-1 that reads as UTF-8, fail the row", "[write_edi]") {
	auto euro = Billing();
	euro.lines[0].item.name = "Pumpe 249 €";
	auto o = WriteEdiInvoice(euro, Edifact(), EdifactEnvelope());
	CHECK_FALSE(o.ok());
	CHECK(Has(o, "write.value", "lines[1].item.name"));
	CHECK(Problems(o).find("U+20AC") != std::string::npos);

	auto mojibake = Billing();
	mojibake.buyer.name = "MÃ¼ller AG"; // as UTF-8: C3 83 C2 BC; in Latin-1: C3 BC, which is UTF-8 for ü
	auto m = WriteEdiInvoice(mojibake, Edifact(), EdifactEnvelope());
	CHECK_FALSE(m.ok());
	CHECK(Has(m, "write.value", "buyer.name"));

	auto newline = Billing();
	newline.seller.contact.name = "Erika\nMuster";
	auto n = WriteEdiInvoice(newline, Edifact(), EdifactEnvelope());
	CHECK(Has(n, "write.value", "seller.contact.name"));
	// line breaks and tabs are the common case (XML notes and addresses): the message shows the repair in SQL
	CHECK(Problems(n).find("regexp_replace(") != std::string::npos);
	CHECK(Problems(o).find("regexp_replace(") == std::string::npos); // a € has no generic repair
}

TEST_CASE("EDIFACT: service characters in text are released with ?", "[write_edi]") {
	auto v = Billing();
	v.buyer.name = "A+B: O'Neil?";
	auto o = WriteEdiInvoice(v, Edifact(), EdifactEnvelope());
	INFO(Problems(o));
	REQUIRE(o.ok());
	CHECK(o.payload.find("NAD+BY+++A?+B?: O?'Neil??+Hafenstra\xDF" "e 1+Hamburg") != std::string::npos);
}

TEST_CASE("EDIFACT: text is split over component repeats at a single space; what does not fit is not carried", "[write_edi]") {
	// C080 party name: 5 × an..35
	auto v = Billing();
	std::string first(35, 'a'), second(35, 'b');
	v.buyer.name = first + " " + second; // 71 characters: two components, the space is the cut
	auto o = WriteEdiInvoice(v, Edifact(), EdifactEnvelope());
	INFO(Problems(o));
	REQUIRE(o.ok());
	CHECK(o.payload.find("NAD+BY+++" + first + ":" + second + "+") != std::string::npos);

	auto word = Billing();
	word.buyer.name = std::string(36, 'x'); // one word longer than 35: no space to cut at
	auto w = WriteEdiInvoice(word, Edifact(), EdifactEnvelope());
	CHECK(Has(w, "write.not_carried", "buyer.name"));
	auto cut = WriteEdiInvoice(word, Edifact(true), EdifactEnvelope());
	CHECK(cut.ok());
	CHECK(cut.payload.find("NAD+BY+++" + std::string(35, 'x') + "+") != std::string::npos);

	auto doubled = Billing();
	doubled.buyer.name = std::string(35, 'a') + "  b"; // the second piece starts with the extra space: it comes back
	auto d = WriteEdiInvoice(doubled, Edifact(), EdifactEnvelope());
	CHECK(d.ok());
	CHECK(d.payload.find("NAD+BY+++" + std::string(35, 'a') + ": b+") != std::string::npos);
	auto trailing = Billing();
	trailing.buyer.name = std::string(35, 'a') + " "; // an empty last piece would not come back
	CHECK(Has(WriteEdiInvoice(trailing, Edifact(), EdifactEnvelope()), "write.not_carried", "buyer.name"));
}

TEST_CASE("X12: separators and non-ASCII fail the row; no escape character exists", "[write_edi]") {
	for (auto bad : {"Acme*Pumps", "Acme~Pumps", "Acme>Pumps", "Acme^Pumps", "Acme Pümps"}) {
		auto v = UsBilling();
		v.seller.name = bad;
		auto o = WriteEdiInvoice(v, X12(), X12Envelope());
		INFO(bad);
		CHECK(Has(o, "write.value", "seller.name"));
	}
}

TEST_CASE("X12: units go through the closed Rec 20 map; an unmapped unit is write.code", "[write_edi]") {
	CHECK(X12UnitFor("C62") == "EA");
	CHECK(X12UnitFor("H87") == "PC");
	CHECK(X12UnitFor("HUR") == "HR");
	CHECK(X12UnitFor("KGM") == "KG");
	CHECK(Rec20ForX12Unit("EA") == "C62");
	CHECK(Rec20ForX12Unit("HR") == "HUR");
	CHECK(X12UnitFor("EA").empty()); // Rec 20 EA is not in the map: C62 or H87 say what is meant
	// every X12 355 code of the map reads as a code of the EN 16931 unit list (BR-CL-23) and writes back as itself:
	// package units are Rec 21 (X + code), not the bare X12 letters (BX box, CA case, CT carton, PK package, RL roll)
	for (const char *x12 : {"EA", "PC", "HR", "MJ", "DA", "WK", "MO", "YR", "KG", "GR", "LT", "MR", "DZ", "PR", "ST",
	                        "BX", "CA", "CT", "PK", "RL", "LB", "FT", "IN", "GA", "KH"}) {
		INFO(x12);
		auto rec20 = Rec20ForX12Unit(x12);
		CHECK(std::string(x12).size() == 2); // X12 355 is ID 2/2
		CHECK(InCodeList(CodeList::Unit, rec20));
		CHECK(X12UnitFor(rec20) == x12);
	}
	CHECK(Rec20ForX12Unit("BX") == "XBX");
	CHECK(Rec20ForX12Unit("CA") == "XCS");
	CHECK(Rec20ForX12Unit("CT") == "XCT");
	CHECK(X12UnitFor("SET") == "ST"); // crew F3: 'SET' is three characters, X12 says ST
	// one line per mapped unit, for stupidedi in make oracle (it checks IT103 against the 355 code list)
	auto all = UsBilling();
	auto line = all.lines[0];
	all.lines.clear();
	for (const char *x12 : {"EA", "PC", "HR", "MJ", "DA", "WK", "MO", "YR", "KG", "GR", "LT", "MR", "DZ", "PR", "ST",
	                        "BX", "CA", "CT", "PK", "RL", "LB", "FT", "IN", "GA", "KH"}) {
		line.id = std::to_string(all.lines.size() + 1);
		line.unit = Rec20ForX12Unit(x12);
		line.net_amount.clear();
		all.lines.push_back(line);
	}
	all.totals = Totals();
	auto every = WriteEdiInvoice(all, X12(), X12Envelope());
	INFO(Problems(every, Severity::Info));
	CHECK(every.ok());
	Keep("all_units.x12", every);
	auto v = UsBilling();
	v.lines[1].unit = "MTQ"; // cubic metre: no X12 code in the map
	auto o = WriteEdiInvoice(v, X12(), X12Envelope());
	CHECK(Has(o, "write.code", "lines[2].unit"));
}

TEST_CASE("X12: what the 810 cannot represent is named", "[write_edi]") {
	auto base10 = UsBilling();
	base10.lines[0].price.base_quantity = "10"; // IT105 knows per unit, hundred, thousand
	CHECK(Has(WriteEdiInvoice(base10, X12(), X12Envelope()), "write.value", "lines[1].price.base_quantity"));

	auto vat = UsBilling();
	vat.lines[0].vat.category = "S";
	vat.lines[0].vat.rate = "7";
	vat.lines[1].vat.category = "S";
	vat.lines[1].vat.rate = "7";
	auto o = WriteEdiInvoice(vat, X12(), X12Envelope());
	CHECK(Has(o, "write.not_carried", "lines[1].vat.category"));

	auto credit = UsBilling();
	credit.type_code = "384"; // corrected invoice: BIG07 has no such code
	CHECK(Has(WriteEdiInvoice(credit, X12(), X12Envelope()), "write.value", "type_code"));
}

TEST_CASE("EDI envelope: ids, schemes and control numbers are checked against UNB and ISA", "[write_edi]") {
	auto e = X12Envelope();
	CHECK(CheckEnvelope(EdiTarget::X12, e).empty());
	e.sender = "A"; // GS02 needs at least two characters
	CHECK_FALSE(CheckEnvelope(EdiTarget::X12, e).empty());
	e.sender = std::string(15, 'A');
	CHECK(CheckEnvelope(EdiTarget::X12, e).empty());
	e.sender = std::string(16, 'A');
	CHECK_FALSE(CheckEnvelope(EdiTarget::X12, e).empty());
	e = X12Envelope();
	e.sender_scheme = "";
	CHECK_FALSE(CheckEnvelope(EdiTarget::X12, e).empty());
	e = X12Envelope();
	e.version = "004011";
	CHECK_FALSE(CheckEnvelope(EdiTarget::X12, e).empty());

	CHECK(IsControlNumber(EdiTarget::X12, "1"));
	CHECK(IsControlNumber(EdiTarget::X12, "999999999"));
	CHECK_FALSE(IsControlNumber(EdiTarget::X12, "0"));
	CHECK_FALSE(IsControlNumber(EdiTarget::X12, "1000000000"));
	CHECK_FALSE(IsControlNumber(EdiTarget::X12, "RE-1"));
	CHECK(IsControlNumber(EdiTarget::Edifact, "RE-2026-0101"));
	CHECK_FALSE(IsControlNumber(EdiTarget::Edifact, "RE-2026-0101-AB")); // 15 characters
	CHECK_FALSE(IsControlNumber(EdiTarget::Edifact, "RE 1"));
	CHECK_FALSE(IsControlNumber(EdiTarget::Edifact, "RE+1"));

	auto f = EdifactEnvelope();
	f.sender_scheme = "";
	CHECK(CheckEnvelope(EdiTarget::Edifact, f).empty()); // the scheme is optional in UNB
	f.receiver = std::string(36, '1');
	CHECK_FALSE(CheckEnvelope(EdiTarget::Edifact, f).empty());
}

TEST_CASE("X12 005010: ISA11 is the repetition separator, ISA12 and GS08 follow the version", "[write_edi]") {
	auto e = X12Envelope();
	e.version = "005010";
	auto o = WriteEdiInvoice(UsBilling(), X12(), e);
	INFO(Problems(o));
	REQUIRE(o.ok());
	REQUIRE(o.payload.size() > 106);
	CHECK(o.payload.substr(0, 106).find("*^*00501*000000042*0*P*>~") != std::string::npos);
	CHECK(o.payload.find("*42*X*005010~") != std::string::npos);
	Keep("us_billing_005010.x12", o);
	CHECK(o.payload[105] == '~');
}

TEST_CASE("EDIFACT D01B and the test indicator", "[write_edi]") {
	auto e = EdifactEnvelope();
	e.version = "D01B";
	e.test = true;
	auto o = WriteEdiInvoice(Billing(), Edifact(), e);
	INFO(Problems(o));
	REQUIRE(o.ok());
	CHECK(o.payload.find("+RE-2026-0101++++++1'UNH+1+INVOIC:D:01B:UN'") != std::string::npos);
	Keep("billing_d01b.edi", o);
}

TEST_CASE("EDIFACT: a full invoice reads back as written (allowances, parties, references, notes, period)", "[write_edi]") {
	auto v = Billing();
	v.notes = {{"", "Vielen Dank für Ihren Auftrag"}, {"REG", "Muster Pumpen GmbH, HRB 12345, AG Berlin"}};
	v.purchase_order_reference = "PO-4711";
	v.contract_reference = "RV-2026-7";
	v.preceding_invoices = {{"RE-2026-0042", "2026-11-30"}};
	v.period_start = "2026-12-01";
	v.period_end = "2026-12-31";
	v.delivery.date = "2026-12-10";
	v.delivery.party.name = "Pumpwerk Nord";
	v.delivery.party.address.city = "Hamburg";
	v.delivery.party.address.country = "DE";
	v.seller.ids = {{"0088", "4012345000009"}};
	v.seller.legal_id = {"", "HRB 12345"};
	v.buyer.vat_id = "DE987654321";
	v.payee.name = "Factoring AG";
	v.payment.terms = "Zahlbar innerhalb von 30 Tagen ohne Abzug"; // FTX+AAB, 5 × 70 characters (no '.' here)
	v.lines[0].price.gross = "259.00"; // 10.00 off per piece
	v.lines[0].item.description = std::string("Edelstahl, ") + std::string(30, 'x') + " DN 40 PN 16";
	AllowanceCharge rabatt;
	rabatt.base_amount = "996.00";
	rabatt.percent = "5";
	rabatt.reason = "Mengenrabatt";
	rabatt.reason_code = "95";
	v.lines[0].allowances_charges = {rabatt}; // 49.80 off line 1: 946.20
	AllowanceCharge fracht;
	fracht.is_charge = true;
	fracht.amount = "25.00";
	fracht.reason = "Fracht";
	fracht.vat_category = "S";
	fracht.vat_rate = "19";
	v.allowances_charges = {fracht};
	auto o = WriteEdiInvoice(v, Edifact(), EdifactEnvelope());
	INFO(Problems(o, Severity::Info));
	REQUIRE(o.ok());
	CHECK(o.dropped.empty());
	auto &p = o.payload;
	CHECK(p.find("NAD+SE+4012345000009::9++Muster Pumpen GmbH") != std::string::npos); // C082 agency 9 = GLN
	CHECK(p.find("RFF+XA:HRB 12345'") != std::string::npos);
	CHECK(p.find("FTX+AAI+++Vielen Dank f\xFCr Ihren Auftrag'") != std::string::npos); // ü as ISO 8859-1 FC
	CHECK(p.find("DTM+263:20261201-20261231:718'") != std::string::npos);
	CHECK(p.find("RFF+IV:RE-2026-0042'DTM+171:20261130:102'") != std::string::npos);
	CHECK(p.find("PRI+AAA:249'PRI+AAB:259'") != std::string::npos);
	CHECK(p.find("ALC+A+:95+++:::Mengenrabatt'PCD+1:5'MOA+8:49.80'MOA+25:996.00'") != std::string::npos);
	CHECK(p.find("ALC+C++++:::Fracht'MOA+8:25.00'TAX+7+VAT+++:::19+S'") != std::string::npos);
	CHECK(p.find("MOA+203:946.20'") != std::string::npos);
	// the description after the name, in IMD pairs of 35 cut at single spaces
	CHECK(p.find("IMD+F++:::Kreiselpumpe KP-40'IMD+F++:::Edelstahl,:" + std::string(30, 'x') + " DN'IMD+F++:::40 PN 16'") !=
	      std::string::npos);
	CHECK(p.find("MOA+259:25.00'") != std::string::npos);
	CHECK(p.find("NAD+PE+++Factoring AG'") != std::string::npos);
	CHECK(p.find("FTX+AAB+++Zahlbar innerhalb von 30 Tagen ohne Abzug'") != std::string::npos);
	Keep("full.edi", o);
}

TEST_CASE("X12: a credit memo with allowances, a price per hundred and a remit-to party reads back as written", "[write_edi]") {
	auto v = UsBilling();
	v.type_code = "381";
	v.lines[1].price.base_quantity = "100";
	v.lines[1].price.net = "8500"; // per hundred hours: 2.5 × 8500 / 100 = 212.50, as before
	AllowanceCharge promo;
	promo.amount = "24.90";
	promo.reason = "Promotional allowance";
	promo.reason_code = "C310"; // an X12 1300 code (four characters) goes to SAC02
	v.lines[0].allowances_charges = {promo}; // 2490.00 - 24.90 = 2465.10
	AllowanceCharge freight;
	freight.is_charge = true;
	freight.amount = "45.00";
	freight.reason = "Freight";
	v.allowances_charges = {freight};
	v.payee.name = "Acme Lockbox";
	v.seller.contact = {"Jane Doe", "555-0100", "ar@acme.example"};
	v.buyer.name = "Riverside County Water and Sanitation District Procurement Office North";
	v.delivery.date = "2026-12-10";
	auto o = WriteEdiInvoice(v, X12(), X12Envelope());
	INFO(Problems(o, Severity::Info));
	REQUIRE(o.ok());
	CHECK(o.dropped.empty());
	auto &p = o.payload;
	CHECK(p.find("BIG*20261215*INV-2026-0042**PO-7781***CR~") != std::string::npos);
	CHECK(p.find("IT1*2*2.5*HR*8500*HP~") != std::string::npos);
	CHECK(p.find("SAC*A*C310***2490**********Promotional allowance~") != std::string::npos);
	CHECK(p.find("SAC*C*ZZZZ***4500**********Freight~") != std::string::npos);
	CHECK(p.find("N1*RI*Acme Lockbox~") != std::string::npos);
	CHECK(p.find("PER*IC*Jane Doe*TE*555-0100*EM*ar@acme.example~") != std::string::npos);
	// N102 holds 60 characters; the rest of the name follows in N2, cut at a space
	CHECK(p.find("N1*BY*Riverside County Water and Sanitation District Procurement~N2*Office North~") != std::string::npos);
	CHECK(p.find("DTM*011*20261210~") != std::string::npos);
	Keep("credit_memo.x12", o);
	CHECK(p.find("TDS*272260~") != std::string::npos); // 2465.10 + 212.50 + 45.00 = 2722.60, N2
}

TEST_CASE("EDI: an account number goes where the reader will find it; an id needs its value (found by the property "
          "test)", "[write_edi]") {
	// FII C078 3194 holds an IBAN or another account number; the reader tells them apart by their shape
	auto v = Billing();
	v.payment.accounts[0].iban = "12.345";
	auto o = WriteEdiInvoice(v, Edifact(), EdifactEnvelope());
	INFO(Problems(o, Severity::Info));
	CHECK(Has(o, "write.value", "payment.accounts[1].iban"));
	CHECK_FALSE(Has(o, "write.internal", "payment.accounts[1].iban"));
	auto w = Billing();
	w.payment.accounts[0].iban.clear();
	w.payment.accounts[0].account_number = "DE02120300000000202051";
	auto wo = WriteEdiInvoice(w, Edifact(), EdifactEnvelope());
	INFO(Problems(wo, Severity::Info));
	CHECK(Has(wo, "write.value", "payment.accounts[1].account_number"));
	auto plain = Billing();
	plain.payment.accounts[0].iban.clear();
	plain.payment.accounts[0].account_number = "0123456789";
	CHECK(WriteEdiInvoice(plain, Edifact(), EdifactEnvelope()).ok());

	// a scheme without its id has nothing to qualify: it is named, not written as an empty C082 / N103
	for (bool x12 : {false, true}) {
		auto p = x12 ? UsBilling() : Billing();
		SchemeId gln;
		gln.scheme = "0088";
		p.seller.ids = {gln};
		auto po = WriteEdiInvoice(p, x12 ? X12(true) : Edifact(true), x12 ? X12Envelope() : EdifactEnvelope());
		INFO(Problems(po, Severity::Info));
		CHECK(po.ok());
		CHECK(Has(po, "write.not_carried", "seller.ids[1].scheme", Severity::Warning));
	}
}

TEST_CASE("EDI: a line with a VAT rate but no category is taxed and grouped under its rate (crew F1)", "[write_edi]") {
	for (bool x12 : {false, true}) {
		auto v = x12 ? UsBilling() : Billing();
		v.lines.resize(1);
		v.lines[0].quantity = "1";
		v.lines[0].price.net = "100";
		v.lines[0].net_amount.clear();
		v.lines[0].vat.category.clear();
		v.lines[0].vat.rate = "19";
		v.allowances_charges.clear();
		v.totals = Totals();
		v.vat_breakdown.clear();
		auto o = WriteEdiInvoice(v, x12 ? X12(true) : Edifact(true), x12 ? X12Envelope() : EdifactEnvelope());
		INFO((x12 ? "x12 " : "edifact ") << Problems(o, Severity::Info));
		REQUIRE(o.ok());
		// 100.00 at 19 %: 19.00 VAT, 119.00 due
		CHECK(o.invoice.totals.tax == "19.00");
		CHECK(o.invoice.totals.payable == "119.00");
		REQUIRE(o.invoice.vat_breakdown.size() == 1);
		CHECK(o.invoice.vat_breakdown[0].category.empty());
		// the same breakdown, given, is accepted
		v.vat_breakdown = {VatBreakdown{"", "19", "100.00", "19.00", "", ""}};
		auto given = WriteEdiInvoice(v, x12 ? X12(true) : Edifact(true), x12 ? X12Envelope() : EdifactEnvelope());
		INFO(Problems(given, Severity::Info));
		CHECK(given.ok());
	}
}

TEST_CASE("X12: a prepaid or rounding amount is refused even with allow_lossy; an IT1 needs its unit (crew F2, F6)",
          "[write_edi]") {
	// TDS01 is read as the amount due: dropping the prepaid 190 would ask the partner for the full 2702.50
	auto v = UsBilling();
	v.totals.prepaid = "190.00";
	auto o = WriteEdiInvoice(v, X12(true), X12Envelope());
	INFO(Problems(o, Severity::Info));
	CHECK_FALSE(o.ok());
	CHECK(Has(o, "write.value", "totals.prepaid"));
	auto r = UsBilling();
	r.totals.rounding = "0.01";
	CHECK(Has(WriteEdiInvoice(r, X12(true), X12Envelope()), "write.value", "totals.rounding"));
	// EDIFACT has MOA+113 and MOA+165 for them
	auto e = Billing();
	e.totals.prepaid = "100.00";
	auto eo = WriteEdiInvoice(e, Edifact(), EdifactEnvelope());
	INFO(Problems(eo, Severity::Info));
	CHECK(eo.ok());

	// IT102, IT103 and IT104 come together (X12 syntax note P020304)
	auto u = UsBilling();
	u.lines[0].unit.clear();
	auto uo = WriteEdiInvoice(u, X12(true), X12Envelope());
	CHECK(Has(uo, "write.value", "lines[1].unit"));
}

TEST_CASE("X12: a line's VAT rate goes in a TXI after its IT1, before its PID (crew F4)", "[write_edi]") {
	auto v = UsBilling();
	v.lines[0].vat.rate = "19";
	auto o = WriteEdiInvoice(v, X12(true), X12Envelope());
	INFO(Problems(o, Severity::Info));
	REQUIRE(o.ok());
	// 10 × 249.00 = 2490.00 at 19 %: 473.10
	CHECK(o.payload.find("~TXI*VA*473.10*19~PID*F****Centrifugal pump CP-40~") != std::string::npos);
	CHECK(std::find(o.dropped.begin(), o.dropped.end(), "lines[1].vat.rate") == o.dropped.end());
	Keep("line_txi.x12", o);
}

namespace {
OtherParty Other(const std::string &role, const std::string &name) {
	OtherParty o;
	o.role = role;
	o.party.name = name;
	return o;
}
} // namespace

TEST_CASE("EDI: party role pairs are written as read; skipped list entries do not shift the self-check (crew F5, F7)",
          "[write_edi]") {
	// EDIFACT: a file with NAD+SU and NAD+SE reads as seller (SU) and other_parties SE; BY and IV likewise
	auto v = Billing();
	v.other_parties = {Other("XX", "Unknown role first"), Other("IV", "Invoicee GmbH"), Other("SE", "Sales office"),
	                   Other("ZZZ", "Another")};
	auto o = WriteEdiInvoice(v, Edifact(), EdifactEnvelope());
	INFO(Problems(o, Severity::Info));
	REQUIRE(o.ok());
	CHECK(o.payload.find("NAD+SU+") != std::string::npos);
	CHECK(o.payload.find("NAD+SE+++Sales office'") != std::string::npos);
	CHECK(o.payload.find("NAD+IV+++Invoicee GmbH'") != std::string::npos);
	Keep("role_pairs.edi", o);

	// X12: N1*BY with N1*BT (bill to) and N1*SF (ship from) beside it
	auto u = UsBilling();
	u.other_parties = {Other("BT", "Riverside Accounts Payable"), Other("SF", "Springfield Warehouse")};
	auto uo = WriteEdiInvoice(u, X12(), X12Envelope());
	INFO(Problems(uo, Severity::Info));
	REQUIRE(uo.ok());
	CHECK(uo.payload.find("~N1*BT*Riverside Accounts Payable~") != std::string::npos);
	CHECK(uo.payload.find("~N1*SF*Springfield Warehouse~") != std::string::npos);
	Keep("role_pairs.x12", uo);

	// a role the reader would take as the column itself cannot stay an extra: it is named
	auto su = Billing();
	su.other_parties = {Other("SU", "Second supplier")};
	auto suo = WriteEdiInvoice(su, Edifact(true), EdifactEnvelope());
	INFO(Problems(suo, Severity::Info));
	CHECK(suo.ok());
	CHECK(Has(suo, "write.not_carried", "other_parties[1].role", Severity::Warning));

	// under allow_lossy an FTX+AAB note is left out; the note after it reads back at the earlier index
	auto n = Billing();
	n.notes = {Note{"AAB", "terms as a note"}, Note{"REG", "Amtsgericht Berlin HRB 12345"}};
	auto no = WriteEdiInvoice(n, Edifact(true), EdifactEnvelope());
	INFO(Problems(no, Severity::Info));
	CHECK(no.ok());
	CHECK_FALSE(Has(no, "write.internal", "notes[2].text"));
}

TEST_CASE("EDI: the self-check compares identifiers exactly and derived values too (crew F7)", "[write_edi]") {
	auto v = Billing();
	v.number = "00042";
	auto o = WriteEdiInvoice(v, Edifact(), EdifactEnvelope());
	REQUIRE(o.ok());
	auto w = WriteEdifact(o.invoice, EdifactEnvelope(), false);
	REQUIRE_FALSE(w.payload.empty());
	CHECK(SelfCheckEdi(EdiTarget::Edifact, o.invoice, w).empty());
	// a writer bug that drops the leading zeros: the decimals are equal, the invoice numbers are not
	auto bad = w;
	auto at = bad.payload.find("+00042+");
	REQUIRE(at != std::string::npos);
	bad.payload.replace(at, 7, "+42+");
	auto found = SelfCheckEdi(EdiTarget::Edifact, o.invoice, bad);
	REQUIRE(found.size() == 1);
	CHECK(found[0].location == "number");
	// text compares as text too: an item name '007' that reads back as '7' is named
	auto t = Billing();
	t.lines[0].item.name = "007";
	auto ot = WriteEdiInvoice(t, Edifact(), EdifactEnvelope());
	REQUIRE(ot.ok());
	auto wt = WriteEdifact(ot.invoice, EdifactEnvelope(), false);
	auto imd = wt.payload.find(":::007'");
	REQUIRE(imd != std::string::npos);
	wt.payload.replace(imd, 7, ":::7'");
	auto named = SelfCheckEdi(EdiTarget::Edifact, ot.invoice, wt);
	REQUIRE(named.size() == 1);
	CHECK(named[0].location == "lines[1].item.name");

	// a value the writer leaves to the reader (Derived) must come back when the read invoice is completed: the X12
	// 810 has no line total, the lines say it. An invoice that claims another line total than its lines is named.
	auto x = WriteEdiInvoice(UsBilling(), X12(), X12Envelope());
	REQUIRE(x.ok());
	auto w12 = WriteX12(x.invoice, X12Envelope(), false);
	REQUIRE(w12.derived.count("totals.line_net"));
	REQUIRE(SelfCheckEdi(EdiTarget::X12, x.invoice, w12).empty());
	auto claimed = x.invoice;
	claimed.totals.line_net = "1.00";
	auto derived = SelfCheckEdi(EdiTarget::X12, claimed, w12);
	REQUIRE(derived.size() == 1);
	CHECK(derived[0].location == "totals.line_net");
}

TEST_CASE("EDI: text with two spaces in a row is split and reads back; cut under allow_lossy (crew F9)", "[write_edi]") {
	for (bool x12 : {false, true}) {
		auto v = x12 ? UsBilling() : Billing();
		v.seller.name = "Acme  Widgets " + std::string(30, 'x') + " " + std::string(30, 'y') + " Ltd";
		auto o = WriteEdiInvoice(v, x12 ? X12() : Edifact(), x12 ? X12Envelope() : EdifactEnvelope());
		INFO((x12 ? "x12 " : "edifact ") << Problems(o, Severity::Info));
		CHECK(o.ok()); // the self-check reads it back with both spaces
		CHECK(o.payload.find("Acme  Widgets") != std::string::npos);
	}
	// a note too long even under allow_lossy keeps what fits, the double space included
	auto n = Billing();
	n.notes = {Note{"REG", "Acme  Widgets " + std::string(400, 'x')}};
	auto no = WriteEdiInvoice(n, Edifact(true), EdifactEnvelope());
	INFO(Problems(no, Severity::Info));
	CHECK(no.ok());
	CHECK(no.payload.find("FTX+REG+++Acme  Widgets:") != std::string::npos);
}

TEST_CASE("EDI: lists longer than the message's repeat limits fail the row (crew F8)", "[write_edi]") {
	auto notes = [](size_t n) {
		std::vector<Note> out;
		for (size_t i = 0; i < n; i++) {
			out.push_back(Note {"", "note " + std::to_string(i + 1)});
		}
		return out;
	};
	// X12 004010 810: NTE repeats 100 times
	auto x = UsBilling();
	x.notes = notes(100);
	auto hundred = WriteEdiInvoice(x, X12(), X12Envelope());
	INFO(Problems(hundred, Severity::Warning));
	CHECK(hundred.ok());
	x.notes = notes(101);
	CHECK(Has(WriteEdiInvoice(x, X12(), X12Envelope()), "write.value", "notes"));
	// D96A INVOIC: 10 header FTX, the payment terms (FTX+AAB) among them; D01B allows 99
	auto e = Billing(); // has payment terms
	e.notes = notes(9);
	CHECK(WriteEdiInvoice(e, Edifact(), EdifactEnvelope()).ok());
	e.notes = notes(10);
	CHECK(Has(WriteEdiInvoice(e, Edifact(), EdifactEnvelope()), "write.value", "notes"));
	auto d01b = EdifactEnvelope();
	d01b.version = "D01B";
	CHECK(WriteEdiInvoice(e, Edifact(), d01b).ok());
	// a line's allowances: 15 ALC groups in D96A, 25 SAC loops in X12
	AllowanceCharge off;
	off.amount = "0.01";
	off.reason_code = "95";
	auto many = Billing();
	many.lines[0].allowances_charges.assign(16, off);
	many.lines[0].net_amount.clear();
	many.totals = Totals();
	many.vat_breakdown.clear();
	CHECK(Has(WriteEdiInvoice(many, Edifact(), EdifactEnvelope()), "write.value", "lines[1].allowances_charges"));
	auto sac = UsBilling();
	sac.allowances_charges.assign(26, off);
	sac.totals = Totals();
	sac.vat_breakdown.clear();
	CHECK(Has(WriteEdiInvoice(sac, X12(), X12Envelope()), "write.value", "allowances_charges"));
}

TEST_CASE("EDI: an embedded file has no place either; its bytes are named like any other value", "[write_edi]") {
	for (bool x12 : {false, true}) {
		auto v = x12 ? UsBilling() : Billing();
		Attachment pdf;
		pdf.id = "Anhang 1";
		pdf.mime = "application/pdf";
		pdf.filename = "anhang.pdf";
		pdf.content = std::string("%PDF-1.5\r\n\xB5\xB5", 11);
		v.attachments = {pdf};
		auto strict = WriteEdiInvoice(v, x12 ? X12() : Edifact(), x12 ? X12Envelope() : EdifactEnvelope());
		INFO(Problems(strict, Severity::Info));
		CHECK(Has(strict, "write.not_carried", "attachments[1].content"));
		auto lossy = WriteEdiInvoice(v, x12 ? X12(true) : Edifact(true), x12 ? X12Envelope() : EdifactEnvelope());
		CHECK(lossy.ok());
		CHECK(Has(lossy, "write.not_carried", "attachments[1].content", Severity::Warning));
	}
}

TEST_CASE("X12: elements with a minimum length refuse shorter values (N104, N401, N402, N403)", "[write_edi]") {
	auto v = UsBilling();
	v.seller.address.city = "X";       // N401 is 2 to 30 (found by the property test and stupidedi)
	v.buyer.address.postcode = "12";   // N403 is 3 to 15
	v.buyer.address.subdivision = "C"; // N402 is 2
	v.seller.ids[0].id = "7";          // N104 is 2 to 80
	auto o = WriteEdiInvoice(v, X12(), X12Envelope());
	INFO(Problems(o, Severity::Info));
	CHECK(Has(o, "write.value", "buyer.address.postcode"));
	CHECK(Has(o, "write.value", "buyer.address.subdivision"));
	CHECK(Has(o, "write.value", "seller.ids[1].id"));
	CHECK(Has(o, "write.value", "seller.address.city"));
	auto ok = UsBilling();
	ok.buyer.address.postcode = "925";
	CHECK(WriteEdiInvoice(ok, X12(), X12Envelope()).ok());
}

TEST_CASE("EDI: a sub-line is refused even with allow_lossy: readers add every line to the total", "[write_edi]") {
	for (bool x12 : {false, true}) {
		auto v = x12 ? UsBilling() : Billing();
		v.lines[1].parent_line_id = v.lines[0].id; // found by the property test (seed 6)
		v.totals = Totals();
		v.vat_breakdown.clear();
		for (auto &l : v.lines) {
			l.net_amount.clear();
		}
		auto o = WriteEdiInvoice(v, x12 ? X12(true) : Edifact(true), x12 ? X12Envelope() : EdifactEnvelope());
		INFO((x12 ? "x12 " : "edifact ") << Problems(o, Severity::Info));
		CHECK_FALSE(o.ok());
		CHECK(Has(o, "write.value", "lines[2].parent_line_id"));
		for (auto &d : o.problems) {
			CHECK(d.rule != "write.internal");
		}
	}
}

TEST_CASE("EDI: repeat limits count the segments written, not the model's entries (crew round 2, F2 F4)",
          "[write_edi]") {
	OtherParty other;
	other.role = "ZZZ";
	other.party.name = "Other";
	// X12: seller and buyer are two N1 loops, so 198 others make 200; 199 make 201
	auto x = UsBilling();
	x.other_parties.assign(198, other);
	auto at_max = WriteEdiInvoice(x, X12(), X12Envelope());
	INFO(Problems(at_max, Severity::Warning));
	CHECK(at_max.ok());
	x.other_parties.assign(199, other);
	CHECK(Has(WriteEdiInvoice(x, X12(), X12Envelope()), "write.value", "other_parties"));
	// EDIFACT: 99 NAD groups; the billing invoice has seller and buyer
	auto e = Billing();
	e.other_parties.assign(97, other);
	CHECK(WriteEdiInvoice(e, Edifact(), EdifactEnvelope()).ok());
	e.other_parties.assign(98, other);
	CHECK(Has(WriteEdiInvoice(e, Edifact(), EdifactEnvelope()), "write.value", "other_parties"));
	// header RFF: 99 groups, the preceding invoices among them
	auto r = Billing();
	r.purchase_order_reference.clear();
	r.sales_order_reference.clear();
	r.contract_reference.clear();
	r.despatch_advice_reference.clear();
	PrecedingInvoice pi;
	for (int i = 1; i <= 99; i++) {
		pi.number = "R-" + std::to_string(i);
		r.preceding_invoices.push_back(pi);
	}
	CHECK(WriteEdiInvoice(r, Edifact(), EdifactEnvelope()).ok());
	pi.number = "R-100";
	r.preceding_invoices.push_back(pi);
	CHECK(Has(WriteEdiInvoice(r, Edifact(), EdifactEnvelope()), "write.value", "preceding_invoices"));
	// line FTX: 5 in D96A, 99 in D01B
	auto l = Billing();
	l.lines[0].notes.assign(5, Note {"AAI", "Hinweis"});
	CHECK(WriteEdiInvoice(l, Edifact(), EdifactEnvelope()).ok());
	l.lines[0].notes.assign(6, Note {"AAI", "Hinweis"});
	CHECK(Has(WriteEdiInvoice(l, Edifact(), EdifactEnvelope()), "write.value", "lines[1].notes"));
	auto d01b = EdifactEnvelope();
	d01b.version = "D01B";
	auto six = WriteEdiInvoice(l, Edifact(), d01b);
	CHECK(six.ok());
	Keep("line_notes_d01b.edi", six);
}

TEST_CASE("EDI: the self-check under allow_lossy: a dropped VAT rate or category does not make a derived total "
          "disagree (crew round 2, F1)",
          "[write_edi]") {
	// A: X12 has no VAT on SAC; the allowance's rate is dropped, the line's is written
	auto a = UsBilling();
	a.lines[0].vat.rate = "19";
	a.lines[0].net_amount.clear();
	AllowanceCharge off;
	off.amount = "10.00";
	off.vat_rate = "19";
	off.reason = "Rabatt";
	a.allowances_charges = {off};
	a.totals = Totals();
	a.vat_breakdown.clear();
	auto oa = WriteEdiInvoice(a, X12(true), X12Envelope());
	INFO(Problems(oa, Severity::Info));
	CHECK(oa.ok());
	// B: two categories at rate 0; X12 drops the categories
	auto b = UsBilling();
	b.lines[0].vat.category = "Z";
	b.lines[0].vat.rate = "0";
	b.lines[1].vat.category = "E";
	b.lines[1].vat.rate = "0";
	b.totals = Totals();
	b.vat_breakdown.clear();
	auto ob = WriteEdiInvoice(b, X12(true), X12Envelope());
	INFO(Problems(ob, Severity::Info));
	CHECK(ob.ok());
}

// Hostile values in random fields of real invoices (ADR 0006, proof: boundaries and hostile input). Every outcome
// is a written interchange or a failed row with named problems; never an exception, never write.internal (the
// self-check disagreeing with the writer, which is our bug). Seed: ERPL_EDI_PROPERTY_SEED; rounds:
// ERPL_EDI_PROPERTY_ROUNDS (default 1500). Some written ones are kept for make oracle.
TEST_CASE("EDI: hostile values in random fields fail their row or are written, never write.internal", "[write_edi]") {
	const char *seed_env = std::getenv("ERPL_EDI_PROPERTY_SEED");
	const char *rounds_env = std::getenv("ERPL_EDI_PROPERTY_ROUNDS");
	std::mt19937_64 rng(seed_env ? std::strtoull(seed_env, nullptr, 10) : 20261216ull);
	const int rounds = rounds_env ? std::atoi(rounds_env) : 1500;
	const std::vector<std::string> hostile = {
	    "", "a", "0", "-1", "1.5", "12.345", "0.001", "-0", "1e5", "99999999999999999999", "123456789012345678",
	    "1234567890123456789", "+:'?", "?", "a?b", "'", "*~>^", "a*b", "€", "MÃ¼ller", "Müller", "\n", "a\tb", " a  b ",
	    "a  b", std::string(36, 'x'), std::string(71, 'y'), std::string(81, 'z'), std::string(10000, 'w'),
	    "word " + std::string(40, 'v'), "2026-12-15", "2026-02-30", "20261215", "EUR", "USD", "XXX", "DE", "ZZ",
	    "0088", "0060", "ZZZ", "C62", "H87", "HUR", "XCS", "S", "AE", "380", "381", "58", "95", "ZZZZ", "A1B2", "1 2",
	    std::string("\x01", 1), std::string("\xC3", 1), "\xEF\xBF\xBD"};
	int written = 0, failed = 0, kept = 0;
	for (int round = 0; round < rounds; round++) {
		const bool x12 = round % 2 == 1;
		auto v = x12 ? UsBilling() : Billing();
		std::vector<std::string *> fields;
		std::vector<std::string> paths;
		VisitInvoiceStrings(v, [&](const std::string &path, std::string &value) {
			fields.push_back(&value);
			paths.push_back(path);
		});
		const int changes = 1 + static_cast<int>(rng() % 3);
		std::string what;
		for (int c = 0; c < changes; c++) {
			auto f = rng() % fields.size();
			auto &h = hostile[rng() % hostile.size()];
			*fields[f] = h;
			what += paths[f] + "='" + (h.size() > 40 ? h.substr(0, 40) + "…" : h) + "' ";
		}
		const bool lossy = rng() % 2 == 0;
		INFO("round " << round << ": " << what << (lossy ? "(lossy)" : ""));
		WriteOutcome o;
		REQUIRE_NOTHROW(o = WriteEdiInvoice(v, x12 ? X12(lossy) : Edifact(lossy), x12 ? X12Envelope() : EdifactEnvelope()));
		INFO(Problems(o, Severity::Info));
		for (auto &d : o.problems) {
			CHECK(d.rule != "write.internal");
		}
		if (o.ok()) {
			written++;
			CHECK_FALSE(o.payload.empty());
			if (kept < 30 && round % 7 == 0) {
				Keep("property_" + std::to_string(round) + (x12 ? ".x12" : ".edi"), o);
				kept++;
			}
		} else {
			failed++;
			CHECK_FALSE(Problems(o, Severity::Error).empty());
		}
	}
	// both outcomes happen often enough for the test to mean something
	CHECK(written > rounds / 10);
	CHECK(failed > rounds / 10);
}
