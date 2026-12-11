// SchemaFor: every schema id the profile mapping can choose has generated tables.
#include "catch.hpp"
#include "edi_core.hpp"
#include "edi_detect.hpp"
#include "edi_validate.hpp"
#include "edi_xml.hpp"
#include "edi_xsd.hpp"

#include <algorithm>

using namespace edi;

TEST_CASE("validate: every schema the profile mapping chooses exists", "[validate][xsd]") {
	ParseContext ctx;
	auto cii = ParseXml(ByteView(std::string("<rsm:CrossIndustryInvoice xmlns:rsm=\"urn:x\"/>")), ctx);
	auto inv = ParseXml(ByteView(std::string("<Invoice xmlns=\"urn:x\"/>")), ctx);
	auto cn = ParseXml(ByteView(std::string("<CreditNote xmlns=\"urn:x\"/>")), ctx);
	std::vector<std::string> chosen;
	for (const char *profile : {"MINIMUM", "BASIC WL", "BASIC", "EN16931", "EXTENDED", "EXTENDED-CTC-FR", "XRECHNUNG", ""}) {
		for (const char *spec : {"urn:cen.eu:en16931:2017", "urn:cen.eu:en16931:2017#conformant#urn:xeinkauf.de:kosit:extension:xrechnung_3.0"}) {
			Detection d;
			d.syntax = "cii";
			d.profile = profile;
			d.specification_id = spec;
			chosen.push_back(SchemaFor(d, cii));
		}
	}
	Detection u;
	u.syntax = "ubl";
	chosen.push_back(SchemaFor(u, inv));
	chosen.push_back(SchemaFor(u, cn));
	for (auto &id : chosen) {
		INFO(id);
		CHECK(xsd::FindSchema(id) != nullptr);
	}
	// and every generated schema is reachable from some detection
	for (auto *s : xsd::AllSchemas()) {
		INFO(s->id);
		CHECK(std::find(chosen.begin(), chosen.end(), std::string(s->id)) != chosen.end());
	}
}
