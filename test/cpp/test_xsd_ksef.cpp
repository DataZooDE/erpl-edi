// KSeF FA(3) structural validation (ADR 0009 decision 10): the generated ksef-fa3 tables with the facets FA(3)
// uses (pattern, union, whiteSpace, min/max, totalDigits/fractionDigits, fixed) and its cross-namespace import.
// Every expected verdict comes from libxml2: the 13 filled samples validate with xmllint (test/data/committed/ksef/
// README.md), and scripts/gen_xsd_mutants.py writes test/data/xsd_mutants/ksef/ only after xmllint rejected each
// mutant and accepted each file under valid/. The rule and location in expected.csv are our first finding.
#include "catch.hpp"
#include "edi_core.hpp"
#include "edi_xml.hpp"
#include "edi_xsd.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>

using namespace edi;
using namespace edi::xsd;
namespace fs = std::filesystem;

namespace {

const char *const kSamples = "test/data/committed/ksef/fa3";
const char *const kMutants = "test/data/xsd_mutants/ksef";

std::string Slurp(const std::string &path) {
	std::ifstream f(path, std::ios::binary);
	REQUIRE(f.good());
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

const Schema &Fa3() {
	const Schema *s = FindSchema("ksef-fa3");
	REQUIRE(s != nullptr);
	return *s;
}

std::vector<Violation> Check(const std::string &xml) {
	ParseContext ctx;
	auto doc = ParseXml(ByteView(xml), ctx);
	return Validate(doc, Fa3(), ctx);
}

std::vector<std::string> XmlFiles(const std::string &dir) {
	std::vector<std::string> out;
	for (auto &e : fs::directory_iterator(dir)) {
		if (e.is_regular_file() && e.path().extension() == ".xml") {
			out.push_back(e.path().string());
		}
	}
	std::sort(out.begin(), out.end());
	return out;
}

//! One CSV line of expected.csv (quoted fields may contain commas; only the first four columns are used).
std::vector<std::string> CsvFields(const std::string &line) {
	std::vector<std::string> out(1);
	bool quoted = false;
	for (size_t i = 0; i < line.size(); i++) {
		char c = line[i];
		if (quoted) {
			if (c == '"' && i + 1 < line.size() && line[i + 1] == '"') {
				out.back() += '"';
				i++;
			} else if (c == '"') {
				quoted = false;
			} else {
				out.back() += c;
			}
		} else if (c == '"') {
			quoted = true;
		} else if (c == ',') {
			out.emplace_back();
		} else {
			out.back() += c;
		}
	}
	return out;
}

const std::string kBase = "test/data/committed/ksef/fa3/cs-KSeF.Client.Tests-invoice-template-fa-3.xml";

} // namespace

TEST_CASE("ksef-fa3 tables: generated from the pinned ksef-api schema", "[xsd][ksef]") {
	const Schema &s = Fa3();
	REQUIRE(std::string(s.source).find("ksef-api 5e35900 ") == 0);
	REQUIRE(s.root_count == 1);
	REQUIRE(std::string(s.strings[s.roots[0].ns]) == "http://crd.gov.pl/wzor/2025/06/25/13775/");
	REQUIRE(std::string(s.strings[s.roots[0].name]) == "Faktura");
}

TEST_CASE("ksef-fa3: the 13 filled samples are valid (as for xmllint)", "[xsd][ksef]") {
	auto files = XmlFiles(kSamples);
	REQUIRE(files.size() == 13);
	for (auto &f : files) {
		INFO(f);
		auto v = Check(Slurp(f));
		if (!v.empty()) {
			INFO(v[0].rule + " " + v[0].location + " " + v[0].message);
			CHECK(v.empty());
		}
	}
}

TEST_CASE("ksef-fa3: every mutant xmllint rejects is rejected, with the expected rule and location", "[xsd][ksef]") {
	std::ifstream in(std::string(kMutants) + "/expected.csv");
	REQUIRE(in.good());
	std::string line;
	std::getline(in, line);
	REQUIRE(line.rfind("file,schema,rule,location", 0) == 0);
	size_t n = 0;
	std::vector<std::string> rules;
	while (std::getline(in, line)) {
		if (line.empty()) {
			continue;
		}
		auto f = CsvFields(line);
		REQUIRE(f.size() >= 4);
		INFO(f[0]);
		REQUIRE(f[1] == "ksef-fa3");
		auto v = Check(Slurp(std::string(kMutants) + "/" + f[0]));
		REQUIRE(!v.empty());
		INFO(v[0].message);
		CHECK(v[0].rule == f[2]);
		CHECK(v[0].location == f[3]);
		CHECK(v.size() == 1);
		rules.push_back(f[2]);
		n++;
	}
	REQUIRE(n >= 30);
	// at least one mutant per facet kind (ADR 0009 decision 10)
	for (const char *rule : {"xsd.pattern", "xsd.union", "xsd.range", "xsd.digits", "xsd.datatype", "xsd.enumeration",
	                         "xsd.length", "xsd.fixed", "xsd.unexpected_element"}) {
		INFO(rule);
		CHECK(std::find(rules.begin(), rules.end(), rule) != rules.end());
	}
}

TEST_CASE("ksef-fa3: every edge case xmllint accepts is accepted", "[xsd][ksef]") {
	auto files = XmlFiles(std::string(kMutants) + "/valid");
	REQUIRE(files.size() >= 25);
	for (auto &f : files) {
		INFO(f);
		auto v = Check(Slurp(f));
		if (!v.empty()) {
			INFO(v[0].rule + " " + v[0].location + " " + v[0].message);
			CHECK(v.empty());
		}
	}
}

TEST_CASE("ksef-fa3: messages name the facet", "[xsd][ksef]") {
	auto v = Check(Slurp(std::string(kMutants) + "/ksef_nip_pattern.xml"));
	REQUIRE(v.size() == 1);
	CHECK(v[0].message.find("'0111111111'") != std::string::npos);
	CHECK(v[0].message.find("[1-9]((\\d[1-9])|([1-9]\\d))\\d{7}") != std::string::npos);
	v = Check(Slurp(std::string(kMutants) + "/ksef_date_before_min.xml"));
	REQUIRE(v.size() == 1);
	CHECK(v[0].message.find("2006-01-01") != std::string::npos);
	v = Check(Slurp(std::string(kMutants) + "/ksef_fixed_element.xml"));
	REQUIRE(v.size() == 1);
	CHECK(v[0].message.find("'PL'") != std::string::npos);
}

TEST_CASE("ksef-fa3: hostile values stay linear", "[xsd][ksef][scale]") {
	const std::string base = Slurp(kBase);
	auto with = [&](const std::string &from, const std::string &to) {
		std::string t = base;
		size_t at = t.find(from);
		REQUIRE(at != std::string::npos);
		return t.replace(at, from.size(), to);
	};
	const std::string mb(1000000, '1');
	struct Case {
		std::string xml;
		const char *rule;
	};
	std::vector<Case> cases = {
	    // a pattern over a megabyte value (the NFA dies after the tenth digit)
	    {with("<NIP>1111111111<", "<NIP>" + mb + "<"), "xsd.pattern"},
	    // a megabyte of fraction digits in a value-faceted decimal (canonical digits, no quadratic normalisation)
	    {with("<P_12>23</P_12>", "<P_12>23</P_12><P_12_XII>50." + std::string(1000000, '0') + "1</P_12_XII>"),
	     "xsd.digits"},
	    // and in the seconds of a dateTime compared with its bounds
	    {with("<DataWytworzeniaFa>2025-09-01T00:00:00Z<",
	          "<DataWytworzeniaFa>2050-01-01T23:59:59." + std::string(1000000, '0') + "1Z<"),
	     "xsd.range"},
	    // a megabyte of characters a pattern accepts: (.)+@(.)+ is capped by maxLength first
	    {with("<Email>jan@kowalski.pl<", "<Email>" + std::string(1000000, 'a') + "@b<"), "xsd.length"},
	};
	for (auto &c : cases) {
		INFO(c.rule);
		auto t0 = std::chrono::steady_clock::now();
		auto v = Check(c.xml);
		auto ms =
		    std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
		REQUIRE(v.size() == 1);
		CHECK(v[0].rule == c.rule);
		CHECK(v[0].message.size() < 1000);
		CHECK(ms < 2000);
	}
}

// The libxml2 differential at the core level, for every (file, schema) pair of build/xsd_oracle.csv
// (python3 scripts/xsd_oracle.py writes it; local only, needs xmllint). `make xsd_diff` runs the same
// comparison through validate_document; this one needs no DuckDB build: core_tests "[.xsd_diff]".
TEST_CASE("xsd differential: core Validate agrees with xmllint on build/xsd_oracle.csv", "[.xsd_diff]") {
	std::ifstream in("build/xsd_oracle.csv");
	REQUIRE(in.good());
	std::string line;
	auto next = [&]() {
		bool ok = bool(std::getline(in, line));
		if (ok && !line.empty() && line.back() == '\r') { // csv.writer ends rows with CRLF
			line.pop_back();
		}
		return ok;
	};
	next();
	REQUIRE(line == "file,schema,xmllint_valid");
	size_t n = 0, bad = 0, fa3 = 0;
	while (next()) {
		auto f = CsvFields(line);
		REQUIRE(f.size() == 3);
		const Schema *schema = FindSchema(f[1]);
		REQUIRE(schema != nullptr);
		bool ours;
		std::string first;
		try {
			ParseContext ctx;
			auto doc = ParseXml(ByteView(Slurp(f[0])), ctx);
			auto v = Validate(doc, *schema, ctx);
			ours = v.empty();
			first = ours ? "" : v[0].rule + " " + v[0].location;
		} catch (const EdiError &e) {
			ours = false;
			first = "parse error";
		}
		bool theirs = f[2] == "true";
		if (ours != theirs) {
			bad++;
			WARN("DIFF " << f[0] << " [" << f[1] << "]: xmllint=" << (theirs ? "valid" : "invalid") << ", ours=" << first);
		}
		n++;
		fa3 += f[1] == "ksef-fa3";
	}
	WARN("xsd differential: " << n << " checks (" << fa3 << " FA(3)), " << bad << " disagreements with libxml2");
	CHECK(bad == 0);
}
