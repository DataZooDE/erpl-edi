// Fuzz the validation path (local, `make fuzz`; hidden from the normal run by the [.fuzz] tag):
// mutated real invoices go through ValidateDocuments under the detected schema and under every schema.
// Invalid or unreadable input must give findings, never a crash or anything but EdiError.
// EDI_FUZZ_SEED / EDI_FUZZ_ITERS as for the PDF harness; the current input is written to
// build/core/fuzz_xsd_current.xml before each run, so a crash leaves its reproducer.

#include "catch.hpp"
#include "edi_core.hpp"
#include "edi_validate.hpp"
#include "edi_xsd.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>

using namespace edi;
namespace fs = std::filesystem;

namespace {
std::string SlurpFile(const std::string &p) {
	std::ifstream f(p, std::ios::binary);
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}
} // namespace

TEST_CASE("fuzz: validation never crashes on mutated invoices", "[.fuzz][xsd]") {
	std::vector<std::string> corpus;
	for (const char *p : {"test/data/committed/kosit/standard/01.01a-INVOICE_ubl.xml",
	                      "test/data/committed/kosit/standard/01.01a-INVOICE_uncefact.xml",
	                      "test/data/committed/akretion/xml/factur-x-extended.xml",
	                      "test/data/committed/akretion/xml/factur-x-minimum.xml",
	                      "test/data/committed/akretion/pdf/invoice_EN16931.pdf",
	                      // KSeF FA(3): patterns, unions, value facets, fixed values (ADR 0009 decision 10)
	                      "test/data/committed/ksef/fa3/cs-KSeF.Client.Tests-invoice-template-fa-3.xml",
	                      "test/data/committed/ksef/fa3/cs-KSeF.Client.Tests.Core-invoice-template-fa-3-with-attachment.xml"}) {
		if (fs::exists(p)) {
			corpus.push_back(SlurpFile(p));
		}
	}
	REQUIRE(corpus.size() >= 4);
	const char *seed_env = getenv("EDI_FUZZ_SEED");
	const char *iter_env = getenv("EDI_FUZZ_ITERS");
	std::mt19937_64 rng(seed_env ? strtoull(seed_env, nullptr, 10) : 20261212ull);
	const int iterations = iter_env ? atoi(iter_env) : 5000;
	static const char *tokens[] = {"<cbc:ID>x</cbc:ID>", "</", "<ram:ID>", " currencyID=\"\"", "2016-13-45", "1,5",
	                               "<x:A xmlns:x=\"urn:x\">", "<![CDATA[", "&amp;", "\xC3", "<ubl:Invoice>",
	                               "<rsm:CrossIndustryInvoice>", " xsi:nil=\"true\"", "=\"=\"", "<NIP>",
	                               "2050-01-02T00:00:00", "-0.0000001", "\xD9\xA1", "+01:00", "99999999999999999999",
	                               "<PrefiksPodatnika/>"};
	const auto &schemas = xsd::AllSchemas();
	fs::create_directories("build/core");
	int findings = 0, clean = 0;
	for (int it = 0; it < iterations; it++) {
		std::string data = corpus[rng() % corpus.size()];
		int muts = 1 + rng() % 6;
		for (int m = 0; m < muts && !data.empty(); m++) {
			size_t at = rng() % data.size();
			switch (rng() % 5) {
			case 0: // delete a run (often a whole element or a closing tag)
				data.erase(at, std::min<size_t>(1 + rng() % 200, data.size() - at));
				break;
			case 1: { // duplicate a run
				size_t len = std::min<size_t>(1 + rng() % 200, data.size() - at);
				data.insert(rng() % data.size(), data.substr(at, len));
				break;
			}
			case 2: // random byte
				data[at] = static_cast<char>(rng());
				break;
			case 3: // truncate
				data.resize(at);
				break;
			default:
				data.insert(at, tokens[rng() % (sizeof(tokens) / sizeof(tokens[0]))]);
			}
		}
		{
			std::ofstream cur("build/core/fuzz_xsd_current.xml", std::ios::binary | std::ios::trunc);
			cur << data;
		}
		std::string forced = (rng() % 2) ? "" : schemas[rng() % schemas.size()]->id;
		try {
			ParseContext ctx;
			auto docs = ValidateDocuments(ByteView(data), ctx, forced, 50);
			bool any = false;
			for (auto &d : docs) {
				any = any || !d.rows.empty();
				for (auto &r : d.rows) {
					REQUIRE(!r.rule.empty());
					REQUIRE(r.message.size() < 600); // bounded: no document text beyond snippets
				}
			}
			(any ? findings : clean)++;
		} catch (const EdiError &) {
			FAIL("ValidateDocuments threw EdiError for content; it must report a finding (schema '" << forced << "')");
		} catch (const std::exception &e) {
			FAIL("non-EdiError escaped: " << e.what() << " (reproducer: build/core/fuzz_xsd_current.xml)");
		}
	}
	WARN("xsd fuzz: " << iterations << " inputs, " << findings << " with findings, " << clean << " clean");
}
