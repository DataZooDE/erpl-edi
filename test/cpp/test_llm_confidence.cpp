// ADR 0010 step 3, core part: the per-row VAT relation of the shared totals checker (LLM path only) and the
// confidence of an LLM extraction (edi_llm_confidence.hpp: text-layer evidence, checks, totals, schema).
//
// The invoice is akretion's factur-x sample (test/data/committed/llm/invoice_EN16931-stripped.pdf, SHA-256
// abe4b2ff...8daf). Its text layer, test/data/llm/text/invoice_EN16931-stripped.txt, is `pdftotext -layout` (poppler
// 26.12.0) of that PDF, taken once: an independent extractor, not our helper. The extractions are hand-built JSON as
// the model would answer, with the values read off the rendered page by hand. Expected confidences are computed by
// hand from the formula in edi_llm_confidence.hpp (factors: found 1.0, not on page 0.5, coded 1.0, mapped code (unit,
// means code, type code) 0.8, no text 0.8, no text + holding relation 0.9, each failed check x0.5 (a minus on a
// value asked for without its sign is one), failed totals relation cap 0.3, map.value 0).
#include "catch.hpp"
#include "edi_core.hpp"
#include "edi_llm.hpp"
#include "edi_llm_confidence.hpp"
#include "edi_map_common.hpp"

#include <fstream>
#include <set>
#include <sstream>

using namespace edi;
using namespace edi::llm;

namespace {

std::string Slurp(const std::string &path) {
	std::ifstream f(path, std::ios::binary);
	REQUIRE(f.good());
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

const std::string kPagePath = "test/data/llm/text/invoice_EN16931-stripped.txt";

std::vector<std::string> Page() {
	return {Slurp(kPagePath)};
}

Extraction Parse(const std::string &json) {
	Limits limits;
	ParseContext ctx(limits);
	return ParseInvoiceJson(ByteView(json), ctx);
}

//! `text` with the one occurrence of `from` replaced by `to`.
std::string With(std::string text, const std::string &from, const std::string &to) {
	auto at = text.find(from);
	REQUIRE(at != std::string::npos);
	REQUIRE(text.find(from, at + 1) == std::string::npos);
	return text.replace(at, from.size(), to);
}

const Diagnostic *Find(const std::vector<Diagnostic> &ds, const std::string &rule, const std::string &location) {
	for (auto &d : ds) {
		if (d.rule == rule && d.location == location) {
			return &d;
		}
	}
	return nullptr;
}

size_t Count(const std::vector<Diagnostic> &ds, const std::string &rule) {
	size_t n = 0;
	for (auto &d : ds) {
		n += d.rule == rule;
	}
	return n;
}

// The akretion invoice as a model reads it. Hand-checked against the page:
//   lines 60.00 (E 0 %) + 28.00 (S 10 %) + 7.00 (S 20 %) = 95.00 (no line total is printed, so none is returned);
//   allowances 5 + 1 + 1 + 2 = 9.00, charges 10 + 1 + 2 + 1 = 14.00 (printed per row, no sums printed);
//   95.00 - 9.00 + 14.00 + 4.90 = 104.90 = TOTAL TTC = NET A PAYER, prepaid 0,00.
//   VAT rows: S 20 %: 7 - 5 - 1 - 1 + 10 + 1 = 11.00 -> 2.20; E 0 %: 60.00 -> 0.00; S 10 %: 28 - 2 + 1 = 27.00 -> 2.70;
//   K 0 %: 2.00 -> 0.00. 2.20 + 2.70 = 4.90.
// Raw values (keys of Extraction::raw): 10 header + 1 delivery + 8 seller + 6 buyer + 1 payee + 5 payment
//   + 8 x 5 allowances/charges + 4 x 4 + 2 exemption reasons + 5 totals + 3 x 8 lines = 118.
const std::string kAkretion = R"({
  "document_kind": "invoice", "type_code": "380", "number": "F20260023",
  "issue_date": "2026-01-31", "due_date": "2026-03-02", "currency": "EUR",
  "purchase_order_reference": "PO201925478", "contract_reference": "CT2018120802",
  "despatch_advice_reference": "DESPADV002", "period_start": "2026-01-01", "period_end": "2026-12-31",
  "delivery": {"date": "2026-01-28"},
  "seller": {"name": "LE FOURNISSEUR", "vat_id": "FR11123456782",
             "address": {"lines": ["35 rue d'ici", "Seller line 2"], "city": "PARIS", "postcode": "75018", "country": "FR"},
             "contact": {"email": "seller@seller.com"}},
  "buyer": {"name": "LE CLIENT", "vat_id": "FR 05 987 654 321",
            "address": {"lines": ["MON ADRESSE LIGNE 1"], "city": "MA VILLE", "postcode": "06000", "country": "FR"}},
  "payee": {"name": "PAYEE NAME"},
  "payment": {"means_code": "30", "reference": "F20260023BUYER", "terms": "PAIEMENT 30 JOURS NET",
              "accounts": [{"iban": "FR20 1254 2547 2569 8542 5874 698", "bic": "BIC_MONCOMPTE"}]},
  "allowances_charges": [
    {"is_charge": "false", "amount": "5.00", "reason": "REMISE COMMERCIALE", "vat_category": "S", "vat_rate": "20"},
    {"is_charge": "false", "amount": "1.00", "reason": "REMISE COMMERCIALE", "vat_category": "S", "vat_rate": "20"},
    {"is_charge": "false", "amount": "1.00", "reason": "REMISE COMMERCIALE", "vat_category": "S", "vat_rate": "20"},
    {"is_charge": "false", "amount": "2.00", "reason": "REMISE COMMERCIALE", "vat_category": "S", "vat_rate": "10"},
    {"is_charge": "true", "amount": "10.00", "reason": "FRAIS DEPLACEMENT", "vat_category": "S", "vat_rate": "20"},
    {"is_charge": "true", "amount": "1.00", "reason": "FRAIS DEPLACEMENT", "vat_category": "S", "vat_rate": "20"},
    {"is_charge": "true", "amount": "2.00", "reason": "FRAIS DEPLACEMENT", "vat_category": "K", "vat_rate": "0"},
    {"is_charge": "true", "amount": "1.00", "reason": "FRAIS DEPLACEMENT", "vat_category": "S", "vat_rate": "10"}],
  "vat_breakdown": [
    {"category": "S", "rate": "20", "taxable": "11.00", "tax": "2.20"},
    {"category": "E", "rate": "0", "taxable": "60.00", "tax": "0.00", "exemption_reason": "DEBOURS"},
    {"category": "S", "rate": "10", "taxable": "27.00", "tax": "2.70"},
    {"category": "K", "rate": "0", "taxable": "2.00", "tax": "0.00", "exemption_reason": "LIVRAISON INTRACOMMUNAUTAIRE"}],
  "totals": {"tax_exclusive": "100.00", "tax": "4.90", "tax_inclusive": "104.90", "prepaid": "0.00", "payable": "104.90"},
  "lines": [
    {"id": "1", "item": {"name": "PRESTATION SUPPORT"}, "quantity": "1", "unit": "C62", "price": {"net": "60.00"},
     "net_amount": "60.00", "vat": {"category": "E", "rate": "0"}},
    {"id": "2", "item": {"name": "FOURNITURES PAPIER"}, "quantity": "3", "unit": "C62", "price": {"net": "30.00"},
     "net_amount": "28.00", "vat": {"category": "S", "rate": "10"}},
    {"id": "3", "item": {"name": "APPEL"}, "quantity": "1", "unit": "C62", "price": {"net": "7.00"},
     "net_amount": "7.00", "vat": {"category": "S", "rate": "20"}}]
})";

const char *kIban = "\"iban\": \"FR20 1254 2547 2569 8542 5874 698\"";
const char *kBic = "payment.accounts[1].bic";

//! The operands of the totals relations that hold on kAkretion, without a text layer at 0.9 (hand-listed):
//! (2) tax_inclusive, lines[1..3].net_amount, allowances_charges[1..8].amount, totals.tax;
//! (3) payable, prepaid, tax_inclusive; (4) vat_breakdown[1..4].rate/taxable/tax. 27 in all.
std::set<std::string> HoldingOperands() {
	std::set<std::string> s {"totals.tax_inclusive", "totals.tax", "totals.payable", "totals.prepaid"};
	for (int i = 1; i <= 3; i++) {
		s.insert("lines[" + std::to_string(i) + "].net_amount");
	}
	for (int i = 1; i <= 8; i++) {
		s.insert("allowances_charges[" + std::to_string(i) + "].amount");
	}
	for (int i = 1; i <= 4; i++) {
		for (auto *f : {"rate", "taxable", "tax"}) {
			s.insert("vat_breakdown[" + std::to_string(i) + "]." + f);
		}
	}
	return s;
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// The per-row VAT relation (4)
// ---------------------------------------------------------------------------------------------------------------------

TEST_CASE("totals (4): tax = taxable x rate per VAT row, LLM path only", "[llm][totals]") {
	SECTION("the akretion rows hold: no finding at all") {
		auto x = Parse(kAkretion);
		CHECK(x.warnings.empty());
		std::vector<Relation> out;
		CheckVatRows(x.invoice, [](size_t, const std::string &, const char *, Severity) { FAIL("no finding"); }, &out);
		REQUIRE(out.size() == 4);
		for (auto r : out) {
			CHECK(r == Relation::Holds);
		}
	}
	SECTION("a row off by more than 0.01 is map.totals at its 1-based location") {
		// row 3: 27.00 x 10 / 100 = 2.70; stated 2.90, |2.90 - 2.70| = 0.20 > 0.01. The total tax 4.90 is stated, so
		// (2) uses it and still holds: exactly one finding.
		auto x = Parse(With(kAkretion, R"("taxable": "27.00", "tax": "2.70")", R"("taxable": "27.00", "tax": "2.90")"));
		REQUIRE(x.warnings.size() == 1);
		auto &d = x.warnings[0];
		CHECK(d.rule == "map.totals");
		CHECK(d.location == "vat_breakdown[3]");
		CHECK(d.severity == Severity::Warning);
		CHECK(d.kind == DiagKind::Mapping);
		CHECK(d.message == "VAT row 3: 27.00 at 10 % gives 2.70 tax, the invoice states 2.90; both are kept as written");
	}
	SECTION("tolerance +-0.01 after rounding half away from zero") {
		// 33.33 x 19 / 100 = 6.3327 -> 6.33: 6.34 holds (0.01), 6.35 fails (0.02), 6.32 holds
		// 95.24 x 5.5 / 100 = 5.2382 -> 5.24: 5.24 holds
		// 0.50 x 1 / 100 = 0.005 -> 0.01 (half away from zero): 0.03 fails (0.02), 0.02 holds
		struct Case {
			const char *taxable, *rate, *tax;
			Relation expected;
		} cases[] = {
		    {"33.33", "19", "6.34", Relation::Holds}, {"33.33", "19", "6.35", Relation::Fails},
		    {"33.33", "19", "6.32", Relation::Holds}, {"95.24", "5.5", "5.24", Relation::Holds},
		    {"0.50", "1", "0.03", Relation::Fails},   {"0.50", "1", "0.02", Relation::Holds},
		    {"-100.00", "19", "-19.00", Relation::Holds}, // a credit note's negative row
		};
		for (auto &c : cases) {
			INFO(c.taxable << " x " << c.rate << " vs " << c.tax);
			Invoice v;
			v.vat_breakdown.push_back({"S", c.rate, c.taxable, c.tax, "", ""});
			std::vector<Relation> out;
			size_t findings = 0;
			CheckVatRows(v, [&](size_t, const std::string &, const char *, Severity) { findings++; }, &out);
			REQUIRE(out.size() == 1);
			CHECK(out[0] == c.expected);
			CHECK(findings == (c.expected == Relation::Fails ? 1u : 0u));
		}
	}
	SECTION("a row without one of its amounts is unchecked, an empty row is skipped") {
		Invoice v;
		v.vat_breakdown.push_back({"S", "", "100.00", "19.00", "", ""}); // no rate
		v.vat_breakdown.push_back({"E", "", "", "", "", ""});            // only a category
		v.vat_breakdown.push_back({"S", "19", "", "19.00", "", ""});     // no taxable amount
		std::vector<Diagnostic> out;
		llm::CheckTotals(v, out);
		REQUIRE(out.size() == 2);
		CHECK(out[0].rule == "map.totals_unchecked");
		CHECK(out[0].severity == Severity::Info);
		CHECK(out[0].location == "vat_breakdown[1]");
		CHECK(out[0].message == "VAT row 1 has no rate, so its tax is not checked");
		CHECK(out[1].location == "vat_breakdown[3]");
		CHECK(out[1].message == "VAT row 3 has no taxable amount, so its tax is not checked");
	}
	SECTION("EDI and XML results do not change: the shared CheckTotals does not run it") {
		Invoice v;
		v.vat_breakdown.push_back({"S", "19", "100.00", "25.00", "", ""}); // 19.00 expected
		size_t findings = 0;
		TotalsOutcome outcome;
		::edi::CheckTotals(v, StatedOrSummedTax(v),
		                   [&](const std::string &, const char *, Severity) { findings++; }, &outcome);
		CHECK(findings == 0);
		std::vector<Diagnostic> llm_out;
		llm::CheckTotals(v, llm_out);
		REQUIRE(Find(llm_out, "map.totals", "vat_breakdown[1]") != nullptr);
	}
	SECTION("the outcome of (1)-(3) is reported alongside the same findings") {
		auto x = Parse(kAkretion);
		TotalsOutcome o;
		::edi::CheckTotals(x.invoice, StatedOrSummedTax(x.invoice), [](const std::string &, const char *, Severity) {},
		                   &o);
		CHECK(o.lines == Relation::NotChecked); // no line total returned
		CHECK(o.with_tax == Relation::Holds);   // 95 - 9 + 14 + 4.90 = 104.90
		CHECK(o.payable == Relation::Holds);    // 104.90 - 0.00 = 104.90
		CHECK_FALSE(o.with_tax_computed);
		auto y = Parse(With(kAkretion, R"("payable": "104.90")", R"("payable": "114.90")"));
		TotalsOutcome p;
		::edi::CheckTotals(y.invoice, StatedOrSummedTax(y.invoice), [](const std::string &, const char *, Severity) {},
		                   &p);
		CHECK(p.with_tax == Relation::Holds);
		CHECK(p.payable == Relation::Fails);
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Text-layer evidence: normalisation
// ---------------------------------------------------------------------------------------------------------------------

TEST_CASE("page text: text, case and whitespace", "[llm][confidence]") {
	PageText p({"LOGO LE   FOURNISSEUR\n35 rue d'ici,\tSeller line 2\f", "Page\xC2\xA0"
	                                                                     "2"});
	CHECK(p.Available());
	CHECK(p.HasText("LE FOURNISSEUR"));
	CHECK(p.HasText("le fournisseur"));
	CHECK(p.HasText("  le\nfournisseur "));
	CHECK(p.HasText("Seller line 2"));
	CHECK(p.HasText("FOURNISSEUR 35 rue")); // a line break is a space
	CHECK(p.HasText("page 2"));             // U+00A0 is a space
	CHECK_FALSE(p.HasText("LE FOURNISSEURS"));
	CHECK_FALSE(p.HasText("LEFOURNISSEUR")); // text keeps its spaces; only ids drop them
	CHECK_FALSE(p.HasText(""));
	CHECK(p.HasId("LEFOURNISSEUR"));
	PageText none({});
	CHECK_FALSE(none.Available());
	CHECK_FALSE(none.HasText("x"));
	PageText blank({"", " \n\f "});
	CHECK_FALSE(blank.Available());
}

TEST_CASE("page text: identifiers with and without spaces", "[llm][confidence]") {
	PageText p({"IBAN : FR20 1254 2547 2569 8542 5874 698 - BIC : BIC_MONCOMPTE\nNo TVA intra : FR 11 123 456 782"});
	CHECK(p.HasId("FR20 1254 2547 2569 8542 5874 698"));
	CHECK(p.HasId("FR2012542547256985425874698"));
	CHECK(p.HasId("fr20125425472569 85425874698"));
	CHECK(p.HasId("FR11123456782"));
	CHECK(p.HasId("BIC_MONCOMPTE"));
	CHECK_FALSE(p.HasId("FR2112542547256985425874698"));
	CHECK_FALSE(p.HasId(""));
}

TEST_CASE("page text: amounts with decimal comma or point and thousands separators", "[llm][confidence]") {
	struct Case {
		const char *page, *value;
		bool found;
	} cases[] = {
	    {"TOTAL 1.234,56 EUR", "1234.56", true},  {"TOTAL 1,234.56 USD", "1234.56", true},
	    {"TOTAL 1 234,56 EUR", "1234.56", true},  {"TOTAL 1'234.56 CHF", "1234.56", true},
	    {"TOTAL 1234,56", "1234.56", true},       {"TOTAL 104,9", "104.90", true},
	    {"TOTAL 104,90", "104.9", true},          {"Remise -5,00", "5.00", true},
	    {"Remise -5,00", "-5.00", true},          {"capital de 50 000 EUR", "50000", true},
	    {"1.234", "1234", true},                  {"1.234", "1.234", true}, // ambiguous: both readings
	    {"20,00%", "20", true},                   {"0,00%", "0", true},
	    {"100,00 4,90 104,90", "4.90", true},     {"100,00 4,90 104,90", "104.90", true},
	    {"TOTAL 1.234,56", "1234.57", false},     {"TOTAL 1.234,56", "123456", false},
	    {"100,00 4,90 104,90", "4.9010490", false}, {"TOTAL 1.234,56", "abc", false},
	    {"TOTAL 1.234,56", "", false},            {"1.23.4", "1.234", false}, // groups of three after a separator
	    {"12,34,56", "123456", false},
	};
	for (auto &c : cases) {
		INFO(c.page << " / " << c.value);
		CHECK(PageText({c.page}).HasAmount(c.value) == c.found);
	}
}

TEST_CASE("page text: dates in numeric and written forms (EN, DE, FR)", "[llm][confidence]") {
	struct Case {
		const char *page, *value;
		bool found;
	} cases[] = {
	    {"Date : 31/01/2026", "2026-01-31", true},
	    {"Datum: 31.01.2026", "2026-01-31", true},
	    {"Datum: 31.1.2026", "2026-01-31", true},
	    {"Datum: 2.3.2026", "2026-03-02", true},
	    {"date 2026-01-31", "2026-01-31", true},
	    {"date 2026/01/31", "2026-01-31", true},
	    {"date 31-01-2026", "2026-01-31", true},
	    {"Datum 31.01.26", "2026-01-31", true},
	    {"Date 01/31/2026", "2026-01-31", true}, // US order
	    {"le 31 janvier 2026", "2026-01-31", true},
	    {"le 1er mars 2026", "2026-03-01", true},
	    {"le 2 février 2026", "2026-02-02", true},
	    {"am 31. Januar 2026", "2026-01-31", true},
	    {"am 3. M\xC3\xA4rz 2026", "2026-03-03", true},
	    {"on January 31, 2026", "2026-01-31", true},
	    {"on 31 January 2026", "2026-01-31", true},
	    {"on 31 Jan 2026", "2026-01-31", true},
	    {"on Feb 2, 2026", "2026-02-02", true},
	    {"Date : 31/01/2026", "2026-01-30", false},
	    {"Date : 131/01/2026", "2026-01-31", false},  // touches another digit
	    {"Date : 31/01/20261", "2026-01-31", false},
	    {"Date : 31/01/2026", "31.01.2026", false},   // the value is no ISO date
	    {"Date : 31/01/2026", "2026-02-31", false},
	};
	for (auto &c : cases) {
		INFO(c.page << " / " << c.value);
		CHECK(PageText({c.page}).HasDate(c.value) == c.found);
	}
}

TEST_CASE("page text: the akretion text layer has the printed values", "[llm][confidence]") {
	PageText p(Page());
	REQUIRE(p.Available());
	CHECK(p.HasText("F20260023"));
	CHECK(p.HasDate("2026-01-31"));        // "Date : 31/01/2026"
	CHECK(p.HasDate("2026-03-02"));        // "Date d'échéance : 02/03/2026"
	CHECK(p.HasText("LE FOURNISSEUR"));
	CHECK(p.HasId("FR11123456782"));       // "TVA intra : FR 11 123 456 782"
	CHECK(p.HasAmount("104.90"));          // "104,90"
	CHECK(p.HasAmount("4.90"));            // "4,90"
	CHECK(p.HasId("FR2012542547256985425874698"));
	CHECK_FALSE(p.HasAmount("114.90"));
	CHECK_FALSE(p.HasId("FR7630006000011234567890189"));
}

// ---------------------------------------------------------------------------------------------------------------------
// Checks
// ---------------------------------------------------------------------------------------------------------------------

TEST_CASE("checks: IBAN mod 97, BIC and VAT id shape", "[llm][confidence]") {
	// mod 97 by hand (python int arithmetic): FR20...698 -> 1, DE89...00 -> 1, FR76...189 -> 1, FR21...698 -> 2
	CHECK(IbanValid("FR20 1254 2547 2569 8542 5874 698"));
	CHECK(IbanValid("DE89 3704 0044 0532 0130 00"));
	CHECK(IbanValid("de89370400440532013000"));
	CHECK(IbanValid("FR7630006000011234567890189"));
	CHECK_FALSE(IbanValid("FR21 1254 2547 2569 8542 5874 698"));
	CHECK_FALSE(IbanValid("DE88 3704 0044 0532 0130 00"));
	CHECK_FALSE(IbanValid("DE89"));
	CHECK_FALSE(IbanValid("DE89 3704 0044 0532 0130 0_"));
	CHECK_FALSE(IbanValid("8937 0400 4405 3201 3000"));
	CHECK_FALSE(IbanValid(""));
	CHECK(BicPlausible("COBADEFFXXX"));
	CHECK(BicPlausible("COBADEFF"));
	CHECK_FALSE(BicPlausible("BIC_MONCOMPTE"));
	CHECK_FALSE(BicPlausible("COBAQQFF")); // QQ is no country
	CHECK_FALSE(BicPlausible("COBADEF"));
	CHECK(VatIdPlausible("DE123456789"));
	CHECK(VatIdPlausible("FR 11 123 456 782"));
	CHECK(VatIdPlausible("EL123456789"));
	CHECK(VatIdPlausible("CHE-123.456.789"));
	CHECK_FALSE(VatIdPlausible("XX123456789"));
	CHECK_FALSE(VatIdPlausible("DE1"));
	CHECK_FALSE(VatIdPlausible("123456789"));
	CHECK_FALSE(VatIdPlausible("DE12345678901234")); // 14 after the prefix
	CHECK_FALSE(VatIdPlausible("DE12345_789"));
}

// ---------------------------------------------------------------------------------------------------------------------
// Assess: the akretion stories
// ---------------------------------------------------------------------------------------------------------------------

TEST_CASE("confidence: every value found on the page is 1.0", "[llm][confidence]") {
	auto x = Parse(kAkretion);
	REQUIRE(x.raw.size() == 118);
	auto c = Assess(x, Page());
	// keys: exactly the raw values (FR-L2: every value has one), in map.value grammar
	REQUIRE(c.fields.size() == x.raw.size());
	for (auto &kv : x.raw) {
		INFO(kv.first);
		REQUIRE(c.fields.count(kv.first));
		// every printed value is found (1.0) and every code is in its list (1.0). Exceptions: the sample's placeholder
		// BIC "BIC_MONCOMPTE", printed but no BIC shape -> 1.0 x 0.5 = 0.5; and the codes the model maps from words
		// (units C62, type code 380, means code 30: none is printed as a code) -> 0.8
		bool mapped = kv.first == "type_code" || kv.first == "payment.means_code" ||
		              kv.first.find("].unit") != std::string::npos;
		CHECK(c.fields.at(kv.first) == Approx(kv.first == kBic ? 0.5 : mapped ? 0.8 : 1.0));
	}
	CHECK(c.document == Approx(1.0)); // min over the 7 booking fields, all 1.0
	REQUIRE(c.warnings.size() == 1);   // nothing is llm.not_on_page; the BIC is below 0.8
	CHECK(c.warnings[0].rule == "llm.low_confidence");
	CHECK(c.warnings[0].location == kBic);
	CHECK(c.warnings[0].severity == Severity::Warning);
	CHECK(c.warnings[0].kind == DiagKind::Llm);
	CHECK(c.warnings[0].message == "confidence 0.50 is below llm_min_confidence 0.80");
	// a lower threshold: no warning
	CHECK(Assess(x, Page(), 0.5).warnings.empty());
}

TEST_CASE("confidence: a hallucinated IBAN not on the page", "[llm][confidence]") {
	// FR76 3000 6000 0112 3456 7890 189 passes mod 97 but is printed nowhere: 0.5 (cap), llm.not_on_page
	auto x = Parse(With(kAkretion, kIban, R"("iban": "FR76 3000 6000 0112 3456 7890 189")"));
	auto c = Assess(x, Page());
	CHECK(c.fields.at("payment.accounts[1].iban") == Approx(0.5));
	auto *info = Find(c.warnings, "llm.not_on_page", "payment.accounts[1].iban");
	REQUIRE(info != nullptr);
	CHECK(info->severity == Severity::Info);
	CHECK(info->kind == DiagKind::Llm);
	CHECK(info->message == "the value was not found in the PDF's text layer");
	CHECK(Find(c.warnings, "llm.low_confidence", "payment.accounts[1].iban") != nullptr);
	CHECK(Count(c.warnings, "llm.not_on_page") == 1);
	// the IBAN is no booking field: the document stays at 1.0
	CHECK(c.document == Approx(1.0));
}

TEST_CASE("confidence: an IBAN with a wrong check digit", "[llm][confidence]") {
	auto x = Parse(With(kAkretion, kIban, R"("iban": "FR21 1254 2547 2569 8542 5874 698")"));
	SECTION("misprinted on the page: found 1.0 x 0.5 = 0.5") {
		auto page = With(Page()[0], "FR20 1254", "FR21 1254");
		auto c = Assess(x, {page});
		CHECK(c.fields.at("payment.accounts[1].iban") == Approx(0.5));
		CHECK(Find(c.warnings, "llm.not_on_page", "payment.accounts[1].iban") == nullptr);
		CHECK(Find(c.warnings, "llm.low_confidence", "payment.accounts[1].iban") != nullptr);
	}
	SECTION("misread by the model: not on page 0.5 x 0.5 = 0.25") {
		auto c = Assess(x, Page());
		CHECK(c.fields.at("payment.accounts[1].iban") == Approx(0.25));
		CHECK(Find(c.warnings, "llm.not_on_page", "payment.accounts[1].iban") != nullptr);
	}
}

TEST_CASE("confidence: totals that do not add up lower their operands", "[llm][confidence]") {
	SECTION("a payable not printed: (3) fails") {
		// 104.90 - 0.00 = 104.90 != 114.90. Operands of (3): payable, prepaid, tax_inclusive -> capped at 0.3.
		// payable is also not on the page: min(0.5, 0.3) = 0.3. totals.tax is only in (2), which holds: 1.0.
		auto x = Parse(With(kAkretion, R"("payable": "104.90")", R"("payable": "114.90")"));
		REQUIRE(Find(x.warnings, "map.totals", "totals") != nullptr);
		auto c = Assess(x, Page());
		CHECK(c.fields.at("totals.payable") == Approx(0.3));
		CHECK(c.fields.at("totals.tax_inclusive") == Approx(0.3));
		CHECK(c.fields.at("totals.prepaid") == Approx(0.3));
		CHECK(c.fields.at("totals.tax") == Approx(1.0));
		CHECK(c.fields.at("lines[1].net_amount") == Approx(1.0));
		CHECK(c.document == Approx(0.3)); // payable is a booking field
		CHECK(Find(c.warnings, "llm.not_on_page", "totals.payable") != nullptr);
		for (auto *f : {"totals.payable", "totals.tax_inclusive", "totals.prepaid"}) {
			CHECK(Find(c.warnings, "llm.low_confidence", f) != nullptr);
		}
		CHECK(c.warnings[0].message.find("114") == std::string::npos); // no document content in messages
	}
	SECTION("a tax total read from a VAT row: (2) fails") {
		// 95.00 - 9.00 + 14.00 + 2.70 = 102.70 != 104.90. "2,70" is printed (row S 10 %), so found 1.0, then capped:
		// operands of (2): totals.tax, tax_inclusive, lines[1..3].net_amount, allowances_charges[1..8].amount -> 0.3.
		// (3) 104.90 - 0.00 = 104.90 holds: payable and prepaid stay 1.0.
		auto x = Parse(With(kAkretion, R"("tax": "4.90")", R"("tax": "2.70")"));
		auto c = Assess(x, Page());
		CHECK(c.fields.at("totals.tax") == Approx(0.3));
		CHECK(c.fields.at("totals.tax_inclusive") == Approx(0.3));
		CHECK(c.fields.at("lines[2].net_amount") == Approx(0.3));
		CHECK(c.fields.at("allowances_charges[8].amount") == Approx(0.3));
		CHECK(c.fields.at("totals.payable") == Approx(1.0));
		CHECK(c.fields.at("totals.prepaid") == Approx(1.0));
		CHECK(c.fields.at("vat_breakdown[3].tax") == Approx(1.0)); // its own row holds
		CHECK(c.document == Approx(0.3));
		CHECK(Find(c.warnings, "llm.not_on_page", "totals.tax") == nullptr);
	}
	SECTION("a VAT row that does not hold: (4) fails for its three amounts only") {
		auto x = Parse(With(kAkretion, R"("taxable": "27.00", "tax": "2.70")", R"("taxable": "27.00", "tax": "2.90")"));
		auto c = Assess(x, Page());
		// "2,90" is printed nowhere: 0.5, then the failed row caps it at 0.3; rate and taxable are found: 0.3
		CHECK(c.fields.at("vat_breakdown[3].tax") == Approx(0.3));
		CHECK(c.fields.at("vat_breakdown[3].taxable") == Approx(0.3));
		CHECK(c.fields.at("vat_breakdown[3].rate") == Approx(0.3));
		CHECK(c.fields.at("vat_breakdown[3].category") == Approx(1.0));
		CHECK(c.fields.at("vat_breakdown[1].tax") == Approx(1.0));
		CHECK(c.document == Approx(1.0)); // the stated total tax 4.90 is consistent with the rest
	}
}

TEST_CASE("confidence: an injected value printed on the page, totals inconsistent", "[llm][confidence]") {
	// A PDF can steer the model to a value that is printed somewhere ("60,00" is line 1). The text layer passes it
	// (1.0), the totals do not: 104.90 - 0.00 != 60.00, so (3) caps payable, prepaid and tax_inclusive at 0.3.
	auto x = Parse(With(kAkretion, R"("payable": "104.90")", R"("payable": "60.00")"));
	auto c = Assess(x, Page());
	CHECK(Find(c.warnings, "llm.not_on_page", "totals.payable") == nullptr);
	CHECK(c.fields.at("totals.payable") == Approx(0.3));
	CHECK(c.document == Approx(0.3));
	CHECK(Find(c.warnings, "llm.low_confidence", "totals.payable") != nullptr);
	// and the residual risk of decision 14: a planted IBAN that is also printed passes every check
	auto planted = Parse(With(kAkretion, kIban, R"("iban": "DE89 3704 0044 0532 0130 00")"));
	auto page = Page()[0] + "\nIBAN : DE89 3704 0044 0532 0130 00\n";
	auto d = Assess(planted, {page});
	CHECK(d.fields.at("payment.accounts[1].iban") == Approx(1.0));
}

TEST_CASE("confidence: no text layer, so only the other checks count", "[llm][confidence]") {
	// Every value starts at 0.8 (printed or coded); printed operands of a relation that holds are raised to 0.9 (the
	// 27 of HoldingOperands); the BIC fails its shape: 0.8 x 0.5 = 0.4. Document = min over booking fields: number,
	// issue_date, seller.name, seller.vat_id, currency 0.8, totals.tax and totals.payable 0.9 -> 0.8. 0.8 is not below
	// the default 0.8: only the BIC warns. No llm.not_on_page at all (no evidence is not counter-evidence).
	auto x = Parse(kAkretion);
	auto raised = HoldingOperands();
	REQUIRE(raised.size() == 27);
	for (auto &pages : {std::vector<std::string> {}, std::vector<std::string> {"", " \f"}}) {
		auto c = Assess(x, pages);
		REQUIRE(c.fields.size() == 118);
		for (auto &kv : c.fields) {
			INFO(kv.first);
			double expected = kv.first == kBic ? 0.4 : raised.count(kv.first) ? 0.9 : 0.8;
			CHECK(kv.second == Approx(expected));
		}
		CHECK(c.document == Approx(0.8));
		CHECK(Count(c.warnings, "llm.not_on_page") == 0);
		REQUIRE(c.warnings.size() == 1);
		CHECK(c.warnings[0].location == kBic);
		CHECK(c.warnings[0].message == "confidence 0.40 is below llm_min_confidence 0.80");
	}
	// a failed relation still caps without text: payable 114.90 -> 0.3
	auto y = Parse(With(kAkretion, R"("payable": "104.90")", R"("payable": "114.90")"));
	auto c = Assess(y, {});
	CHECK(c.fields.at("totals.payable") == Approx(0.3));
	CHECK(c.fields.at("totals.tax") == Approx(0.9));
}

TEST_CASE("confidence: code lists, VAT id shape, dates and map.value", "[llm][confidence]") {
	SECTION("codes outside their lists: 1.0 x 0.5") {
		auto x = Parse(With(With(With(kAkretion, R"("currency": "EUR")", R"("currency": "EURO")"),
		                         R"("city": "PARIS", "postcode": "75018", "country": "FR")",
		                         R"("city": "PARIS", "postcode": "75018", "country": "FRANCE")"),
		                    R"("unit": "C62", "price": {"net": "7.00"})", R"("unit": "PCE", "price": {"net": "7.00"})"));
		auto c = Assess(x, Page());
		CHECK(c.fields.at("currency") == Approx(0.5));
		CHECK(c.fields.at("seller.address.country") == Approx(0.5));
		CHECK(c.fields.at("lines[3].unit") == Approx(0.4)); // mapped 0.8 x 0.5
		CHECK(c.fields.at("lines[1].unit") == Approx(0.8));
		CHECK(c.fields.at("buyer.address.country") == Approx(1.0));
		CHECK(c.document == Approx(0.5)); // currency is a booking field
		CHECK(Count(c.warnings, "llm.not_on_page") == 0); // codes are not looked up on the page
	}
	SECTION("a SIRET read as VAT id: printed, but no VAT prefix") {
		auto x = Parse(With(kAkretion, R"("vat_id": "FR11123456782")", R"("vat_id": "12345678200077")"));
		auto c = Assess(x, Page());
		CHECK(c.fields.at("seller.vat_id") == Approx(0.5)); // found 1.0 x 0.5
		CHECK(c.document == Approx(0.5));
	}
	SECTION("issue date after due date: both x 0.5") {
		// "01/01/2026" is printed (period start), so the due date is found: 1.0 x 0.5
		auto x = Parse(With(kAkretion, R"("due_date": "2026-03-02")", R"("due_date": "2026-01-01")"));
		auto c = Assess(x, Page());
		CHECK(c.fields.at("issue_date") == Approx(0.5));
		CHECK(c.fields.at("due_date") == Approx(0.5));
		CHECK(c.document == Approx(0.5));
	}
	SECTION("a value map.value rejects is 0, without a second warning") {
		auto x = Parse(With(kAkretion, R"("issue_date": "2026-01-31")", R"("issue_date": "31/01/2026")"));
		REQUIRE(Find(x.warnings, "map.value", "issue_date") != nullptr);
		REQUIRE(x.invoice.issue_date.empty());
		auto c = Assess(x, Page());
		CHECK(c.fields.at("issue_date") == Approx(0.0));
		CHECK(Find(c.warnings, "llm.low_confidence", "issue_date") == nullptr);
		CHECK(c.document == Approx(0.0)); // a booking field that did not convert
	}
	SECTION("a missing required booking field counts as 0, with the info llm.missing") {
		// number and payable are printed (1.0 each); issue_date, seller.name and currency are required for booking and
		// missing: each counts as 0 in the minimum, so the document is 0. seller.vat_id and totals.tax may be absent
		// (a small-business invoice has neither): no llm.missing for them.
		auto x = Parse(R"({"number": "F20260023", "totals": {"payable": "104.90"}})");
		auto c = Assess(x, Page());
		CHECK(c.fields.size() == 2); // the keys stay exactly the values returned
		CHECK(c.document == Approx(0.0));
		CHECK(Count(c.warnings, "llm.missing") == 3);
		for (auto *f : {"issue_date", "seller.name", "currency"}) {
			INFO(f);
			auto *m = Find(c.warnings, "llm.missing", f);
			REQUIRE(m != nullptr);
			CHECK(m->severity == Severity::Info);
			CHECK(m->kind == DiagKind::Llm);
			CHECK(m->message == "the model returned no value for this booking field; the document confidence counts it as 0");
		}
		CHECK(Find(c.warnings, "llm.missing", "seller.vat_id") == nullptr);
		CHECK(Find(c.warnings, "llm.missing", "totals.tax") == nullptr);
		// nothing at all: the five required fields are missing
		auto empty = Parse(R"({"lines": [{"item": {"name": "APPEL"}}]})");
		auto e = Assess(empty, Page());
		CHECK(e.document == Approx(0.0));
		CHECK(Count(e.warnings, "llm.missing") == 5);
	}
	SECTION("seller.vat_id and totals.tax may be absent: the document stays 1.0") {
		// Without the stated total tax the VAT rows' 2.20 + 0 + 2.70 + 0 = 4.90 stand in for it, and (2) still holds.
		auto x = Parse(With(With(kAkretion, R"("vat_id": "FR11123456782",)", ""), R"("tax": "4.90", )", ""));
		REQUIRE(x.invoice.seller.vat_id.empty());
		REQUIRE(x.invoice.totals.tax.empty());
		auto c = Assess(x, Page());
		CHECK(c.document == Approx(1.0));
		CHECK(Count(c.warnings, "llm.missing") == 0);
	}
}

TEST_CASE("confidence: units, means code and type code are mapped from words, 0.8", "[llm][confidence]") {
	// The pilot (docs/dev/llm-pilot-v2.md) found these wrong most often at 1.0 (C62 read as H87, 30 as 58, 380 for a
	// 384). The page rarely prints them as codes, and a short number matches by chance: "30" stands on this page only
	// in "paiement 30 jours net". So they start at 0.8 like a value without a text layer, never looked up.
	auto x = Parse(kAkretion);
	auto c = Assess(x, Page());
	for (auto *f : {"lines[1].unit", "lines[2].unit", "lines[3].unit", "type_code", "payment.means_code"}) {
		INFO(f);
		CHECK(c.fields.at(f) == Approx(0.8));
	}
	// the other codes stay 1.0: currency, countries, VAT categories, is_charge
	for (auto *f : {"currency", "seller.address.country", "vat_breakdown[2].category", "lines[1].vat.category",
	                "allowances_charges[5].is_charge"}) {
		INFO(f);
		CHECK(c.fields.at(f) == Approx(1.0));
	}
	CHECK(Count(c.warnings, "llm.not_on_page") == 0); // not looked up, so never "not on the page"
	CHECK(c.document == Approx(1.0));                 // none is a booking field
	// a means code that is in its list but printed nowhere, as the pilot's 58 for 30: the same 0.8
	auto y = Parse(With(kAkretion, R"("means_code": "30")", R"("means_code": "58")"));
	CHECK(Assess(y, Page()).fields.at("payment.means_code") == Approx(0.8));
}

TEST_CASE("confidence: a minus on a value asked for without its sign is one failed check", "[llm][confidence]") {
	// The prompt asks for allowance and charge amounts, their totals and the prepaid amount without their sign
	// (edi_llm.cpp); the totals check reads them as magnitudes. The first allowance written "-5.00" as the page prints
	// it (found: 1.0) breaks that contract: 1.0 x 0.5. Nothing else changes: (2) holds as magnitudes.
	auto x = Parse(With(kAkretion, R"("amount": "5.00")", R"("amount": "-5.00")"));
	REQUIRE(Find(x.warnings, "map.totals", "totals") == nullptr);
	auto c = Assess(x, Page());
	CHECK(c.fields.at("allowances_charges[1].amount") == Approx(0.5));
	for (auto *f : {"allowances_charges[2].amount", "lines[2].net_amount", "totals.tax", "totals.tax_inclusive",
	                "totals.payable"}) {
		INFO(f);
		CHECK(c.fields.at(f) == Approx(1.0));
	}
	CHECK(c.document == Approx(1.0));
	// the same for the totals and the prepaid amount
	auto y = Parse(With(kAkretion, R"("prepaid": "0.00")", R"("prepaid": "-0.00")"));
	CHECK(Assess(y, Page()).fields.at("totals.prepaid") == Approx(1.0)); // -0.00 is no minus
}

TEST_CASE("confidence: a credit note answered as the prompt asks keeps its rating", "[llm][confidence]") {
	// Printed with negative amounts; the unsigned fields without their sign, as asked. As magnitudes in the
	// document's direction: (2) -150.00 + 15.00 - 27.00 = -162.00, (3) -162.00 + 20.00 = -142.00: both hold. No text
	// layer, so printed values in a holding relation are 0.9 and the rest 0.8; nothing is halved.
	auto x = Parse(R"({"number": "GS-1", "type_code": "381", "currency": "EUR",
	  "lines": [{"id": "1", "net_amount": "-150.00"}],
	  "allowances_charges": [{"is_charge": "false", "amount": "15.00"}],
	  "totals": {"tax": "-27.00", "tax_inclusive": "-162.00", "prepaid": "20.00", "payable": "-142.00"}})");
	REQUIRE(Find(x.warnings, "map.totals", "totals") == nullptr);
	auto c = Assess(x, {});
	for (auto *f : {"lines[1].net_amount", "allowances_charges[1].amount", "totals.tax", "totals.tax_inclusive",
	                "totals.prepaid", "totals.payable"}) {
		INFO(f);
		CHECK(c.fields.at(f) == Approx(0.9));
	}
}

TEST_CASE("confidence: the amounts behind a stated allowance total are not raised by it", "[llm][confidence]") {
	// With a stated allowance total, (2) adds the total; the amounts are never summed against it (CheckTotals skips
	// them), so a holding (2) says nothing about them. A scan read 5 + 1 + 1 + 1 = 8.00 against the stated 9.00:
	// the amounts stay at 0.8 (no text), not 0.9.
	const std::string totals = R"("totals": {"tax_exclusive": "100.00", "tax": "4.90",)";
	auto x = Parse(With(With(kAkretion, totals, totals + R"( "allowances": "9.00", "charges": "14.00",)"),
	                    R"("amount": "2.00", "reason": "REMISE)", R"("amount": "1.00", "reason": "REMISE)"));
	auto c = Assess(x, {});
	for (int i = 1; i <= 4; i++) {
		auto f = "allowances_charges[" + std::to_string(i) + "].amount";
		INFO(f);
		CHECK(c.fields.at(f) == Approx(0.8));
	}
	CHECK(c.fields.at("totals.allowances") == Approx(0.9)); // an operand of the holding (2)
}

TEST_CASE("confidence: a document below the threshold warns once at document level", "[llm][confidence]") {
	// payable 114.90 fails (3): payable 0.3 is the lowest booking field, so the document is 0.3 (hand-computed above).
	auto x = Parse(With(kAkretion, R"("payable": "104.90")", R"("payable": "114.90")"));
	auto c = Assess(x, Page());
	REQUIRE(c.document == Approx(0.3));
	auto *d = Find(c.warnings, "llm.low_confidence", "");
	REQUIRE(d != nullptr);
	CHECK(d->severity == Severity::Warning);
	CHECK(d->kind == DiagKind::Llm);
	CHECK(d->message == "document confidence 0.30 is below llm_min_confidence 0.80 (lowest booking field: totals.payable)");
	// at or above the threshold: no document warning
	CHECK(Find(Assess(x, Page(), 0.3).warnings, "llm.low_confidence", "") == nullptr);
	CHECK(Find(Assess(Parse(kAkretion), Page()).warnings, "llm.low_confidence", "") == nullptr);
	// a missing required field is named as the lowest
	auto m = Assess(Parse(R"({"number": "F20260023", "totals": {"payable": "104.90"}})"), Page());
	auto *dm = Find(m.warnings, "llm.low_confidence", "");
	REQUIRE(dm != nullptr);
	CHECK(dm->message == "document confidence 0.00 is below llm_min_confidence 0.80 (lowest booking field: issue_date)");
}

TEST_CASE("confidence: values the SQL layer would reject are 0 before the rating", "[llm][confidence]") {
	SECTION("30 February: map.value in the core, confidence 0") {
		// "2026-02-30" has the shape of a date and day <= 31, but no calendar has it
		auto x = Parse(With(kAkretion, R"("issue_date": "2026-01-31")", R"("issue_date": "2026-02-30")"));
		auto *w = Find(x.warnings, "map.value", "issue_date");
		REQUIRE(w != nullptr);
		CHECK(w->message == "'2026-02-30' is not a valid calendar date; issue_date is NULL");
		CHECK(x.invoice.issue_date.empty());
		auto c = Assess(x, Page());
		CHECK(c.fields.at("issue_date") == Approx(0.0));
		CHECK(c.document == Approx(0.0));
		CHECK(Find(c.warnings, "llm.not_on_page", "issue_date") == nullptr);
		CHECK(Find(c.warnings, "llm.low_confidence", "issue_date") == nullptr);
	}
	SECTION("a 20-digit amount does not fit DECIMAL(19,4): map.value, confidence 0") {
		auto x = Parse(With(kAkretion, R"("payable": "104.90")", R"("payable": "12345678901234567890.00")"));
		auto *w = Find(x.warnings, "map.value", "totals.payable");
		REQUIRE(w != nullptr);
		CHECK(w->message == "'12345678901234567890.00' is too large for totals.payable (at most 15 digits before the "
		                    "decimal point); totals.payable is NULL");
		CHECK(x.invoice.totals.payable.empty());
		auto c = Assess(x, Page());
		CHECK(c.fields.at("totals.payable") == Approx(0.0));
		CHECK(c.document == Approx(0.0));
	}
	SECTION("the year range and the width of a rate") {
		auto x = Parse(With(With(kAkretion, R"("due_date": "2026-03-02")", R"("due_date": "1850-03-02")"),
		                    R"("rate": "20", "taxable": "11.00")", R"("rate": "12345.5", "taxable": "11.00")"));
		auto *d = Find(x.warnings, "map.value", "due_date");
		REQUIRE(d != nullptr);
		CHECK(d->message == "'1850-03-02' is not a plausible date (the year is outside 1900-2999); due_date is NULL");
		// vat_breakdown[].rate is DECIMAL(7,4): at most 3 digits before the point
		auto *r = Find(x.warnings, "map.value", "vat_breakdown[1].rate");
		REQUIRE(r != nullptr);
		CHECK(r->message == "'12345.5' is too large for vat_breakdown[1].rate (at most 3 digits before the decimal "
		                    "point); vat_breakdown[1].rate is NULL");
		auto c = Assess(x, Page());
		CHECK(c.fields.at("due_date") == Approx(0.0));
		CHECK(c.fields.at("vat_breakdown[1].rate") == Approx(0.0));
	}
	SECTION("a real 29 February and more decimal places than the column are not rejected here") {
		auto x = Parse(With(With(kAkretion, R"("period_start": "2026-01-01")", R"("period_start": "2028-02-29")"),
		                    R"("payable": "104.90")", R"("payable": "104.900001")"));
		CHECK(Find(x.warnings, "map.value", "period_start") == nullptr);
		CHECK(x.invoice.period_start == "2028-02-29");
		CHECK(Find(x.warnings, "map.value", "totals.payable") == nullptr); // rounded by the SQL layer, with its warning
		CHECK(x.invoice.totals.payable == "104.900001");
		auto y = Parse(With(kAkretion, R"("period_start": "2026-01-01")", R"("period_start": "2100-02-29")"));
		CHECK(Find(y.warnings, "map.value", "period_start") != nullptr); // 2100 is no leap year
	}
}

TEST_CASE("confidence: an allowance or charge without is_charge is left out of relation (2)", "[llm][confidence]") {
	// Element 5 (the 10.00 FRAIS DEPLACEMENT charge) without is_charge. Read as an allowance it would make (2) fail
	// (95 - 19 + 4 + 4.90 = 84.90 != 104.90) and cap its 15 operands at 0.3. Its sign is unknown, so (2) is not checked
	// at all: map.value at its is_charge, and every printed value keeps 1.0; (3) still holds.
	for (auto *replacement : {R"({"amount": "10.00", "reason": "FRAIS DEPLACEMENT")",
	                          R"({"is_charge": null, "amount": "10.00", "reason": "FRAIS DEPLACEMENT")"}) {
		INFO(replacement);
		auto x = Parse(With(kAkretion, R"({"is_charge": "true", "amount": "10.00", "reason": "FRAIS DEPLACEMENT")",
		                    replacement));
		auto *w = Find(x.warnings, "map.value", "allowances_charges[5].is_charge");
		REQUIRE(w != nullptr);
		CHECK(w->message == "allowances_charges[5] does not say whether it is an allowance or a charge; "
		                    "allowances_charges[5].is_charge is NULL and the element is left out of the totals check");
		CHECK(x.invoice.allowances_charges[4].is_charge_unknown);
		CHECK_FALSE(x.invoice.allowances_charges[0].is_charge_unknown);
		CHECK(Find(x.warnings, "map.totals", "totals") == nullptr);
		auto c = Assess(x, Page());
		CHECK(c.fields.at("lines[2].net_amount") == Approx(1.0));
		CHECK(c.fields.at("allowances_charges[5].amount") == Approx(1.0));
		CHECK(c.fields.at("totals.tax") == Approx(1.0));
		CHECK(c.fields.at("totals.payable") == Approx(1.0));
		CHECK(c.document == Approx(1.0));
	}
}

TEST_CASE("page text: short values need token boundaries, short ids too", "[llm][confidence]") {
	PageText p({"Facture No. 12  Total 7,00 EUR  Ref A1B2C  SIRET 123 456 789"});
	CHECK(p.HasText("12"));
	CHECK_FALSE(p.HasText("1"));  // only inside "12" and "123"
	CHECK_FALSE(p.HasText("7"));  // only inside the amount "7,00"
	CHECK_FALSE(p.HasText("B2")); // only inside "A1B2C"
	CHECK(p.HasText("A1B2C"));
	CHECK(p.HasText("no"));       // "No." ends at the '.' before a space
	CHECK(p.HasText("Facture No. 12"));
	CHECK_FALSE(p.HasText("ctur")); // shorter than 6 characters: inside a word is no evidence
	CHECK(p.HasText("acture"));     // 6 characters and more: a plain substring, as before
	CHECK(p.HasId("123456789"));    // ids ignore spaces ...
	CHECK_FALSE(p.HasId("1234"));   // ... but a short one must stand on its own
	CHECK(p.HasId("A1B2C"));
}

TEST_CASE("confidence: a deadline or interrupt stops the rating", "[llm][confidence]") {
	auto x = Parse(kAkretion);
	ParseContext ctx;
	int calls = 0;
	ctx.SetCancelCheck([&calls] { return ++calls > 3; });
	try {
		Assess(x, Page(), kDefaultMinConfidence, &ctx);
		FAIL("no EdiError");
	} catch (const EdiError &e) {
		CHECK(e.diag.rule == "limit.cancelled");
	}
	CHECK(calls == 4);
}


// ---- a 0 % invoice without a tax total (owner acceptance run, 2026-12-18) --------------------------------------
// Reverse-charge and zero-rated invoices print a 0 % rate but often no tax line; the model then leaves totals.tax
// empty. When every rate the answer gives is 0 and the totals without and with tax are equal, the tax is 0.

namespace {
const char *kZeroRated = R"({"document_kind": "invoice", "number": "INV-0019", "issue_date": "2026-01-15",
  "currency": "USD", "seller": {"name": "Example Software Inc."},
  "lines": [{"item": {"name": "Pro plan"}, "quantity": "1", "net_amount": "20.00",
             "vat": {"category": "AE", "rate": "0"}}],
  "totals": {"line_net": "20.00", "tax_exclusive": "20.00", "tax_inclusive": "20.00", "payable": "20.00"}})";
const std::vector<std::string> kZeroRatedPage = {
    "Invoice INV-0019 Date of issue January 15, 2026 Example Software Inc. Pro plan 1 $20.00 0% $20.00 "
    "Subtotal $20.00 Total $20.00 Amount due $20.00 USD [1] Tax to be paid on reverse charge basis"};
} // namespace

TEST_CASE("derived: every rate 0 and equal totals without and with tax make the tax total 0", "[llm][confidence]") {
	for (auto *variant : {"line", "breakdown"}) {
		INFO(variant);
		std::string json = kZeroRated;
		if (std::string(variant) == "breakdown") {
			json = With(json, R"("vat": {"category": "AE", "rate": "0"})", R"("vat": {"category": "AE"})");
			json = With(json, R"("totals":)",
			            R"("vat_breakdown": [{"category": "AE", "rate": "0.00", "taxable": "20.00"}], "totals":)");
		}
		auto x = Parse(json);
		CHECK(x.invoice.totals.tax == "0");
		auto *d = Find(x.warnings, "llm.derived", "totals.tax");
		REQUIRE(d != nullptr);
		CHECK(d->severity == Severity::Info);
		CHECK(d->message == "the answer has no tax total; every VAT rate it gives is 0 and the totals without and with "
		                    "tax are equal, so the tax total is 0");
		CHECK(Find(x.warnings, "map.totals", "totals") == nullptr);
		CHECK(x.raw.count("totals.tax") == 0); // not the model's value
		CHECK(d->kind == DiagKind::Llm);
		CHECK(x.derived.at("totals.tax") == std::vector<std::string> {"totals.tax_exclusive", "totals.tax_inclusive"});
		auto c = Assess(x, kZeroRatedPage);
		CHECK(c.fields.at("totals.tax") ==
		      Approx(std::min(c.fields.at("totals.tax_exclusive"), c.fields.at("totals.tax_inclusive"))));
		CHECK(c.fields.at("totals.tax") == Approx(1.0));
	}
}

TEST_CASE("derived: no tax total is made up without the evidence", "[llm][confidence]") {
	SECTION("the model gave a tax total") {
		auto x = Parse(With(kZeroRated, R"("tax_inclusive": "20.00")", R"("tax": "0.00", "tax_inclusive": "20.00")"));
		CHECK(x.invoice.totals.tax == "0.00");
		CHECK(Find(x.warnings, "llm.derived", "totals.tax") == nullptr);
		CHECK(x.raw.count("totals.tax") == 1);
	}
	SECTION("no rate at all") {
		auto x = Parse(With(kZeroRated, R"("vat": {"category": "AE", "rate": "0"})", R"("vat": {"category": "AE"})"));
		CHECK(x.invoice.totals.tax.empty());
		CHECK(Find(x.warnings, "llm.derived", "totals.tax") == nullptr);
	}
	SECTION("one rate is not 0") {
		auto two = With(kZeroRated, R"("vat": {"category": "AE", "rate": "0"}}])",
		                R"("vat": {"category": "AE", "rate": "0"}}, {"item": {"name": "Seat"}, "quantity": "1",
		                "net_amount": "0.00", "vat": {"category": "S", "rate": "19"}}])");
		auto x = Parse(two);
		CHECK(x.invoice.totals.tax.empty());
		CHECK(Find(x.warnings, "llm.derived", "totals.tax") == nullptr);
	}
	SECTION("the totals without and with tax differ") {
		auto x = Parse(With(kZeroRated, R"("tax_inclusive": "20.00")", R"("tax_inclusive": "23.80")"));
		CHECK(x.invoice.totals.tax.empty());
		CHECK(Find(x.warnings, "llm.derived", "totals.tax") == nullptr);
	}
	SECTION("the total without tax is missing") {
		auto x = Parse(With(kZeroRated, R"("tax_exclusive": "20.00", )", ""));
		CHECK(x.invoice.totals.tax.empty());
	}
	SECTION("the totals include another tax") {
		auto x = Parse(With(kZeroRated, R"("payable": "20.00"})", R"("payable": "20.00"}, "other_taxes": "true")"));
		CHECK(x.invoice.totals.tax.empty());
		CHECK(Find(x.warnings, "llm.derived", "totals.tax") == nullptr);
	}
}

TEST_CASE("derived: crew review of the 0 % tax rule", "[llm][confidence]") {
	SECTION("a non-zero tax in the breakdown keeps the tax empty and the totals failure (F1)") {
		auto json = With(kZeroRated, R"("totals":)",
		                 R"("vat_breakdown": [{"category": "AE", "rate": "0", "taxable": "20.00", "tax": "3.80"}], "totals":)");
		auto x = Parse(json);
		CHECK(x.invoice.totals.tax.empty());
		CHECK(Find(x.warnings, "llm.derived", "totals.tax") == nullptr);
	}
	SECTION("a breakdown tax of 0.00 still derives") {
		auto json = With(kZeroRated, R"("totals":)",
		                 R"("vat_breakdown": [{"category": "AE", "rate": "0", "taxable": "20.00", "tax": "0.00"}], "totals":)");
		CHECK(Parse(json).invoice.totals.tax == "0");
	}
	SECTION("a rate the page does not print does not lower the derived tax or the document (F2)") {
		std::vector<std::string> page = {"Invoice INV-0019 Date of issue January 15, 2026 Example Software Inc. "
		                                 "Pro plan 1 $20.00 Subtotal $20.00 Total $20.00 Amount due $20.00 USD"};
		auto x = Parse(kZeroRated);
		auto c = Assess(x, page);
		CHECK(c.fields.at("lines[1].vat.rate") < 0.8);
		CHECK(c.fields.at("totals.tax") == Approx(1.0));
		CHECK(c.document == Approx(1.0));
	}
	SECTION("a rate the reader rejects vetoes the rule (F4)") {
		auto x = Parse(With(kZeroRated, R"("rate": "0")", R"("rate": "19 %")"));
		CHECK(x.invoice.totals.tax.empty());
		CHECK(Find(x.warnings, "llm.derived", "totals.tax") == nullptr);
	}
	SECTION("a non-zero allowance or charge rate vetoes the rule (F4)") {
		auto x = Parse(With(kZeroRated, R"("totals":)",
		                    R"("allowances_charges": [{"is_charge": "true", "amount": "0.00", "vat_rate": "19"}], "totals":)"));
		CHECK(x.invoice.totals.tax.empty());
	}
	SECTION("a credit note in either sign form derives (F5)") {
		for (auto *with : {R"("tax_exclusive": "-20.00", "tax_inclusive": "-20.00")",
		                   R"("tax_exclusive": "-20.00", "tax_inclusive": "20.00")"}) {
			INFO(with);
			auto x = Parse(With(kZeroRated, R"("tax_exclusive": "20.00", "tax_inclusive": "20.00")", with));
			CHECK(x.invoice.totals.tax == "0");
		}
	}
	SECTION("a standard-rated category with rate 0 vetoes the rule (F7)") {
		auto x = Parse(With(kZeroRated, R"("category": "AE", "rate": "0")", R"("category": "S", "rate": "0")"));
		CHECK(x.invoice.totals.tax.empty());
	}
	SECTION("one 0 % line next to lines without a rate derives") {
		auto two = With(kZeroRated, R"("vat": {"category": "AE", "rate": "0"}}])",
		                R"("vat": {"category": "AE", "rate": "0"}}, {"item": {"name": "Seat"}, "quantity": "1",
		                "net_amount": "0.00"}])");
		CHECK(Parse(two).invoice.totals.tax == "0");
	}
	SECTION("a low derived tax names the values it follows from (F10)") {
		auto x = Parse(kZeroRated);
		std::vector<std::string> page = {"nothing printed"};
		auto c = Assess(x, page);
		bool named = false;
		for (auto &w : c.warnings) {
			if (w.rule == "llm.low_confidence" && w.location == "totals.tax") {
				named = w.message.find("derived from totals.tax_exclusive, totals.tax_inclusive") != std::string::npos;
			}
		}
		CHECK(named);
	}
}
