// CompleteInvoice (ADR 0005, decisions 2-10). Every expected amount below is worked out by hand in the comment
// next to it, never taken from the code's own output.
#include "catch.hpp"
#include "edi_complete.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>

using namespace edi;

namespace {

// A plain invoice with what EN 16931 needs and nothing computed:
//   line 1: 3 × 19.99 at S 19 %                         = 59.97
//   line 2: 2.5 HUR × 80.00, allowance 10 % of 200.00   = 200.00 - 20.00 = 180.00
//   document charge 4.90 (shipping) at S 19 %
//   lines 239.97, charges 4.90, without VAT 244.87, VAT 244.87 × 0.19 = 46.5253 → 46.53,
//   with VAT 291.40, due 291.40
Invoice Plain() {
	Invoice v;
	v.number = "RE-2026-001";
	v.issue_date = "2026-12-15";
	v.due_date = "2027-01-14";
	v.currency = "EUR";
	v.seller.name = "Muster GmbH";
	v.seller.vat_id = "DE123456789";
	v.seller.address.country = "DE";
	v.buyer.name = "Kunde AG";
	v.buyer.address.country = "DE";
	InvoiceLine a;
	a.quantity = "3";
	a.unit = "H87";
	a.item.name = "Pumpe";
	a.price.net = "19.99";
	a.vat.category = "S";
	a.vat.rate = "19";
	InvoiceLine b;
	b.quantity = "2.5";
	b.unit = "HUR";
	b.item.name = "Montage";
	b.price.net = "80";
	b.vat.category = "S";
	b.vat.rate = "19.00";
	AllowanceCharge discount;
	discount.base_amount = "200";
	discount.percent = "10";
	discount.reason = "Rabatt";
	b.allowances_charges.push_back(discount);
	v.lines = {a, b};
	AllowanceCharge shipping;
	shipping.is_charge = true;
	shipping.amount = "4.9";
	shipping.reason = "Versand";
	shipping.vat_category = "S";
	shipping.vat_rate = "19";
	v.allowances_charges.push_back(shipping);
	return v;
}

// XRechnung adds the buyer reference, contacts, cities, electronic addresses and payment instructions.
Invoice ForXRechnung() {
	auto v = Plain();
	v.buyer_reference = "04011000-12345-34";
	v.seller.address.city = "Berlin";
	v.seller.address.postcode = "10115";
	v.seller.contact = {"Erika Muster", "+49 30 123", "rechnung@muster.example"};
	v.seller.electronic_address = {"EM", "rechnung@muster.example"};
	v.buyer.address.city = "Hamburg";
	v.buyer.address.postcode = "20095";
	v.buyer.electronic_address = {"EM", "eingang@kunde.example"};
	v.payment.means_code = "58";
	PaymentAccount acc;
	acc.iban = "DE02120300000000202051";
	v.payment.accounts.push_back(acc);
	return v;
}

const WriteRequest UBL = ParseWriteRequest("ubl", "", false);
const WriteRequest XR = ParseWriteRequest("xrechnung", "", false);

const Diagnostic *Find(const std::vector<Diagnostic> &ds, const std::string &rule, const std::string &at) {
	for (auto &d : ds) {
		if (d.rule == rule && d.location == at) {
			return &d;
		}
	}
	return nullptr;
}

size_t Errors(const std::vector<Diagnostic> &ds) {
	return std::count_if(ds.begin(), ds.end(), [](const Diagnostic &d) { return d.severity == Severity::Error; });
}

std::string Dump(const std::vector<Diagnostic> &ds) {
	std::string s;
	for (auto &d : ds) {
		s += std::string(ToString(d.severity)) + " " + d.rule + " @" + d.location + ": " + d.message + "\n";
	}
	return s;
}

} // namespace

TEST_CASE("complete: totals, line amounts and the VAT breakdown are computed", "[complete]") {
	auto v = Plain();
	auto ds = CompleteInvoice(v, UBL);
	INFO(Dump(ds));
	REQUIRE(Errors(ds) == 0);
	CHECK(v.type_code == "380");
	CHECK(v.specification_id == "urn:cen.eu:en16931:2017");
	REQUIRE(v.lines.size() == 2);
	CHECK(v.lines[0].id == "1");
	CHECK(v.lines[1].id == "2");
	CHECK(v.lines[0].net_amount == "59.97");
	CHECK(v.lines[1].allowances_charges[0].amount == "20.00");
	CHECK(v.lines[1].net_amount == "180.00");
	CHECK(v.lines[1].vat.rate == "19"); // 19.00 normalised
	CHECK(v.allowances_charges[0].amount == "4.90");
	REQUIRE(v.vat_breakdown.size() == 1);
	CHECK(v.vat_breakdown[0].category == "S");
	CHECK(v.vat_breakdown[0].rate == "19");
	CHECK(v.vat_breakdown[0].taxable == "244.87");
	CHECK(v.vat_breakdown[0].tax == "46.53");
	CHECK(v.totals.line_net == "239.97");
	CHECK(v.totals.charges == "4.90");
	CHECK(v.totals.allowances.empty()); // no document allowance: BT-107 stays out
	auto given = Plain(); // ... unless the input gave it: a round trip keeps the document's 0.00
	given.totals.allowances = "0.00";
	CompleteInvoice(given, UBL);
	CHECK(given.totals.allowances == "0.00");
	CHECK(v.totals.tax_exclusive == "244.87");
	CHECK(v.totals.tax == "46.53");
	CHECK(v.totals.tax_inclusive == "291.40");
	CHECK(v.totals.payable == "291.40");
}

TEST_CASE("complete: VAT is rounded half up per rate, one breakdown row per rate", "[complete]") {
	auto v = Plain();
	v.allowances_charges.clear();
	v.lines.resize(1);
	v.lines[0].quantity = "10"; // 10 × 4.15 = 41.50 at 7 %: 2.905 → 2.91
	v.lines[0].price.net = "4.15";
	v.lines[0].vat.rate = "7";
	InvoiceLine c = v.lines[0]; // 1 × 100.00 at 19 %: 19.00
	c.quantity = "1";
	c.price.net = "100";
	c.vat.rate = "19";
	v.lines.push_back(c);
	auto ds = CompleteInvoice(v, UBL);
	INFO(Dump(ds));
	REQUIRE(Errors(ds) == 0);
	REQUIRE(v.vat_breakdown.size() == 2);
	auto row = [&](const char *rate) {
		for (auto &b : v.vat_breakdown) {
			if (b.rate == rate) {
				return b;
			}
		}
		FAIL("no row at " << rate);
		return VatBreakdown();
	};
	CHECK(row("7").taxable == "41.50");
	CHECK(row("7").tax == "2.91");
	CHECK(row("19").tax == "19.00");
	CHECK(v.totals.tax == "21.91");
	CHECK(v.totals.payable == "163.41"); // 141.50 + 21.91
}

TEST_CASE("complete: given values that match are kept, wrong ones name the field and the computed value", "[complete]") {
	auto v = Plain();
	v.totals.payable = "291.40";
	v.totals.tax = "46.53";
	auto ds = CompleteInvoice(v, UBL);
	CHECK(Errors(ds) == 0);

	v = Plain();
	v.totals.payable = "290.00";
	ds = CompleteInvoice(v, UBL);
	auto *d = Find(ds, "write.total", "totals.payable");
	REQUIRE(d);
	CHECK(d->message.find("290.00") != std::string::npos);
	CHECK(d->message.find("291.40") != std::string::npos);

	v = Plain(); // a line net amount may differ by 0.02 at most (rounding in the source system)
	v.lines[0].net_amount = "59.99";
	CHECK(!Find(CompleteInvoice(v, UBL), "write.total", "lines[1].net_amount"));
	v = Plain(); // PEPPOL-EN16931-R120 is a Peppol rule: an error there, a warning elsewhere (gross price samples)
	v.lines[0].net_amount = "60.00";
	ds = CompleteInvoice(v, UBL);
	d = Find(ds, "write.total", "lines[1].net_amount");
	REQUIRE(d);
	CHECK(d->severity == Severity::Warning);
	v = Plain();
	v.lines[0].net_amount = "60.00";
	ds = CompleteInvoice(v, ParseWriteRequest("peppol", "", false));
	d = Find(ds, "write.total", "lines[1].net_amount");
	REQUIRE(d);
	CHECK(d->severity == Severity::Error);

	v = Plain(); // base without percent: PEPPOL-EN16931-R041/R042, not EN 16931 (KoSIT accepts EN16931_Rabatte.cii.xml)
	v.allowances_charges[0].base_amount = "100";
	CHECK(!Find(CompleteInvoice(v, UBL), "write.missing", "allowances_charges[1].percent"));
	v = Plain();
	v.allowances_charges[0].base_amount = "100";
	CHECK(Find(CompleteInvoice(v, ParseWriteRequest("peppol", "", false)), "write.missing", "allowances_charges[1].percent"));
	v = ForXRechnung(); // XRechnung's Schematron has R041 as fatal too
	v.allowances_charges[0].base_amount = "100";
	CHECK(Find(CompleteInvoice(v, XR), "write.missing", "allowances_charges[1].percent"));

	v = Plain(); // a VAT total may differ by less than one unit (BR-CO-17 allows it)
	v.vat_breakdown.push_back({"S", "19", "", "47.52", "", ""});
	CHECK(!Find(CompleteInvoice(v, UBL), "write.total", "vat_breakdown[1].tax"));
	v = Plain();
	v.vat_breakdown.push_back({"S", "19", "", "47.53", "", ""});
	CHECK(Find(CompleteInvoice(v, UBL), "write.total", "vat_breakdown[1].tax"));

	v = Plain(); // a breakdown row for a rate no line has
	v.vat_breakdown.push_back({"S", "7", "", "", "", ""});
	CHECK(Find(CompleteInvoice(v, UBL), "write.total", "vat_breakdown[1]"));
}

TEST_CASE("complete: numbers and dates in the wrong form", "[complete]") {
	auto v = Plain();
	v.lines[0].price.net = "19,99";
	auto ds = CompleteInvoice(v, UBL);
	REQUIRE(Find(ds, "write.value", "lines[1].price.net"));

	v = Plain();
	v.allowances_charges[0].amount = "4.905";
	ds = CompleteInvoice(v, UBL);
	auto *d = Find(ds, "write.value", "allowances_charges[1].amount");
	REQUIRE(d);
	CHECK(d->message.find("round(x, 2)") != std::string::npos);

	v = Plain();
	v.lines[0].vat.rate = "0.19";
	ds = CompleteInvoice(v, UBL);
	d = Find(ds, "write.value", "lines[1].vat.rate");
	REQUIRE(d);
	CHECK(d->message.find("write 19") != std::string::npos);

	v = Plain();
	v.issue_date = "2026-02-29"; // 2026 is no leap year
	CHECK(Find(CompleteInvoice(v, UBL), "write.value", "issue_date"));
	v = Plain();
	v.issue_date = "15.12.2026";
	CHECK(Find(CompleteInvoice(v, UBL), "write.value", "issue_date"));
	v = Plain();
	v.issue_date = "2024-02-29 00:00:00"; // a DATE cast through TIMESTAMP
	ds = CompleteInvoice(v, UBL);
	CHECK(Errors(ds) == 0);
	CHECK(v.issue_date == "2024-02-29");

	v = Plain();
	v.issue_date = "2026-12-15 13:45:00";
	d = Find(ds = CompleteInvoice(v, UBL), "write.value", "issue_date");
	REQUIRE(d);
	CHECK(d->message.find("::DATE") != std::string::npos);
	CHECK(d->message.find("BT-2") != std::string::npos);

	v = Plain();
	v.lines[0].item.name = "Pumpe\x01";
	ds = CompleteInvoice(v, UBL);
	d = Find(ds, "write.value", "lines[1].item.name");
	REQUIRE(d);
	CHECK(d->message.find("U+0001") != std::string::npos);
}

TEST_CASE("complete: missing and absent data", "[complete]") {
	auto v = Plain();
	v.lines.push_back(InvoiceLine()); // the phantom line of a LEFT JOIN with no match
	v.notes.push_back(Note());
	v.seller.name = "   ";
	auto ds = CompleteInvoice(v, UBL);
	CHECK(v.lines.size() == 2);
	CHECK(v.notes.empty());
	CHECK(Find(ds, "write.missing", "seller.name"));

	v = Plain();
	v.lines.clear();
	ds = CompleteInvoice(v, UBL);
	auto *d = Find(ds, "write.missing", "lines");
	REQUIRE(d);
	CHECK(d->message.find("FILTER") != std::string::npos);

	v = Plain();
	v.lines[1].unit = "Std";
	ds = CompleteInvoice(v, UBL);
	d = Find(ds, "write.code", "lines[2].unit");
	REQUIRE(d);
	CHECK(d->message.find("HUR") != std::string::npos);

	v = Plain();
	v.lines[0].id = "10"; // some ids but not all
	CHECK(Find(CompleteInvoice(v, UBL), "write.missing", "lines[2].id"));

	v = Plain();
	v.due_date.clear(); // BR-CO-25: something due should have a due date or terms; the Schematron does not test it
	ds = CompleteInvoice(v, UBL);
	d = Find(ds, "write.missing", "due_date");
	REQUIRE(d);
	CHECK(d->severity == Severity::Warning);
	v.payment.terms = "30 Tage netto";
	v.due_date.clear();
	CHECK(!Find(CompleteInvoice(v, UBL), "write.missing", "due_date"));
}

TEST_CASE("complete: XRechnung requirements name field, BT and rule", "[complete]") {
	auto v = ForXRechnung();
	auto ds = CompleteInvoice(v, XR);
	INFO(Dump(ds));
	CHECK(Errors(ds) == 0);
	CHECK(v.specification_id == "urn:cen.eu:en16931:2017#compliant#urn:xeinkauf.de:kosit:xrechnung_3.0");
	CHECK(v.business_process == "urn:fdc:peppol.eu:2017:poacc:billing:01:1.0");

	v = Plain(); // the plain invoice lacks all of these
	ds = CompleteInvoice(v, XR);
	for (auto at : {"buyer_reference", "seller.address.city", "seller.contact.name", "seller.contact.phone",
	                "seller.contact.email", "buyer.address.postcode", "seller.electronic_address", "buyer.electronic_address",
	                "payment.means_code"}) {
		INFO(at);
		CHECK(Find(ds, "write.missing", at));
	}
	auto *d = Find(ds, "write.missing", "buyer_reference");
	REQUIRE(d);
	CHECK(d->message.find("BR-DE-15") != std::string::npos);
	CHECK(d->message.find("Leitweg") != std::string::npos);
	d = Find(ds, "write.missing", "seller.electronic_address");
	REQUIRE(d);
	CHECK(d->message.find("'EM'") != std::string::npos);
	// the plain format does not ask for them
	v = Plain();
	CHECK(!Find(CompleteInvoice(v, UBL), "write.missing", "buyer_reference"));

	v = ForXRechnung(); // a credit transfer needs an account; a card number does not fit next to it
	v.payment.accounts.clear();
	v.payment.card_number = "1234";
	ds = CompleteInvoice(v, XR);
	CHECK(Find(ds, "write.missing", "payment.accounts"));
	CHECK(Find(ds, "write.value", "payment"));

	v = ForXRechnung();
	v.type_code = "393"; // a factored invoice: valid UNTDID 1001, not allowed by XRechnung
	CHECK(Find(CompleteInvoice(v, XR), "write.code", "type_code"));
}

TEST_CASE("complete: Peppol electronic addresses come from Peppol's own list", "[complete]") {
	auto v = ForXRechnung(); // EM is a CEF EAS code, but not one of PEPPOL-EN16931-CL008
	auto ds = CompleteInvoice(v, ParseWriteRequest("peppol", "", false));
	auto *d = Find(ds, "write.code", "seller.electronic_address.scheme");
	REQUIRE(d);
	CHECK(d->message.find("0088") != std::string::npos);
	v = Plain();
	ds = CompleteInvoice(v, ParseWriteRequest("peppol", "", false));
	d = Find(ds, "write.missing", "buyer.electronic_address");
	REQUIRE(d);
	CHECK(d->message.find("'EM'") == std::string::npos);
}

TEST_CASE("complete: VAT categories", "[complete]") {
	auto v = Plain();
	v.allowances_charges.clear();
	v.lines[0].vat = {"E", ""};
	v.lines[1].vat = {"E", ""};
	auto ds = CompleteInvoice(v, UBL);
	REQUIRE(v.vat_breakdown.size() == 1);
	CHECK(v.vat_breakdown[0].rate == "0");
	CHECK(v.vat_breakdown[0].tax == "0.00");
	CHECK(Find(ds, "write.missing", "vat_breakdown[1].exemption_reason"));
	v = Plain();
	v.allowances_charges.clear();
	v.lines[0].vat = {"E", ""};
	v.lines[1].vat = {"E", ""};
	v.vat_breakdown.push_back({"E", "", "", "", "Kleinunternehmer gemäß § 19 UStG", ""});
	ds = CompleteInvoice(v, UBL);
	INFO(Dump(ds));
	CHECK(Errors(ds) == 0);
	CHECK(v.vat_breakdown[0].taxable == "239.97");
	CHECK(v.totals.payable == "239.97");

	v = Plain(); // reverse charge: VATEX default, buyer VAT number required, rate 0
	v.allowances_charges.clear();
	v.lines[0].vat = {"AE", ""};
	v.lines[1].vat = {"AE", "19"};
	ds = CompleteInvoice(v, UBL);
	CHECK(Find(ds, "write.value", "lines[2].vat.rate"));
	v.lines[1].vat = {"AE", ""};
	v.buyer.vat_id = "ATU12345678";
	ds = CompleteInvoice(v, UBL);
	INFO(Dump(ds));
	CHECK(Errors(ds) == 0);
	CHECK(v.vat_breakdown[0].exemption_code == "VATEX-EU-AE");
	CHECK(v.totals.tax == "0.00");

	v = Plain();
	v.lines[0].vat.category = "X";
	CHECK(Find(CompleteInvoice(v, UBL), "write.code", "lines[1].vat.category"));
}

TEST_CASE("complete: type code and sign", "[complete]") {
	auto v = Plain();
	v.lines[0].quantity = "-3";
	v.lines[1].quantity = "-2.5"; // line 2: -200.00 - 20.00 = -220.00 ... the allowance is still an allowance
	v.allowances_charges.clear();
	auto ds = CompleteInvoice(v, UBL);
	auto *d = Find(ds, "write.missing", "type_code");
	REQUIRE(d);
	CHECK(d->message.find("381") != std::string::npos);

	v = Plain();
	v.type_code = "381";
	ds = CompleteInvoice(v, UBL);
	CHECK(Errors(ds) == 0);
}

TEST_CASE("complete: sub-lines form a tree, totals count top-level lines", "[complete]") {
	auto v = Plain();
	v.allowances_charges.clear();
	v.lines[0].id = "1";
	v.lines[1].id = "1.1";
	v.lines[1].parent_line_id = "1";
	auto ds = CompleteInvoice(v, UBL);
	INFO(Dump(ds));
	CHECK(Errors(ds) == 0);
	CHECK(v.totals.line_net == "59.97");

	v.lines[0].parent_line_id = "1.1";
	CHECK(Find(CompleteInvoice(v, UBL), "write.value", "lines[1].parent_line_id"));
	v = Plain();
	v.lines[0].id = "1";
	v.lines[1].id = "2";
	v.lines[1].parent_line_id = "9";
	CHECK(Find(CompleteInvoice(v, UBL), "write.value", "lines[2].parent_line_id"));
	v = Plain();
	v.lines[0].id = "1";
	v.lines[1].id = "1"; // ids need not be unique (BR-21 asks for one; the extension samples repeat them)
	ds = CompleteInvoice(v, UBL);
	INFO(Dump(ds));
	CHECK(Errors(ds) == 0);

	// a group sub-line has only its amount (XRechnung extension, 04.03a): no quantity, unit or price needed
	v = Plain();
	v.allowances_charges.clear();
	v.lines[0].id = "1";
	v.lines[1].id = "1.1";
	v.lines[1].parent_line_id = "1";
	v.lines[1].quantity.clear();
	v.lines[1].unit.clear();
	v.lines[1].price.net.clear();
	v.lines[1].allowances_charges.clear();
	v.lines[1].net_amount = "180.00";
	ds = CompleteInvoice(v, UBL);
	INFO(Dump(ds));
	CHECK(Errors(ds) == 0);
	v.lines[1].net_amount.clear();
	CHECK(Find(CompleteInvoice(v, UBL), "write.missing", "lines[2].net_amount"));
}

TEST_CASE("complete: VAT category O with rate 0 from a reader means no rate", "[complete]") {
	auto v = Plain(); // KoSIT 01.04a: the reader gives 0 where the document has no rate
	v.allowances_charges.clear();
	v.lines[0].vat = {"O", "0"};
	v.lines[1].vat = {"O", ""};
	v.vat_breakdown.push_back({"O", "0", "", "", "Nicht steuerbar", ""});
	auto ds = CompleteInvoice(v, UBL);
	INFO(Dump(ds));
	CHECK(Errors(ds) == 0);
	REQUIRE(v.vat_breakdown.size() == 1);
	CHECK(v.vat_breakdown[0].rate == "0"); // the breakdown states 0 (BR-DE-14), the lines none (BR-O-05)
	CHECK(v.lines[0].vat.rate.empty());
	CHECK(v.vat_breakdown[0].taxable == "239.97");
	v.lines[0].vat = {"O", "19"};
	CHECK(Find(CompleteInvoice(v, UBL), "write.value", "lines[1].vat.rate"));
}

TEST_CASE("complete: XRechnung accepts its DiGA identifier schemes", "[complete]") {
	auto v = ForXRechnung(); // KoSIT 04.05a: XR01 to XR03 next to the ICD list
	v.seller.ids.push_back({"XR03", "987654321"});
	v.lines[0].item.standard_id = {"XR01", "12345678"};
	CHECK(Errors(CompleteInvoice(v, XR)) == 0);
	v = ForXRechnung();
	v.seller.ids.push_back({"XR03", "987654321"});
	CHECK(Find(CompleteInvoice(v, UBL), "write.code", "seller.ids[1].scheme"));
}

TEST_CASE("complete: an unmasked card number is refused and not echoed", "[complete]") {
	auto v = ForXRechnung();
	v.payment.means_code = "48";
	v.payment.accounts.clear();
	v.payment.card_number = "4111 1111 1111 1111";
	auto ds = CompleteInvoice(v, XR);
	auto *d = Find(ds, "write.value", "payment.card.masked_number");
	REQUIRE(d);
	CHECK(d->message.find("4111") == std::string::npos);
	v.payment.card_number = "411111******1111";
	ds = CompleteInvoice(v, XR);
	INFO(Dump(ds));
	CHECK(Errors(ds) == 0);
}

TEST_CASE("complete: the specification id is set by the format", "[complete]") {
	auto v = ForXRechnung();
	v.specification_id = "urn:cen.eu:en16931:2017#conformant#urn:factur-x.eu:1p0:extended";
	auto ds = CompleteInvoice(v, XR);
	auto *d = Find(ds, "write.not_carried", "specification_id");
	REQUIRE(d);
	CHECK(d->severity == Severity::Error);
	v = ForXRechnung();
	v.specification_id = "urn:cen.eu:en16931:2017#conformant#urn:factur-x.eu:1p0:extended";
	auto lossy = ParseWriteRequest("xrechnung", "cii", true);
	ds = CompleteInvoice(v, lossy);
	d = Find(ds, "write.not_carried", "specification_id");
	REQUIRE(d);
	CHECK(d->severity == Severity::Warning);
	CHECK(Errors(ds) == 0);

	v = ForXRechnung(); // the XRechnung extension stays
	v.specification_id = "urn:cen.eu:en16931:2017#compliant#urn:xeinkauf.de:kosit:xrechnung_3.0#conformant#"
	                     "urn:xeinkauf.de:kosit:extension:xrechnung_3.0";
	ds = CompleteInvoice(v, XR);
	CHECK(Errors(ds) == 0);
	CHECK(UsesExtension(v, XR));

	v = Plain(); // an XRechnung id replaced by plain EN 16931 is not an extension: nothing is lost
	v.specification_id = "urn:cen.eu:en16931:2017#compliant#urn:xeinkauf.de:kosit:xrechnung_3.0";
	ds = CompleteInvoice(v, UBL);
	CHECK(!Find(ds, "write.not_carried", "specification_id"));
}

TEST_CASE("complete: format and syntax arguments", "[complete]") {
	CHECK(ParseWriteRequest("xrechnung", "", false).syntax == WriteSyntax::Ubl);
	CHECK(ParseWriteRequest("xrechnung", "cii", false).syntax == WriteSyntax::Cii);
	CHECK(ParseWriteRequest("cii", "", false).syntax == WriteSyntax::Cii);
	auto usage = [](const char *f, const char *s) {
		try {
			ParseWriteRequest(f, s, false);
		} catch (const EdiError &e) {
			return e.diag.rule + ": " + e.diag.message;
		}
		return std::string("no error");
	};
	CHECK(usage("facturx", "").find("xrechnung, peppol, ubl, cii, zugferd, edifact, x12 and ksef") != std::string::npos);
	CHECK(usage("zugferd", "") == "no error");
	CHECK(usage("peppol", "cii").find("write.usage") == 0);
	CHECK(usage("xrechnung", "json").find("ubl or cii") != std::string::npos);
}

TEST_CASE("write: a complete invoice becomes schema-valid XML in every format", "[complete][write]") {
	struct Case {
		const char *format, *syntax;
	} cases[] = {{"xrechnung", "ubl"}, {"xrechnung", "cii"}, {"peppol", ""}, {"ubl", ""}, {"cii", ""}};
	for (auto &c : cases) {
		INFO(c.format << " " << c.syntax);
		auto v = ForXRechnung();
		if (std::string(c.format) == "peppol") { // Peppol has no email scheme: GLNs (0088)
			v.seller.electronic_address = {"0088", "4000001000005"};
			v.buyer.electronic_address = {"0088", "4000001000012"};
		}
		auto r = WriteInvoice(v, ParseWriteRequest(c.format, c.syntax, false));
		INFO(Dump(r.problems));
		CHECK(r.ok());
		CHECK(r.payload.find("<?xml") == 0);
		// optional: EDI_WRITE_OUT=dir writes the files, for the official validators (make oracle)
		if (auto *dir = std::getenv("EDI_WRITE_OUT")) {
			std::ofstream(std::string(dir) + "/complete-" + c.format + (*c.syntax ? std::string("-") + c.syntax : "") +
			              ".xml", std::ios::binary)
			    << r.payload;
		}
	}
	auto credit = ForXRechnung();
	credit.type_code = "381";
	auto r = WriteInvoice(credit, XR);
	INFO(Dump(r.problems));
	CHECK(r.ok());
	CHECK(r.payload.find("<CreditNote") != std::string::npos);
}

TEST_CASE("complete: XRechnung Skonto terms and attachment URLs", "[complete]") {
	// BR-DE-18, pattern from XRechnung-CII-validation.xsl (XR-SKONTO-REGEX)
	auto v = ForXRechnung();
	v.payment.terms = "Zahlbar in 30 Tagen\n#SKONTO#TAGE=14#PROZENT=2.00#";
	auto ds = CompleteInvoice(v, XR);
	INFO(Dump(ds));
	CHECK(Errors(ds) == 0);
	CHECK(v.payment.terms == "Zahlbar in 30 Tagen\n#SKONTO#TAGE=14#PROZENT=2.00#\n"); // the line break the rule needs
	for (auto ok : {"#SKONTO#TAGE=7#PROZENT=3.00#BASISBETRAG=-12.50#", "  #SKONTO#TAGE=7#PROZENT=3.00#  "}) {
		v = ForXRechnung();
		v.payment.terms = ok;
		INFO(ok);
		CHECK(!Find(CompleteInvoice(v, XR), "write.value", "payment.terms"));
	}
	for (auto bad : {"#SKONTO#TAGE=14#PROZENT=2#", "#Skonto 2% 14 Tage", "#SKONTO#TAGE=14#PROZENT=2.00",
	                 "#SKONTO#TAGE=14#PROZENT=2.00#BASISBETRAG=10#"}) {
		v = ForXRechnung();
		v.payment.terms = bad;
		INFO(bad);
		CHECK(Find(CompleteInvoice(v, XR), "write.value", "payment.terms"));
	}
	v = Plain(); // other formats leave the terms alone
	v.payment.terms = "#SKONTO#TAGE=14#PROZENT=2.00#";
	CompleteInvoice(v, UBL);
	CHECK(v.payment.terms == "#SKONTO#TAGE=14#PROZENT=2.00#");

	// BR-TMP-2
	v = ForXRechnung();
	v.attachments.push_back({"A1", "Leistungsnachweis", "", "", "www.example.com/a.pdf", ""});
	CHECK(Find(CompleteInvoice(v, XR), "write.value", "attachments[1].uri"));
	v = ForXRechnung();
	v.attachments.push_back({"A1", "Leistungsnachweis", "", "", "https://www.example.com/a.pdf", ""});
	CHECK(!Find(CompleteInvoice(v, XR), "write.value", "attachments[1].uri"));
}

TEST_CASE("complete: plain formats write EN 16931, not the CIUS of the row", "[complete]") {
	auto v = ForXRechnung(); // a row read from an XRechnung file, written as plain UBL: no XRechnung rules were checked
	v.specification_id = "urn:cen.eu:en16931:2017#compliant#urn:xeinkauf.de:kosit:xrechnung_3.0";
	auto ds = CompleteInvoice(v, UBL);
	CHECK(Errors(ds) == 0);
	CHECK(v.specification_id == "urn:cen.eu:en16931:2017");
	v = ForXRechnung(); // Factur-X EXTENDED stays EXTENDED in CII, which holds it
	v.specification_id = "urn:cen.eu:en16931:2017#conformant#urn:factur-x.eu:1p0:extended";
	auto cii = ParseWriteRequest("cii", "", false);
	ds = CompleteInvoice(v, cii);
	CHECK(Errors(ds) == 0);
	CHECK(UsesExtension(v, cii));
	v = ForXRechnung(); // ... and is not carried by plain UBL
	v.specification_id = "urn:cen.eu:en16931:2017#conformant#urn:factur-x.eu:1p0:extended";
	CHECK(Find(CompleteInvoice(v, UBL), "write.not_carried", "specification_id"));
	// the XRechnung extension has no sub-lines in CII (BR-CO-10 sums every line item)
	v = ForXRechnung();
	v.specification_id = "urn:cen.eu:en16931:2017#compliant#urn:xeinkauf.de:kosit:xrechnung_3.0#conformant#"
	                     "urn:xeinkauf.de:kosit:extension:xrechnung_3.0";
	CHECK(!UsesExtension(v, ParseWriteRequest("xrechnung", "cii", false)));
	CHECK(UsesExtension(v, XR));
}

TEST_CASE("complete: Peppol rules from the pinned Peppol BIS 3.0.21 Schematron", "[complete]") {
	const auto PEPPOL = ParseWriteRequest("peppol", "", false);
	auto peppol = [] {
		auto v = ForXRechnung();
		v.seller.electronic_address = {"0088", "4000001000005"}; // check digits by hand: sums 5 and 8
		v.buyer.electronic_address = {"0088", "4000001000012"};
		return v;
	};
	auto v = peppol();
	auto ds = CompleteInvoice(v, PEPPOL);
	INFO(Dump(ds));
	CHECK(Errors(ds) == 0);
	CHECK(v.business_process == "urn:fdc:peppol.eu:2017:poacc:billing:01:1.0");

	// PEPPOL-COMMON-R040: the GS1 check digit of scheme 0088
	v = peppol();
	v.buyer.electronic_address.id = "4000001000013";
	CHECK(Find(CompleteInvoice(v, PEPPOL), "write.value", "buyer.electronic_address.id"));
	v = peppol();
	v.seller.ids.push_back({"0088", "4000001000006"});
	CHECK(Find(CompleteInvoice(v, PEPPOL), "write.value", "seller.ids[1].id"));
	v = peppol();
	v.seller.ids.push_back({"0088", "4000001000006"}); // not a Peppol rule elsewhere
	CHECK(!Find(CompleteInvoice(v, UBL), "write.value", "seller.ids[1].id"));

	// PEPPOL-EN16931-R007: a process from another format is replaced, with a warning
	v = peppol();
	v.business_process = "S1";
	ds = CompleteInvoice(v, PEPPOL);
	auto d = Find(ds, "write.value", "business_process");
	REQUIRE(d);
	CHECK(d->severity == Severity::Warning);
	CHECK(v.business_process == "urn:fdc:peppol.eu:2017:poacc:billing:01:1.0");

	// German seller and buyer: DE-R-015 (buyer reference), DE-R-002 (seller contact), DE-R-001 (payment means)
	v = peppol();
	v.buyer_reference.clear();
	v.purchase_order_reference = "PO-1"; // enough for R003, not for DE-R-015
	CHECK(Find(CompleteInvoice(v, PEPPOL), "write.missing", "buyer_reference"));
	v = peppol();
	v.seller.contact = {};
	CHECK(Find(CompleteInvoice(v, PEPPOL), "write.missing", "seller.contact"));
	v = peppol();
	v.payment = {};
	CHECK(Find(CompleteInvoice(v, PEPPOL), "write.missing", "payment.means_code"));
	v = peppol(); // DE-R-018: the Skonto line as in XRechnung
	v.payment.terms = "#SKONTO#TAGE=14#PROZENT=2#";
	CHECK(Find(CompleteInvoice(v, PEPPOL), "write.value", "payment.terms"));
	v.notes = {{"", "Erste"}, {"", "Zweite"}}; // R002 allows several notes between German parties
	v.payment.terms.clear();
	CHECK(!Find(CompleteInvoice(v, PEPPOL), "write.value", "notes"));

	// a seller in Austria: none of the German rules, but R003 and R002
	v = peppol();
	v.seller.address.country = "AT";
	v.seller.contact = {};
	v.payment = {};
	v.payment.terms = "#Skonto";
	ds = CompleteInvoice(v, PEPPOL);
	INFO(Dump(ds));
	CHECK(Errors(ds) == 0);
	v = peppol();
	v.seller.address.country = "AT";
	v.buyer_reference.clear();
	CHECK(Find(CompleteInvoice(v, PEPPOL), "write.missing", "buyer_reference")); // R003
	v.purchase_order_reference = "PO-1";
	CHECK(!Find(CompleteInvoice(v, PEPPOL), "write.missing", "buyer_reference"));
	v.notes = {{"", "Erste"}, {"", "Zweite"}};
	CHECK(Find(CompleteInvoice(v, PEPPOL), "write.value", "notes"));

	// PEPPOL-EN16931-R008: an attachment without content
	v = peppol();
	v.attachments.push_back({"A1", "Aufmass", "application/pdf", "aufmass.pdf", "", ""});
	CHECK(Find(CompleteInvoice(v, PEPPOL), "write.missing", "attachments[1].content"));
	v = peppol();
	v.attachments.push_back({"A1", "Aufmass", "application/pdf", "aufmass.pdf", "", ""});
	ds = CompleteInvoice(v, XR);
	d = Find(ds, "write.missing", "attachments[1].content");
	REQUIRE(d);
	CHECK(d->severity == Severity::Warning);
}

// Found by the hands-on crew (2026-12-15): inputs check_invoice let through and the official validators reject.
TEST_CASE("complete: VAT identifiers have a country prefix (BR-CO-09)", "[complete]") {
	auto v = ForXRechnung();
	v.seller.vat_id = "garbage";
	CHECK(Find(CompleteInvoice(v, XR), "write.value", "seller.vat_id"));
	v = ForXRechnung();
	v.seller.vat_id = "de123456789"; // the Schematron compares the prefix as written
	CHECK(Find(CompleteInvoice(v, XR), "write.value", "seller.vat_id"));
	v = ForXRechnung();
	v.buyer.vat_id = "EL123456789"; // Greece: EL, not GR
	v.tax_representative.name = "Vertreter";
	v.tax_representative.vat_id = "ATU12345678";
	v.tax_representative.address.country = "AT";
	auto ds = CompleteInvoice(v, XR);
	INFO(Dump(ds));
	CHECK(!Find(ds, "write.value", "buyer.vat_id"));
	CHECK(!Find(ds, "write.value", "tax_representative.vat_id"));
	v.tax_representative.vat_id = "123";
	CHECK(Find(CompleteInvoice(v, XR), "write.value", "tax_representative.vat_id"));
}

TEST_CASE("complete: an item attribute has a name and a value (BR-54)", "[complete]") {
	auto v = ForXRechnung();
	v.lines[0].item.attributes.push_back({"Farbe", ""});
	CHECK(Find(CompleteInvoice(v, XR), "write.missing", "lines[1].item.attributes[1].value"));
	v = ForXRechnung();
	v.lines[0].item.attributes.push_back({"", "rot"});
	CHECK(Find(CompleteInvoice(v, XR), "write.missing", "lines[1].item.attributes[1].name"));
	v = ForXRechnung();
	v.lines[0].item.attributes.push_back({"Farbe", "rot"});
	CHECK(Errors(CompleteInvoice(v, XR)) == 0);
}

TEST_CASE("complete: VAT rates of allowances and charges", "[complete]") {
	// a document allowance in S without a rate would make a breakdown row without a rate and VAT 0
	auto v = Plain();
	v.allowances_charges[0].vat_rate.clear();
	CHECK(Find(CompleteInvoice(v, UBL), "write.missing", "allowances_charges[1].vat_rate"));
	// a line allowance: its category is the line's, from the code list
	v = Plain();
	v.lines[1].allowances_charges[0].vat_category = "XX";
	CHECK(Find(CompleteInvoice(v, UBL), "write.code", "lines[2].allowances_charges[1].vat_category"));
	v = Plain();
	v.lines[1].allowances_charges[0].vat_category = "AE";
	CHECK(Find(CompleteInvoice(v, UBL), "write.value", "lines[2].allowances_charges[1].vat_category"));
	v = Plain();
	v.lines[1].allowances_charges[0].vat_category = "S";
	v.lines[1].allowances_charges[0].vat_rate = "7";
	CHECK(Find(CompleteInvoice(v, UBL), "write.value", "lines[2].allowances_charges[1].vat_rate"));
	v = Plain();
	v.lines[1].allowances_charges[0].vat_category = "S";
	v.lines[1].allowances_charges[0].vat_rate = "19.00";
	CHECK(Errors(CompleteInvoice(v, UBL)) == 0);
}

TEST_CASE("complete: number noise, unreadable text and long numbers", "[complete]") {
	auto v = Plain(); // a DOUBLE 0.1 + 0.2 as a price
	v.lines[0].price.net = "0.30000000000000004";
	auto ds = CompleteInvoice(v, UBL);
	auto d = Find(ds, "write.value", "lines[1].price.net");
	REQUIRE(d);
	CHECK(d->message.find("DECIMAL") != std::string::npos);
	CHECK(d->message.find("BT-146") != std::string::npos);
	v = Plain();
	v.lines[0].quantity = "2.9999999999999996";
	CHECK(Find(CompleteInvoice(v, UBL), "write.value", "lines[1].quantity"));
	v = Plain(); // six places are a real price
	v.lines[0].price.net = "19.990000";
	CHECK(Errors(CompleteInvoice(v, UBL)) == 0);
	v = Plain(); // so are ten: KoSIT's 03.05a sample charges 0.0612323740 per unit
	v.lines[0].price.net = "0.0612323740";
	CHECK(!Find(CompleteInvoice(v, UBL), "write.value", "lines[1].price.net"));
	v = Plain(); // a DECIMAL(38, 20) column: trailing zeros are not noise
	v.lines[0].price.net = "19.99000000000000000000";
	CHECK(!Find(CompleteInvoice(v, UBL), "write.value", "lines[1].price.net"));
	v = Plain(); // 1.1 + 2.2
	v.lines[0].quantity = "3.3000000000000003";
	CHECK(Find(CompleteInvoice(v, UBL), "write.value", "lines[1].quantity"));

	v = Plain(); // scientific notation is how a DOUBLE prints
	v.lines[0].price.net = "1e-07";
	d = Find(ds = CompleteInvoice(v, UBL), "write.value", "lines[1].price.net");
	REQUIRE(d);
	CHECK(d->message.find("DECIMAL") != std::string::npos);

	v = Plain(); // the message names the business term, not the path again
	v.lines[0].vat.rate = "0.19";
	d = Find(ds = CompleteInvoice(v, UBL), "write.value", "lines[1].vat.rate");
	REQUIRE(d);
	CHECK(d->message.find("BT-152") != std::string::npos);
	CHECK(d->message.find("lines[1]") == std::string::npos);

	v = Plain(); // a million digits are refused before they are computed with
	v.lines[0].quantity = std::string(1000000, '9');
	d = Find(ds = CompleteInvoice(v, UBL), "write.value", "lines[1].quantity");
	REQUIRE(d);

	// XML 1.0 characters: U+FFFF, a lone surrogate, invalid UTF-8 are errors; other Unicode is fine
	for (auto bad : {std::string("R\xEF\xBF\xBF"), std::string("R\xED\xA0\x80"), std::string("R\xFF"), std::string("R\xC3"),
	                 std::string("R\xC0\xAF")}) {
		v = Plain();
		v.number = bad;
		ds = CompleteInvoice(v, UBL);
		INFO(Dump(ds));
		CHECK(Find(ds, "write.value", "number"));
	}
	v = Plain();
	v.number = "Müller-€-\xF0\x9F\x98\x80";
	CHECK(!Find(CompleteInvoice(v, UBL), "write.value", "number"));
}

TEST_CASE("complete: a sub-line comes after its parent", "[complete]") {
	auto v = Plain();
	v.allowances_charges.clear();
	v.lines[0].id = "1.1";
	v.lines[0].parent_line_id = "1";
	v.lines[1].id = "1";
	CHECK(Find(CompleteInvoice(v, UBL), "write.value", "lines[1].parent_line_id"));
}

TEST_CASE("complete: XRechnung contact phone and email (BR-DE-27, BR-DE-28, warnings)", "[complete]") {
	auto v = ForXRechnung();
	v.seller.contact.phone = "abc";
	v.seller.contact.email = "not-an-email";
	auto ds = CompleteInvoice(v, XR);
	auto p = Find(ds, "write.value", "seller.contact.phone");
	auto e = Find(ds, "write.value", "seller.contact.email");
	REQUIRE(p);
	REQUIRE(e);
	CHECK(p->severity == Severity::Warning);
	CHECK(e->severity == Severity::Warning);
	v = ForXRechnung(); // three digits anywhere; local@domain.tld
	v.seller.contact.phone = "+49 (0) 30";
	v.seller.contact.email = "a.b@x.example.org";
	ds = CompleteInvoice(v, XR);
	CHECK(!Find(ds, "write.value", "seller.contact.phone"));
	CHECK(!Find(ds, "write.value", "seller.contact.email"));
}

// ---- W2: zugferd is CII for a ZUGFeRD / Factur-X profile (ADR 0007 decision 1) --------------------------------------

TEST_CASE("zugferd: the profile picks the CII flavour", "[complete][zugferd]") {
	auto en = ParseWriteRequest("zugferd", "", false);
	CHECK(en.syntax == WriteSyntax::Cii);
	CHECK(en.format == WriteFormat::Cii);
	CHECK(en.zugferd);
	CHECK(en.profile == ZugferdProfile::En16931);
	CHECK(RequestName(en) == "zugferd");
	auto xr = ParseWriteRequest("zugferd", "", false, "xrechnung");
	CHECK(xr.format == WriteFormat::XRechnung);
	CHECK(xr.syntax == WriteSyntax::Cii);
	CHECK(ParseWriteRequest("zugferd", "cii", false, "EXTENDED").profile == ZugferdProfile::Extended);
	CHECK(ProfileName(ZugferdProfile::Extended) == std::string("extended"));
	auto usage = [](auto f) {
		try {
			f();
		} catch (EdiError &e) {
			return e.diag.rule + ": " + e.diag.message;
		}
		return std::string("no error");
	};
	CHECK(usage([] { ParseWriteRequest("zugferd", "ubl", false); }).find("write.usage") == 0);
	auto bad = usage([] { ParseWriteRequest("zugferd", "", false, "basic"); });
	CHECK(bad.find("en16931, xrechnung, extended") != std::string::npos);
	CHECK(usage([] { ParseWriteRequest("cii", "", false, "extended"); }).find("profile") != std::string::npos);
}

TEST_CASE("XML writers: the envelope is provenance, like profile: not checked, not reported, kept", "[complete]") {
	// an IDoc's control record (SNDPRN, DOCNUM, CREDAT) as invoic02_to_invoice fills it
	auto v = Plain();
	v.envelope.sender = {"LS", "S4DCLNT100"};
	v.envelope.receiver = {"KU", "0000200100"};
	v.envelope.control_reference = "0000000000421337";
	v.envelope.prepared_at = "2026-12-15 10:15:00";
	v.envelope.test = true;
	for (auto *format : {"ubl", "cii", "zugferd", "peppol"}) {
		INFO(format);
		auto o = WriteInvoice(v, ParseWriteRequest(format, "", false));
		INFO(Dump(o.problems));
		for (auto &d : o.problems) {
			CHECK(d.location.rfind("envelope", 0) != 0);
		}
		CHECK(o.dropped.empty());
		CHECK(o.payload.find("S4DCLNT100") == std::string::npos);
		CHECK(o.payload.find("0000000000421337") == std::string::npos);
	}
	// even a value no XML can hold: it is not written, so it is not checked
	v.envelope.sender.id = std::string("S4D\x01");
	auto o = WriteInvoice(v, ParseWriteRequest("ubl", "", false));
	INFO(Dump(o.problems));
	CHECK(o.ok());
	CHECK(o.invoice.envelope.control_reference == "0000000000421337"); // the outcome keeps it
}

TEST_CASE("zugferd: BT-24 follows the profile, the outcome carries the completed invoice", "[complete][zugferd]") {
	auto o = WriteInvoice(Plain(), ParseWriteRequest("zugferd", "", false));
	INFO(Dump(o.problems));
	REQUIRE(o.ok());
	CHECK(o.invoice.specification_id == "urn:cen.eu:en16931:2017");
	CHECK(o.invoice.totals.payable == "291.40"); // computed, see Plain()
	CHECK(o.invoice.lines[1].net_amount == "180.00");
	CHECK(o.payload.find("urn:cen.eu:en16931:2017<") != std::string::npos);
	CHECK(o.dropped.empty());

	auto ext = WriteInvoice(Plain(), ParseWriteRequest("zugferd", "", false, "extended"));
	REQUIRE(ext.ok());
	CHECK(ext.invoice.specification_id == "urn:cen.eu:en16931:2017#conformant#urn:factur-x.eu:1p0:extended");
	auto older = Plain(); // ZUGFeRD 2.0's name for the same profile is replaced without a word
	older.specification_id = "urn:cen.eu:en16931:2017#conformant#urn:zugferd.de:2p0:extended";
	auto o2 = WriteInvoice(older, ParseWriteRequest("zugferd", "", false, "extended"));
	CHECK(o2.ok());
	CHECK(o2.invoice.specification_id == "urn:cen.eu:en16931:2017#conformant#urn:factur-x.eu:1p0:extended");

	auto xr = WriteInvoice(ForXRechnung(), ParseWriteRequest("zugferd", "", false, "xrechnung"));
	INFO(Dump(xr.problems));
	REQUIRE(xr.ok());
	CHECK(xr.invoice.specification_id == "urn:cen.eu:en16931:2017#compliant#urn:xeinkauf.de:kosit:xrechnung_3.0");
	CHECK(xr.payload.find("CrossIndustryInvoice") != std::string::npos);
	CHECK(Find(WriteInvoice(Plain(), ParseWriteRequest("zugferd", "", false, "xrechnung")).problems, "write.missing",
	           "buyer_reference"));
}

TEST_CASE("zugferd: an EXTENDED row under the en16931 profile is not carried; lossy names what is dropped",
          "[complete][zugferd]") {
	auto v = Plain();
	v.specification_id = "urn:cen.eu:en16931:2017#conformant#urn:factur-x.eu:1p0:extended";
	auto strict = WriteInvoice(v, ParseWriteRequest("zugferd", "", false));
	auto *d = Find(strict.problems, "write.not_carried", "specification_id");
	REQUIRE(d != nullptr);
	CHECK(d->severity == Severity::Error);
	CHECK(d->message.find("ZUGFeRD profile en16931") != std::string::npos);

	auto w = Plain();
	OtherParty payee_agent;
	payee_agent.role = "PR";
	payee_agent.party.name = "Abrechnungsstelle";
	w.other_parties.push_back(payee_agent);
	auto lossy = WriteInvoice(w, ParseWriteRequest("zugferd", "", true));
	INFO(Dump(lossy.problems));
	REQUIRE(lossy.ok());
	CHECK(lossy.dropped == std::vector<std::string> {"other_parties"});
	CHECK(lossy.invoice.other_parties.size() == 1); // the model keeps it; the page leaves it out (options "dropped")
}

TEST_CASE("zugferd: a BT-24 of another profile or CIUS is named, not replaced silently (ADR 0007 decision 2)",
          "[complete][zugferd]") {
	const std::string peppol = "urn:cen.eu:en16931:2017#compliant#urn:fdc:peppol.eu:2017:poacc:billing:3.0";
	auto v = Plain();
	v.specification_id = peppol;
	auto strict = WriteInvoice(v, ParseWriteRequest("zugferd", "", false));
	auto *d = Find(strict.problems, "write.not_carried", "specification_id");
	REQUIRE(d != nullptr);
	CHECK(d->severity == Severity::Error);
	CHECK(d->message.find(peppol) != std::string::npos);            // what the row says
	CHECK(d->message.find("urn:cen.eu:en16931:2017'") != std::string::npos); // what the profile writes
	CHECK(d->message.find("en16931") != std::string::npos);

	auto lossy = WriteInvoice(v, ParseWriteRequest("zugferd", "", true));
	INFO(Dump(lossy.problems));
	REQUIRE(lossy.ok());
	CHECK(lossy.invoice.specification_id == "urn:cen.eu:en16931:2017");
	auto *w = Find(lossy.problems, "write.not_carried", "specification_id");
	REQUIRE(w != nullptr);
	CHECK(w->severity == Severity::Warning);

	// an XRechnung row under the en16931 profile: also named
	auto x = ForXRechnung();
	x.specification_id = "urn:cen.eu:en16931:2017#compliant#urn:xeinkauf.de:kosit:xrechnung_3.0";
	CHECK(Find(WriteInvoice(x, ParseWriteRequest("zugferd", "", false)).problems, "write.not_carried",
	           "specification_id") != nullptr);
	// the XRechnung extension is an XRechnung: kept under the xrechnung profile, no problem
	x.specification_id = "urn:cen.eu:en16931:2017#compliant#urn:xeinkauf.de:kosit:xrechnung_3.0#conformant#"
	                     "urn:xeinkauf.de:kosit:extension:xrechnung_3.0";
	auto xe = WriteInvoice(x, ParseWriteRequest("zugferd", "", false, "xrechnung"));
	INFO(Dump(xe.problems));
	CHECK(xe.ok());
	CHECK(Find(xe.problems, "write.not_carried", "specification_id") == nullptr);
	// the row's own profile is no problem
	auto same = Plain();
	same.specification_id = "urn:cen.eu:en16931:2017";
	CHECK(Find(WriteInvoice(same, ParseWriteRequest("zugferd", "", false)).problems, "write.not_carried",
	           "specification_id") == nullptr);
}

TEST_CASE("zugferd: a BT-24 that the profile contains is no error (crew N6)", "[complete][zugferd]") {
	// EN 16931 under EXTENDED: EXTENDED holds all of EN 16931, nothing to say
	auto v = Plain();
	v.specification_id = "urn:cen.eu:en16931:2017";
	auto ext = WriteInvoice(v, ParseWriteRequest("zugferd", "", false, "extended"));
	INFO(Dump(ext.problems));
	CHECK(ext.ok());
	CHECK(Find(ext.problems, "write.not_carried", "specification_id") == nullptr);
	CHECK(ext.invoice.specification_id == "urn:cen.eu:en16931:2017#conformant#urn:factur-x.eu:1p0:extended");
	// a smaller Factur-X profile (BASIC, BASIC WL, MINIMUM) under en16931 or extended: written, with a warning that
	// does not send the user to a profile erpl_edi does not offer
	for (auto spec : {"urn:cen.eu:en16931:2017#compliant#urn:factur-x.eu:1p0:basic", "urn:factur-x.eu:1p0:basicwl",
	                  "urn:factur-x.eu:1p0:minimum"}) {
		for (auto profile : {"en16931", "extended"}) {
			INFO(spec << " under " << profile);
			auto b = Plain();
			b.specification_id = spec;
			auto o = WriteInvoice(b, ParseWriteRequest("zugferd", "", false, profile));
			INFO(Dump(o.problems));
			CHECK(o.ok());
			auto *d = Find(o.problems, "write.not_carried", "specification_id");
			REQUIRE(d != nullptr);
			CHECK(d->severity == Severity::Warning);
			CHECK(d->message.find("choose the profile") == std::string::npos);
		}
	}
}
