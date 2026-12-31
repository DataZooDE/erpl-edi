// Despatch advice (ASN) from UBL, EDIFACT DESADV and X12 856 (ADR 0008). Every expected value is read by hand from
// the file; the segment or element it comes from is quoted next to it. Synthetic and hand-edited fixtures are named
// so in their README.
#include "catch.hpp"
#include "edi_map_despatch.hpp"
#include "test_timing.hpp"

#include <chrono>
#include <fstream>
#include <map>
#include <sstream>

using namespace edi;

namespace {

std::string Slurp(const std::string &path, bool *found = nullptr) {
	std::ifstream f(path, std::ios::binary);
	if (found) {
		*found = f.good();
	} else {
		REQUIRE(f.good());
	}
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

struct Mapped {
	std::vector<DespatchAdvice> advices;
	std::vector<std::vector<Diagnostic>> warnings;
};

Mapped MapBytes(const std::string &bytes, bool x12) {
	ParseContext ctx;
	auto interchanges = x12 ? ParseX12(ByteView(bytes), ctx) : ParseEdifact(ByteView(bytes), ctx);
	Mapped out;
	for (auto &ic : interchanges) {
		for (auto &m : ic.messages) {
			REQUIRE_FALSE(m.failed);
			out.warnings.emplace_back();
			out.advices.push_back(x12 ? MapX12Ship856(ic, m, out.warnings.back())
			                          : MapEdifactDesadv(ic, m, out.warnings.back()));
		}
	}
	return out;
}
Mapped MapFile(const std::string &path, bool x12) {
	return MapBytes(Slurp("test/data/committed/" + path), x12);
}

//! An EDIFACT DESADV from segments (without the service segments); the UNT count is right.
std::string Desadv(const std::vector<std::string> &segments) {
	std::string s = "UNB+UNOC:3+S:14+B:14+260101:0000+1'UNH+1+DESADV:D:01B:UN'";
	for (auto &seg : segments) {
		s += seg + "'";
	}
	s += "UNT+" + std::to_string(segments.size() + 2) + "+1'UNZ+1+1'";
	return s;
}

const Diagnostic *Find(const std::vector<Diagnostic> &ws, const std::string &rule, const std::string &in_message = "",
                       const Severity *severity = nullptr) {
	for (auto &w : ws) {
		if (w.rule == rule && w.message.find(in_message) != std::string::npos &&
		    (severity == nullptr || w.severity == *severity)) {
			return &w;
		}
	}
	return nullptr;
}
size_t Count(const std::vector<Diagnostic> &ws, const std::string &rule) {
	size_t n = 0;
	for (auto &w : ws) {
		n += w.rule == rule;
	}
	return n;
}

const Package *Pack(const DespatchAdvice &d, const std::string &id) {
	for (auto &p : d.packages) {
		if (p.id == id) {
			return &p;
		}
	}
	return nullptr;
}
using Strs = std::vector<std::string>;

//! The sum of the quantities of the lines of an item, as decimal text without a fraction (the tests use integers).
long Sum(const DespatchAdvice &d, const std::string &buyer_item) {
	long total = 0;
	for (auto &l : d.lines) {
		if (l.item.buyer_item_id == buyer_item) {
			total += std::stol(l.quantity);
		}
	}
	return total;
}

//! Every package has a unique id, every parent_id and line package_id resolves, depth follows the parents.
void CheckPackageTree(const DespatchAdvice &d) {
	std::map<std::string, const Package *> by_id;
	for (auto &p : d.packages) {
		CHECK(by_id.emplace(p.id, &p).second);
	}
	for (auto &p : d.packages) {
		if (p.parent_id.empty()) {
			CHECK(p.depth == "1");
		} else {
			REQUIRE(by_id.count(p.parent_id) == 1);
			CHECK(std::stoi(p.depth) == std::stoi(by_id[p.parent_id]->depth) + 1);
		}
	}
	for (auto &l : d.lines) {
		if (!l.package_id.empty()) {
			CHECK(by_id.count(l.package_id) == 1);
		}
		for (auto &id : l.package_path) {
			CHECK(by_id.count(id) == 1);
		}
		for (auto &id : l.package_ids) {
			CHECK(by_id.count(id) == 1);
		}
	}
}

} // namespace

// ---- the SSCC normaliser (decision 7) -------------------------------------------------------------------------------

TEST_CASE("SSCC: 18 digits, 20 digits with the 00 application identifier, check digits, anything else is no SSCC",
          "[despatch][sscc]") {
	// GS1 mod 10 over the first 17 digits, weights 3,1,3,... from the right: 34012345678901234 -> check digit 0.
	auto ok = NormaliseSscc("340123456789012340");
	CHECK(ok.is_sscc);
	CHECK(ok.sscc == "340123456789012340");
	CHECK_FALSE(ok.stripped_ai);
	CHECK(ok.check_ok);

	auto ai = NormaliseSscc("00340123456789012340"); // 20 digits, 00 + the SSCC above
	CHECK(ai.is_sscc);
	CHECK(ai.sscc == "340123456789012340");
	CHECK(ai.stripped_ai);
	CHECK(ai.check_ok);

	auto bad_ai = NormaliseSscc("00312345678900001234"); // apiome's GIN+BJ: the check digit should be 2, it is 4
	CHECK(bad_ai.is_sscc);
	CHECK(bad_ai.sscc == "312345678900001234");
	CHECK(bad_ai.stripped_ai);
	CHECK_FALSE(bad_ai.check_ok);

	auto bad = NormaliseSscc("340123450000000014"); // Peppol UC3: should end in 7
	CHECK(bad.is_sscc);
	CHECK_FALSE(bad.check_ok);
	CHECK(bad.sscc == "340123450000000014"); // kept as written

	CHECK(NormaliseSscc("000787420312340014").check_ok); // lailarallc: starts with 00 but is 18 digits: nothing is dropped
	CHECK(NormaliseSscc("000787420312340014").sscc == "000787420312340014");
	CHECK_FALSE(NormaliseSscc("000787420312340014").stripped_ai);

	CHECK_FALSE(NormaliseSscc("34012345678901234").is_sscc);     // 17 digits
	CHECK_FALSE(NormaliseSscc("3401234567890123400").is_sscc);   // 19 digits
	CHECK_FALSE(NormaliseSscc("12345678901234567890").is_sscc);  // 20 digits that do not start with 00
	CHECK_FALSE(NormaliseSscc("34012345678901234X").is_sscc);    // a letter
	CHECK_FALSE(NormaliseSscc("").is_sscc);
	CHECK(NormaliseSscc(" 340123456789012340 ").is_sscc);        // blanks around the value are not part of it
}

// ---- X12 856 -------------------------------------------------------------------------------------------------------

TEST_CASE("856 lailarallc (synthetic, MAN GM on the P HLs, no T): the ASN inbox story", "[despatch][x12]") {
	auto r = MapFile("lailarallc/856_clean.edi", true);
	REQUIRE(r.advices.size() == 1);
	auto &d = r.advices[0];
	auto &w = r.warnings[0];
	// BSN*00*SHP20260510001*20260510*1430
	CHECK(d.type_code == "00");
	CHECK(d.number == "SHP20260510001");
	CHECK(d.issue_date == "2026-05-10");
	CHECK(d.issue_time == "14:30");
	// ISA sender CINDERHAVEN, receiver WALMART
	CHECK(d.envelope.sender.id == "CINDERHAVEN");
	// the S HL: TD1*CTN*10, TD5*B*2*UPSN*M, TD3*TL*UPSN*53F-12345, REF*BM*BOL20260510001, DTM*011*20260510, DTM*017*20260514
	CHECK(d.shipment.handling_unit_count == "10");
	CHECK(d.shipment.carrier_id == "UPSN");
	CHECK(d.shipment.transport_mode == "M");
	CHECK(d.shipment.transport_id == "53F-12345");
	CHECK(d.shipment.bill_of_lading == "BOL20260510001");
	CHECK(d.shipment.despatch_date == "2026-05-10");
	CHECK(d.shipment.estimated_delivery.start_date == "2026-05-14");
	// N1*SF*CINDERHAVEN PROVISIONS*92*CIND001; N1*ST*WALMART DC 6025*92*0006025 with N3 and N4
	CHECK(d.ship_from.name == "CINDERHAVEN PROVISIONS");
	CHECK(d.supplier.name == "CINDERHAVEN PROVISIONS"); // there is no N1 SU: the ship-from party supplies
	CHECK(d.customer.name == "WALMART DC 6025");
	REQUIRE(d.customer.ids.size() == 1);
	CHECK(d.customer.ids[0].scheme == "92");
	CHECK(d.customer.ids[0].id == "0006025");
	REQUIRE(d.customer.address.lines.size() == 1);
	CHECK(d.customer.address.lines[0] == "2901 SE MOBERLY LANE");
	CHECK(d.customer.address.city == "BENTONVILLE");
	CHECK(d.customer.address.subdivision == "AR");
	CHECK(d.customer.address.postcode == "72712");
	CHECK(d.customer.address.country == "US");
	CHECK(d.order_reference == "4500012345"); // PRF*4500012345 under HL*2*1*O

	// HL*3*2*P with MAN*GM*000787420312340014 and HL*6*2*P with MAN*GM*000787420312340021
	REQUIRE(d.packages.size() == 2);
	CHECK(d.packages[0].id == "3");
	CHECK(d.packages[0].parent_id.empty());
	CHECK(d.packages[0].depth == "1");
	CHECK(d.packages[0].level == "outer");
	CHECK(d.packages[0].level_code == "P");
	CHECK(d.packages[0].ssccs == Strs {"000787420312340014"});
	CHECK(d.packages[1].id == "6");
	CHECK(d.packages[1].ssccs == Strs {"000787420312340021"});

	// SN1*1*48*CS, SN1*2*72*CS under HL 3; SN1*3*36*CS under HL 6
	REQUIRE(d.lines.size() == 3);
	CHECK(d.lines[0].id == "1");
	CHECK(d.lines[0].quantity == "48");
	CHECK(d.lines[1].quantity == "72");
	CHECK(d.lines[2].quantity == "36");
	for (auto &l : d.lines) {
		CHECK(l.unit == "CS"); // not in the closed map and no Rec 20 code: kept as written
		CHECK(l.unit_source == "CS");
		CHECK(l.order_reference == "4500012345");
	}
	CHECK(d.lines[0].package_id == "3");
	CHECK(d.lines[1].package_id == "3");
	CHECK(d.lines[2].package_id == "6");
	CHECK(d.lines[0].package_path == Strs {"3"});
	CHECK(d.lines[0].ssccs == Strs {"000787420312340014"});
	CHECK(d.lines[2].ssccs == Strs {"000787420312340021"});
	CHECK(d.lines[0].package_ids.empty());
	// LIN**IN*0078742031234*UP*012345678901*VN*CRK-SEA-12 and PID*F****Artisanal Sea Salt Crackers 12ct
	CHECK(d.lines[0].item.buyer_item_id == "0078742031234");
	CHECK(d.lines[0].item.standard_id.scheme == "0160");
	CHECK(d.lines[0].item.standard_id.id == "012345678901");
	CHECK(d.lines[0].item.seller_item_id == "CRK-SEA-12");
	CHECK(d.lines[0].item.name == "Artisanal Sea Salt Crackers 12ct");
	CHECK(d.lines[2].item.seller_item_id == "CRK-PPR-12");
	CheckPackageTree(d);

	CHECK(Find(w, "map.value", "CS") != nullptr); // the unit
	CHECK(Find(w, "map.value", "split") == nullptr);
	CHECK(Find(w, "map.value", "check digit") == nullptr); // both SSCCs are valid
}

TEST_CASE("856 pallet-only SSCC (hand-edited): carton lines show the pallet's SSCC", "[despatch][x12]") {
	// HL*3*2*T with MAN*GM*340123456789012340; HL*4*3*P and HL*7*3*P below it, without MAN
	auto r = MapFile("lailarallc/856_pallet_only_sscc.x12", true);
	REQUIRE(r.advices.size() == 1);
	auto &d = r.advices[0];
	REQUIRE(d.packages.size() == 3);
	CHECK(d.packages[0].id == "3");
	CHECK(d.packages[0].level == "outer");
	CHECK(d.packages[0].level_code == "T");
	CHECK(d.packages[0].ssccs == Strs {"340123456789012340"});
	CHECK(d.packages[1].id == "4");
	CHECK(d.packages[1].parent_id == "3");
	CHECK(d.packages[1].depth == "2");
	CHECK(d.packages[1].level == "inner");
	CHECK(d.packages[1].ssccs.empty());
	CHECK(d.packages[2].id == "7");
	CHECK(d.packages[2].parent_id == "3");
	// SN1*1*48*CS and SN1*2*72*CS under HL 4, SN1*3*36*CS under HL 7
	REQUIRE(d.lines.size() == 3);
	CHECK(d.lines[0].package_id == "4");
	CHECK(d.lines[1].package_id == "4");
	CHECK(d.lines[2].package_id == "7");
	for (auto &l : d.lines) {
		CHECK(l.ssccs == Strs {"340123456789012340"});
	}
	CHECK(d.lines[0].package_path == Strs {"4", "3"});
	CHECK(d.lines[2].package_path == Strs {"7", "3"});
	CHECK(d.lines[0].quantity == "48");
	CheckPackageTree(d);
	CHECK(Find(r.warnings[0], "map.value", "check digit") == nullptr);
}

TEST_CASE("856 stupidedi 002001: item above its packs gives one line per pack", "[despatch][x12]") {
	auto r = MapFile("stupidedi/002001__SH856__fail__1.edi", true);
	REQUIRE(r.advices.size() == 2); // ST*856*0001 and ST*856*0002
	auto &d = r.advices[0];
	auto &w = r.warnings[0];
	// BSN*00*35100*070101*1130; TD1*CNT79*3; TD3*TL*MOLU*5671238; REF*BM*BM3930; MEA*PD*G*1200*LB*0*0
	CHECK(d.number == "35100");
	CHECK(d.shipment.handling_unit_count == "3");
	CHECK(d.shipment.transport_id == "5671238");
	CHECK(d.shipment.bill_of_lading == "BM3930");
	CHECK(d.shipment.gross_weight == "1200");
	CHECK(d.shipment.gross_weight_unit == "LB");
	CHECK(d.supplier.name == "SUPPLIER NAME"); // N1*SU*SUPPLIER NAME*92*1234567

	// T HLs 2, 4, 8 and P HLs 6, 7 (below item HL 5, below T 4), 11, 12 (below item HL 10, below T 8)
	REQUIRE(d.packages.size() == 7);
	Strs ids;
	for (auto &p : d.packages) {
		ids.push_back(p.id);
	}
	CHECK(ids == Strs {"2", "4", "6", "7", "8", "11", "12"});
	CHECK(Pack(d, "2")->parent_id.empty());
	CHECK(Pack(d, "2")->level == "outer"); // a package alone is outer
	CHECK(Pack(d, "4")->level == "outer");
	CHECK(Pack(d, "6")->parent_id == "4"); // HL*6*5*P: HL 5 is an item, the pack above is T 4
	CHECK(Pack(d, "6")->depth == "2");
	CHECK(Pack(d, "6")->level == "inner");
	CHECK(Pack(d, "6")->level_code == "P");
	CHECK(Pack(d, "7")->parent_id == "4");
	CHECK(Pack(d, "11")->parent_id == "8");
	CHECK(Pack(d, "12")->parent_id == "8");

	// SN1**1000*PC under HL 3 (T 2); SN1**176*PC under HL 5 with SN1**76*PC (HL 6) and SN1**100*PC (HL 7);
	// SN1**100*PC under HL 9 (T 8); SN1**156*PC under HL 10 with SN1**100*PC (HL 11) and SN1**56*PC (HL 12)
	REQUIRE(d.lines.size() == 6);
	CHECK(d.lines[0].quantity == "1000");
	CHECK(d.lines[0].unit == "H87"); // PC -> H87
	CHECK(d.lines[0].unit_source == "PC");
	CHECK(d.lines[0].package_id == "2");
	CHECK(d.lines[0].item.buyer_item_id == "7389141G01"); // LIN**BP*7389141G01*ON*RG61372
	CHECK(d.lines[0].order_reference == "RG61372");
	CHECK(d.lines[1].item.buyer_item_id == "6500012G00");
	CHECK(d.lines[1].quantity == "76");
	CHECK(d.lines[1].package_id == "6");
	CHECK(d.lines[1].package_path == Strs {"6", "4"});
	CHECK(d.lines[1].unit == "H87");
	CHECK(d.lines[2].item.buyer_item_id == "6500012G00");
	CHECK(d.lines[2].quantity == "100");
	CHECK(d.lines[2].package_id == "7");
	CHECK(d.lines[3].quantity == "100"); // HL 9
	CHECK(d.lines[3].package_id == "8");
	CHECK(d.lines[4].quantity == "100");
	CHECK(d.lines[4].package_id == "11");
	CHECK(d.lines[5].quantity == "56");
	CHECK(d.lines[5].package_id == "12");
	CHECK(Sum(d, "6500012G00") == 176); // the item's own SN1: nothing lost, nothing added
	CHECK(Sum(d, "7450013G00") == 156);
	for (auto &l : d.lines) {
		CHECK(l.package_ids.empty());
	}
	CHECK(Find(w, "map.value", "split") == nullptr);
	CheckPackageTree(d);

	// the second 856: S with two item HLs, no packs. SN1**234*PC and SN1**25*PC
	auto &d2 = r.advices[1];
	CHECK(d2.number == "02");
	CHECK(d2.packages.empty());
	REQUIRE(d2.lines.size() == 2);
	CHECK(d2.lines[0].quantity == "234");
	CHECK(d2.lines[0].package_id.empty());
	CHECK(d2.lines[0].package_path.empty());
	CHECK(d2.lines[0].ssccs.empty());
	CHECK(d2.lines[1].quantity == "25");
	CHECK(d2.lines[1].item.buyer_item_id == "8930212G01");
}

TEST_CASE("856 item above packs without their SN1 (hand-edited): the quantity is kept once, the packs are candidates",
          "[despatch][x12]") {
	// as above, but HL 6 and HL 7 have no SN1: the item's 176 cannot be split
	auto r = MapFile("stupidedi/002001__SH856__fail__1_packs_without_sn1.edi", true);
	REQUIRE(r.advices.size() == 2);
	auto &d = r.advices[0];
	auto &w = r.warnings[0];
	REQUIRE(d.lines.size() == 5);
	auto &l = d.lines[1];
	CHECK(l.item.buyer_item_id == "6500012G00");
	CHECK(l.quantity == "176");
	CHECK(l.package_id.empty());
	CHECK(l.package_ids == Strs {"6", "7"});
	CHECK(l.package_path == Strs {"4"}); // the lowest common ancestor of the candidates: T 4
	CHECK(l.ssccs.empty());
	CHECK(Sum(d, "6500012G00") == 176);
	auto *warning = Find(w, "map.value", "176");
	REQUIRE(warning != nullptr);
	CHECK(warning->message.find("6") != std::string::npos);
	CHECK(warning->severity == Severity::Warning);
	CHECK(Count(w, "map.value") >= 1);
	CheckPackageTree(d);
}

TEST_CASE("856 item SN1 disagrees with its packs' SN1 (hand-edited): the item quantity once, map.totals names both",
          "[despatch][x12]") {
	// HL*5*4*I with SN1**176*PC above HL*6*5*P SN1**30*PC and HL*7*5*P SN1**30*PC: 176 is not 30 + 30
	auto r = MapFile("stupidedi/002001__SH856__fail__1_item_pack_mismatch.edi", true);
	REQUIRE(r.advices.size() == 2);
	auto &d = r.advices[0];
	auto &w = r.warnings[0];
	REQUIRE(d.lines.size() == 5);
	auto &l = d.lines[1];
	CHECK(l.item.buyer_item_id == "6500012G00");
	CHECK(l.quantity == "176");
	CHECK(l.unit == "H87");
	CHECK(l.package_id.empty());
	CHECK(l.package_ids == Strs {"6", "7"});
	CHECK(Sum(d, "6500012G00") == 176); // kept once, never 60 and never 236
	auto *totals = Find(w, "map.totals");
	REQUIRE(totals != nullptr);
	CHECK(totals->message.find("176") != std::string::npos);
	CHECK(totals->message.find("60") != std::string::npos);
	CHECK(Find(w, "map.value", "176") != nullptr); // the unknown split, as for packs without SN1
	CHECK(Find(w, "map.not_carried", "SN1") == nullptr); // the pack SN1s were read
	CheckPackageTree(d);
}

TEST_CASE("856 item without SN1 above packs (hand-edited): the pack SN1s give the quantity, the message says so",
          "[despatch][x12]") {
	// HL*5*4*I without SN1; HL*6*5*P SN1**76*PC; HL*7*5*P without SN1: the split is unknown, the packs say 76
	auto r = MapFile("stupidedi/002001__SH856__fail__1_item_without_sn1.edi", true);
	REQUIRE(r.advices.size() == 2);
	auto &d = r.advices[0];
	auto &w = r.warnings[0];
	REQUIRE(d.lines.size() == 5);
	auto &l = d.lines[1];
	CHECK(l.item.buyer_item_id == "6500012G00");
	CHECK(l.quantity == "76");
	CHECK(l.unit == "H87");
	CHECK(l.unit_source == "PC");
	CHECK(l.package_id.empty());
	CHECK(l.package_ids == Strs {"6", "7"});
	auto *split = Find(w, "map.value", "76");
	REQUIRE(split != nullptr);
	CHECK(split->message.find("quantity  ") == std::string::npos); // never an empty number in the text
	CHECK(split->message.find("SN1") != std::string::npos);
	CHECK(Find(w, "map.not_carried", "SN1") == nullptr);
}

TEST_CASE("856 item and packs without any SN1: no quantity, and the message says so", "[despatch][x12]") {
	auto r = MapBytes("ISA*00*          *00*          *ZZ*S              *ZZ*R              *260101*0000*U*00401*000000001*0*P*>~"
	                  "GS*SH*S*R*20260101*0000*1*X*004010~ST*856*0001~BSN*00*N1*20260101*0000~HL*1**S~"
	                  "HL*2*1*I~LIN**BP*A~HL*3*2*P~HL*4*2*P~CTT*1~SE*9*0001~GE*1*1~IEA*1*000000001~",
	                  true);
	REQUIRE(r.advices.size() == 1);
	REQUIRE(r.advices[0].lines.size() == 1);
	CHECK(r.advices[0].lines[0].quantity.empty());
	CHECK(r.advices[0].lines[0].package_ids == Strs {"3", "4"});
	auto *split = Find(r.warnings[0], "map.value", "split");
	REQUIRE(split != nullptr);
	CHECK(split->message.find("quantity  ") == std::string::npos);
	CHECK(split->message.find("no quantity") != std::string::npos);
}

TEST_CASE("HL and CPS trees: an unknown, a later or a duplicate parent is reported, the lines are still read (crew F2)",
          "[despatch]") {
	// stupidedi 004010: the N1 swallows HL*2, so HL*3*2*I names a parent that does not exist
	auto unknown = MapFile("stupidedi/004010__SH856__fail__2.edi", true);
	REQUIRE(unknown.advices.size() == 1);
	CHECK(Find(unknown.warnings[0], "edi.structure.hl_parent", "'2' does not exist") != nullptr);
	CHECK(unknown.advices[0].lines.size() == 1);
	// the hand-written edge files (test/data/edi_edge/README.md)
	auto late = MapBytes(Slurp("test/data/edi_edge/hl_late_parent.x12"), true);
	REQUIRE(late.advices.size() == 1);
	CHECK(Find(late.warnings[0], "edi.structure.hl_parent", "'3' comes later") != nullptr);
	REQUIRE(late.advices[0].lines.size() == 1);
	CHECK(late.advices[0].lines[0].quantity == "5");
	auto dup = MapBytes(Slurp("test/data/edi_edge/hl_duplicate.x12"), true);
	REQUIRE(dup.advices.size() == 1);
	CHECK(Find(dup.warnings[0], "edi.structure.hl_parent", "'2' was used before") != nullptr);
	auto cps = MapBytes(Slurp("test/data/edi_edge/cps_duplicate.edi"), false);
	REQUIRE(cps.advices.size() == 1);
	CHECK(Find(cps.warnings[0], "edi.structure.cps_parent", "'2' was used before") != nullptr);
	REQUIRE(cps.advices[0].lines.size() == 2);
	CHECK(cps.advices[0].lines[1].quantity == "7");
}

TEST_CASE("856 stupidedi 004010 (S/O/I; its N1 swallows the O HL): the line is read, nothing crashes", "[despatch][x12]") {
	// N1*SU*...~ ends with '~' not '$': N3, N4 and HL*2 are part of the N1 segment, HL*3*2*I has an unknown parent
	auto r = MapFile("stupidedi/004010__SH856__fail__2.edi", true);
	REQUIRE(r.advices.size() == 1);
	auto &d = r.advices[0];
	// BSN*00*861554*20180313*2130; DTM*011*20180620*2120; MEA*PD*G*3401*LB; TD3*TL**861554; TD5*B*2*MATL*SR
	CHECK(d.number == "861554");
	CHECK(d.issue_date == "2018-03-13");
	CHECK(d.issue_time == "21:30");
	CHECK(d.shipment.despatch_date == "2018-06-20");
	CHECK(d.shipment.gross_weight == "3401");
	CHECK(d.shipment.transport_id == "861554");
	CHECK(d.shipment.carrier_id == "MATL");
	CHECK(d.shipment.transport_mode == "SR");
	// HL*3*2*I*0, LIN*1*BP*C0355UCAD8, SN1**40*PC, PID*F****GREY MET. PAINT
	REQUIRE(d.lines.size() == 1);
	CHECK(d.lines[0].quantity == "40");
	CHECK(d.lines[0].unit == "H87");
	CHECK(d.lines[0].unit_source == "PC");
	CHECK(d.lines[0].order_line_id == "1");
	CHECK(d.lines[0].item.buyer_item_id == "C0355UCAD8");
	CHECK(d.lines[0].item.name == "GREY MET. PAINT");
	CHECK(d.packages.empty());
}

TEST_CASE("856 hostile: a broad shallow ASN and a deep HL chain", "[despatch][x12][hostile]") {
	auto asn = [](int packs) {
		std::string s = "ISA*00*          *00*          *ZZ*S              *ZZ*R              *260101*0000*U*00501*000000001*0*P*>~"
		                "GS*SH*S*R*20260101*0000*1*X*005010~ST*856*0001~BSN*00*N1*20260101*0000~HL*1**S~HL*2*1*O~PRF*PO1~";
		int hl = 2;
		for (int i = 0; i < packs; i++) {
			s += "HL*" + std::to_string(hl + 1) + "*2*P~MAN*GM*340123456789012340~HL*" + std::to_string(hl + 2) + "*" +
			     std::to_string(hl + 1) + "*I~SN1**1*EA~LIN**BP*A" + std::to_string(i) + "~";
			hl += 2;
		}
		s += "CTT*" + std::to_string(hl) + "~SE*1*0001~GE*1*1~IEA*1*000000001~";
		return s;
	};
	auto timed = [&](int packs, double &per_hl) {
		auto bytes = asn(packs);
		auto t0 = std::chrono::steady_clock::now();
		auto r = MapBytes(bytes, true);
		per_hl = edi_test::Seconds(t0) / packs;
		REQUIRE(r.advices.size() == 1);
		CHECK(r.advices[0].packages.size() == static_cast<size_t>(packs));
		REQUIRE(r.advices[0].lines.size() == static_cast<size_t>(packs));
		CHECK(r.advices[0].lines.back().package_id == std::to_string(2 * packs + 1));
	};
	double small = 0, mid = 0, big = 0;
	timed(1000, small);
	timed(10000, mid);
	timed(100000, big);
	CHECK(big * 100000 < edi_test::Budget(10.0));
	CHECK(big < std::max(small, 1e-5) * 3); // no growth with the size: the time per HL stays within a factor of 3
	(void)mid;

	// S and a chain of T HLs 2..101: an HL tree is 99 levels deep at most, so HL 100 is refused and hangs from the root
	std::string chain = "ISA*00*          *00*          *ZZ*S              *ZZ*R              *260101*0000*U*00501*000000001*0*P*>~"
	                    "GS*SH*S*R*20260101*0000*1*X*005010~ST*856*0001~BSN*00*N2*20260101*0000~HL*1**S~";
	for (int i = 2; i <= 101; i++) {
		chain += "HL*" + std::to_string(i) + "*" + std::to_string(i - 1) + "*T~";
	}
	chain += "SE*1*0001~GE*1*1~IEA*1*000000001~";
	auto r = MapBytes(chain, true);
	REQUIRE(r.advices.size() == 1);
	auto &d = r.advices[0];
	REQUIRE(d.packages.size() == 100);
	CHECK(d.packages[0].depth == "1"); // T 2 under the S HL is the outermost package
	CHECK(d.packages[97].id == "99");
	CHECK(d.packages[97].depth == "98"); // HL 99 is the 99th level of the HL tree: the last one allowed
	CHECK(d.packages[98].id == "100");
	CHECK(d.packages[98].depth == "1"); // HL 100 would be level 100: refused, it has no parent
	CHECK(d.packages[98].parent_id.empty());
	CHECK(d.packages[99].parent_id == "100"); // HL 101 still finds it
	CHECK(d.packages[99].depth == "2");
}

TEST_CASE("856 hostile: many orders with distinct PRF and distinct unknown units stay linear (crew F12)",
          "[despatch][x12][hostile]") {
	// S, then per order: HL O with its own PRF, HL I with SN1 in a unit no Rec 20 map knows (one per order)
	auto asn = [](int orders) {
		std::string s = "ISA*00*          *00*          *ZZ*S              *ZZ*R              *260101*0000*U*00501*000000001*0*P*>~"
		                "GS*SH*S*R*20260101*0000*1*X*005010~ST*856*0001~BSN*00*N1*20260101*0000~HL*1**S~";
		int hl = 1;
		for (int i = 0; i < orders; i++) {
			s += "HL*" + std::to_string(hl + 1) + "*1*O~PRF*PO" + std::to_string(i) + "~HL*" + std::to_string(hl + 2) +
			     "*" + std::to_string(hl + 1) + "*I~LIN**BP*A~SN1**1*Q" + std::to_string(i) + "~";
			hl += 2;
		}
		s += "SE*1*0001~GE*1*1~IEA*1*000000001~";
		return s;
	};
	auto timed = [&](int orders, double &per_order) {
		auto bytes = asn(orders);
		auto t0 = std::chrono::steady_clock::now();
		auto r = MapBytes(bytes, true);
		per_order = edi_test::Seconds(t0) / orders;
		REQUIRE(r.advices.size() == 1);
		REQUIRE(r.advices[0].lines.size() == static_cast<size_t>(orders));
		CHECK(r.advices[0].lines.back().order_reference == "PO" + std::to_string(orders - 1));
		CHECK(r.warnings[0].size() <= kMaxEdiDiagnostics);
	};
	double small = 0, big = 0;
	timed(1000, small);
	timed(40000, big);
	CHECK(big * 40000 < edi_test::Budget(10.0));
	CHECK(big < std::max(small, 1e-5) * 3); // no growth with the number of distinct orders and units
}

// ---- EDIFACT DESADV ------------------------------------------------------------------------------------------------

TEST_CASE("DESADV apiome (synthetic, one level, SSCC with the 00 prefix): the ASN inbox story", "[despatch][edifact]") {
	auto r = MapFile("apiome/03-typical-desadv-d01b.edi", false);
	REQUIRE(r.advices.size() == 1);
	auto &d = r.advices[0];
	auto &w = r.warnings[0];
	// BGM+351+DESADV-88120+9; DTM+137:202608160700:203; DTM+11:202608170900:203; RFF+ON:PO-0001
	CHECK(d.type_code == "351");
	CHECK(d.number == "DESADV-88120");
	CHECK(d.issue_date == "2026-08-16");
	CHECK(d.issue_time == "07:00");
	CHECK(d.shipment.despatch_date == "2026-08-17");
	CHECK(d.order_reference == "PO-0001");
	// NAD+SU+SUPPLIER1::9 and NAD+ST+BUYER01WH1::9++Acme Retail Warehouse 1+Havenweg 12+Rotterdam++3011 XX+NL
	REQUIRE(d.supplier.ids.size() == 1);
	CHECK(d.supplier.ids[0].scheme == "0088"); // agency 9 is GS1
	CHECK(d.supplier.ids[0].id == "SUPPLIER1");
	CHECK(d.customer.name == "Acme Retail Warehouse 1");
	REQUIRE(d.customer.address.lines.size() == 1);
	CHECK(d.customer.address.lines[0] == "Havenweg 12");
	CHECK(d.customer.address.city == "Rotterdam");
	CHECK(d.customer.address.postcode == "3011 XX");
	CHECK(d.customer.address.country == "NL");
	// TDT+20+TRK-4471+3++CARRIER01::172
	CHECK(d.shipment.transport_id == "TRK-4471");
	CHECK(d.shipment.transport_mode == "3");
	CHECK(d.shipment.carrier_id == "CARRIER01");
	// CPS+1; PAC+3++201; MEA+PD+AAB+KGM:412.5; PCI+33E; GIN+BJ+00312345678900001234
	REQUIRE(d.packages.size() == 1);
	auto &p = d.packages[0];
	CHECK(p.id == "1");
	CHECK(p.parent_id.empty());
	CHECK(p.depth == "1");
	CHECK(p.level == "outer");
	CHECK(p.level_code.empty());
	CHECK(p.type_code == "201");
	CHECK(p.count == "3"); // PAC 7224, as written
	CHECK(p.gross_weight == "412.5");
	CHECK(p.gross_weight_unit == "KGM");
	CHECK(p.ssccs == Strs {"312345678900001234"});
	const Severity info = Severity::Info, warning = Severity::Warning;
	CHECK(Find(w, "map.value", "00", &info) != nullptr);          // the application identifier was dropped
	CHECK(Find(w, "map.value", "check digit", &warning) != nullptr); // the check digit is 4, it should be 2
	// LIN+1++WIDGET-001:BP; QTY+12:100; RFF+ON:PO-0001:1 and LIN+2++GADGET-007:BP; QTY+12:50; RFF+ON:PO-0001:2
	REQUIRE(d.lines.size() == 2);
	CHECK(d.lines[0].id == "1");
	CHECK(d.lines[0].item.buyer_item_id == "WIDGET-001");
	CHECK(d.lines[0].quantity == "100");
	CHECK(d.lines[0].unit.empty()); // QTY without a unit
	CHECK(d.lines[0].unit_source.empty());
	CHECK(d.lines[0].order_reference == "PO-0001");
	CHECK(d.lines[0].order_line_id == "1");
	CHECK(d.lines[0].package_id == "1");
	CHECK(d.lines[0].package_path == Strs {"1"});
	CHECK(d.lines[0].ssccs == Strs {"312345678900001234"});
	CHECK(d.lines[1].item.buyer_item_id == "GADGET-007");
	CHECK(d.lines[1].quantity == "50");
	CHECK(d.lines[1].order_line_id == "2");
	CHECK(d.lines[1].ssccs == Strs {"312345678900001234"});
	CheckPackageTree(d);
}

TEST_CASE("DESADV ediflow (synthetic, PAC+2 cartons, no SSCC)", "[despatch][edifact]") {
	auto r = MapFile("ediflow/desadv.edi", false);
	REQUIRE(r.advices.size() == 1);
	auto &d = r.advices[0];
	// BGM+351+ASN-2026-001+9; DTM+11:20260504:102; RFF+ON:PO-2026-001
	CHECK(d.number == "ASN-2026-001");
	CHECK(d.issue_date == "2026-05-03");
	CHECK(d.shipment.despatch_date == "2026-05-04");
	CHECK(d.order_reference == "PO-2026-001");
	// NAD+BY+5412345000013::9++ACME Retail+...; NAD+SU+4012345000014::9++Best Supplier GmbH+...
	CHECK(d.buyer.name == "ACME Retail");
	REQUIRE(d.buyer.ids.size() == 1);
	CHECK(d.buyer.ids[0].id == "5412345000013");
	CHECK(d.supplier.name == "Best Supplier GmbH");
	// TDT+20+TRUCK-001+30++DHL:160:ZZZ
	CHECK(d.shipment.transport_id == "TRUCK-001");
	CHECK(d.shipment.transport_mode == "30");
	CHECK(d.shipment.carrier_id == "DHL");
	// CPS+1; PAC+2++CT; MEA+AAE+AAB+KGM:25
	REQUIRE(d.packages.size() == 1);
	CHECK(d.packages[0].id == "1");
	CHECK(d.packages[0].type_code == "CT");
	CHECK(d.packages[0].count == "2");
	CHECK(d.packages[0].gross_weight == "25");
	CHECK(d.packages[0].gross_weight_unit == "KGM");
	CHECK(d.packages[0].ssccs.empty());
	// LIN+1++5412345111116:EN; PIA+5+WIDGET-A:SA; IMD+F++:::Premium Widget Type A; QTY+12:100:PCE
	REQUIRE(d.lines.size() == 2);
	CHECK(d.lines[0].item.standard_id.scheme == "0160");
	CHECK(d.lines[0].item.standard_id.id == "5412345111116");
	CHECK(d.lines[0].item.seller_item_id == "WIDGET-A");
	CHECK(d.lines[0].item.name == "Premium Widget Type A");
	CHECK(d.lines[0].quantity == "100");
	CHECK(d.lines[0].unit == "PCE");
	CHECK(d.lines[0].unit_source == "PCE");
	CHECK(d.lines[0].package_id == "1");
	CHECK(d.lines[0].ssccs.empty());
	CHECK(d.lines[1].quantity == "50");
	CHECK(d.lines[1].item.seller_item_id == "GADGET-B");
	// QTY+12:2:PCE inside the PAC group and NAD+UC under the LINs have no column
	CHECK(Find(r.warnings[0], "map.not_carried", "QTY") != nullptr);
}

TEST_CASE("DESADV pallet and cartons (hand-edited): the carton lines show the pallet's SSCC", "[despatch][edifact]") {
	// CPS+1 PAC+1++201 GIN+BJ+340123456789012340 (a pallet); CPS+2+1 and CPS+3+1 PAC++CT (cartons) hold the LINs
	auto r = MapFile("apiome/desadv_pallet_carton.edi", false);
	REQUIRE(r.advices.size() == 1);
	auto &d = r.advices[0];
	REQUIRE(d.packages.size() == 3);
	CHECK(d.packages[0].id == "1");
	CHECK(d.packages[0].depth == "1");
	CHECK(d.packages[0].level == "outer");
	CHECK(d.packages[0].type_code == "201");
	CHECK(d.packages[0].count == "1");
	CHECK(d.packages[0].gross_weight == "230.5");
	CHECK(d.packages[0].ssccs == Strs {"340123456789012340"});
	CHECK(d.packages[1].id == "2");
	CHECK(d.packages[1].parent_id == "1");
	CHECK(d.packages[1].depth == "2");
	CHECK(d.packages[1].level == "inner");
	CHECK(d.packages[1].type_code == "CT");
	CHECK(d.packages[1].count.empty()); // PAC++CT
	CHECK(d.packages[1].ssccs.empty());
	CHECK(d.packages[2].id == "3");
	CHECK(d.packages[2].parent_id == "1");
	// LIN+1 WIDGET-001 QTY+12:60 in CPS 2; LIN+1 WIDGET-001 QTY+12:40 and LIN+2 GADGET-007 QTY+12:50 in CPS 3
	REQUIRE(d.lines.size() == 3);
	CHECK(d.lines[0].quantity == "60");
	CHECK(d.lines[0].package_id == "2");
	CHECK(d.lines[0].package_path == Strs {"2", "1"});
	CHECK(d.lines[1].quantity == "40");
	CHECK(d.lines[1].package_id == "3");
	CHECK(d.lines[2].quantity == "50");
	CHECK(d.lines[2].package_id == "3");
	CHECK(d.lines[2].item.buyer_item_id == "GADGET-007");
	for (auto &l : d.lines) {
		CHECK(l.ssccs == Strs {"340123456789012340"});
		CHECK(l.package_ids.empty());
	}
	CHECK(Sum(d, "WIDGET-001") == 100);
	CheckPackageTree(d);
	CHECK(Find(r.warnings[0], "map.value", "check digit") == nullptr);
}

TEST_CASE("DESADV: a CPS with two PACs does not split the quantity", "[despatch][edifact]") {
	auto r = MapBytes(Desadv({"BGM+351+D1+9", "CPS+1", "PAC+1++CT", "PAC+1++CT", "LIN+1++A:BP", "QTY+12:100:PCE", "CPS+2+1",
	                          "PAC+1++CT", "LIN+2++B:BP", "QTY+12:7:PCE"}),
	                  false);
	REQUIRE(r.advices.size() == 1);
	auto &d = r.advices[0];
	auto &w = r.warnings[0];
	REQUIRE(d.packages.size() == 3);
	CHECK(d.packages[0].id == "1.1");
	CHECK(d.packages[1].id == "1.2");
	CHECK(d.packages[0].parent_id.empty());
	CHECK(d.packages[1].parent_id.empty());
	CHECK(d.packages[2].id == "2");
	CHECK(d.packages[2].parent_id.empty()); // its parent CPS holds two packages: which one is not known
	REQUIRE(d.lines.size() == 2);
	CHECK(d.lines[0].quantity == "100"); // once, never multiplied or halved
	CHECK(d.lines[0].package_id.empty());
	CHECK(d.lines[0].package_ids == Strs {"1.1", "1.2"});
	CHECK(d.lines[0].package_path.empty()); // the packages share no parent
	CHECK(Sum(d, "A") == 100);
	CHECK(d.lines[1].package_id == "2");
	CHECK(d.lines[1].package_ids.empty());
	CHECK(Find(w, "map.value", "100") != nullptr);
	CHECK(Find(w, "map.value", "parent") != nullptr); // CPS 2's parent
	CheckPackageTree(d);
}

TEST_CASE("DESADV: a CPS without PAC is structure only; lines under it use the package above", "[despatch][edifact]") {
	auto r = MapBytes(Desadv({"BGM+351+D2+9", "CPS+1", "PAC+1++201", "PCI+33E", "GIN+BJ+340123456789012340", "CPS+2+1",
	                          "LIN+1++A:BP", "QTY+12:5", "CPS+3+2", "PAC+1++CT", "LIN+2++B:BP", "QTY+12:6"}),
	                  false);
	REQUIRE(r.advices.size() == 1);
	auto &d = r.advices[0];
	REQUIRE(d.packages.size() == 2);
	CHECK(d.packages[0].id == "1");
	CHECK(d.packages[1].id == "3");
	CHECK(d.packages[1].parent_id == "1"); // CPS 2 is not a package: the nearest one above is CPS 1
	CHECK(d.packages[1].depth == "2");
	REQUIRE(d.lines.size() == 2);
	CHECK(d.lines[0].package_id == "1");
	CHECK(d.lines[0].ssccs == Strs {"340123456789012340"});
	CHECK(d.lines[1].package_id == "3");
	CHECK(d.lines[1].package_path == Strs {"3", "1"});
	CHECK(d.lines[1].ssccs == Strs {"340123456789012340"});
	CheckPackageTree(d);
}

TEST_CASE("DESADV: GIN values and MAN marks: SSCCs, other marks, five identities per GIN", "[despatch][edifact]") {
	auto r = MapBytes(Desadv({"BGM+351+D3+9", "CPS+1", "PAC+2++201", "PCI+33E",
	                          "GIN+BJ+340123456789012340+00340123456789012340+34012345678901234+ABC", "GIN+AW+SERIAL-1",
	                          "LIN+1++A:BP", "QTY+12:5"}),
	                  false);
	REQUIRE(r.advices.size() == 1);
	auto &d = r.advices[0];
	REQUIRE(d.packages.size() == 1);
	// two SSCCs (the second after dropping 00), and the two values that are no SSCC with GIN AW
	CHECK(d.packages[0].ssccs == Strs {"340123456789012340", "340123456789012340"});
	REQUIRE(d.packages[0].other_marks.size() == 3);
	CHECK(d.packages[0].other_marks[0].scheme == "BJ"); // 17 digits and letters: not SSCCs
	CHECK(d.packages[0].other_marks[0].id == "34012345678901234");
	CHECK(d.packages[0].other_marks[1].id == "ABC");
	CHECK(d.packages[0].other_marks[2].scheme == "AW");
	CHECK(d.packages[0].other_marks[2].id == "SERIAL-1");
}

// ---- UBL DespatchAdvice (Peppol BIS despatch advice 3; fetched, skipped when absent) ---------------------------------

namespace {
const std::string POACC = "test/data/external/peppol-poacc/Despatch Advice use cases/";

bool MapPeppol(const std::string &name, DespatchAdvice &out, std::vector<Diagnostic> &warnings) {
	bool found = false;
	auto bytes = Slurp(POACC + name, &found);
	if (!found) {
		return false;
	}
	ParseContext ctx;
	auto doc = ParseXml(ByteView(bytes), ctx);
	out = MapUblDespatchAdvice(doc, warnings);
	return true;
}
} // namespace

TEST_CASE("UBL DespatchAdvice UC3: two lines share one THU (deduplicated), two more share another", "[despatch][ubl]") {
	DespatchAdvice d;
	std::vector<Diagnostic> w;
	if (!MapPeppol("DespatchAdvice-BIS3_UseCase3.xml", d, w)) {
		SUCCEED("external fixture missing");
		return;
	}
	// cbc:CustomizationID, ProfileID, ID, IssueDate, IssueTime, Note
	CHECK(d.specification_id == "urn:fdc:peppol.eu:poacc:trns:despatch_advice:3");
	CHECK(d.business_process == "urn:fdc:peppol.eu:poacc:bis:despatch_advice:3");
	CHECK(d.number == "1238");
	CHECK(d.issue_date == "2019-03-15");
	CHECK(d.issue_time == "08:00:00");
	REQUIRE(d.notes.size() == 1);
	CHECK(d.notes[0].text == "Goods are not to be left unattended");
	CHECK(d.order_reference == "4321");
	// DespatchSupplierParty: PartyLegalEntity Consortial (PartyName is commented out), EndpointID 0088 7385000000124
	CHECK(d.supplier.name == "Consortial");
	REQUIRE(d.supplier.ids.size() == 1);
	CHECK(d.supplier.ids[0].scheme == "0088");
	CHECK(d.supplier.ids[0].id == "7385000000124");
	CHECK(d.supplier.address.lines == Strs {"Sellerstreet"});
	CHECK(d.supplier.address.city == "Sstaden");
	CHECK(d.supplier.address.postcode == "12355");
	CHECK(d.supplier.address.country == "SE");
	CHECK(d.supplier.contact.name == "John");
	CHECK(d.supplier.contact.phone == "123456789");
	CHECK(d.supplier.contact.email == "John@Sseler.se");
	CHECK(d.customer.name == "IYT Corporation");
	CHECK(d.buyer.name == "K\xC3\xB6paren"); // Köparen
	// Shipment: ID, GrossWeightMeasure, CarrierParty, EstimatedDeliveryPeriod, ActualDespatchDate
	CHECK(d.shipment.id == "57098761234567890");
	CHECK(d.shipment.gross_weight == "23.00");
	CHECK(d.shipment.gross_weight_unit == "KGM");
	CHECK(d.shipment.carrier_name == "Swift and Sure Freight Co Ltd");
	CHECK(d.shipment.estimated_delivery.start_date == "2019-03-15");
	CHECK(d.shipment.estimated_delivery.end_date == "2019-03-16");
	CHECK(d.shipment.despatch_date == "2019-03-13");

	// THU 340123450000000014 (lines 1 and 2) and 354123450000000106 (lines 3 and 4), both type OE
	REQUIRE(d.packages.size() == 2);
	CHECK(d.packages[0].id == "340123450000000014");
	CHECK(d.packages[0].type_code == "OE");
	CHECK(d.packages[0].level_code == "THU");
	CHECK(d.packages[0].depth == "1");
	CHECK(d.packages[0].level == "outer");
	CHECK(d.packages[0].ssccs == Strs {"340123450000000014"});
	CHECK(d.packages[0].gross_weight == "10.00"); // MeasurementDimension AAB of the first THU element (the second says 7.00)
	CHECK(d.packages[0].gross_weight_unit == "KGM");
	CHECK(d.packages[1].id == "354123450000000106");
	CHECK(d.packages[1].ssccs == Strs {"354123450000000106"});
	// DeliveredQuantity unitCode="EA": 10, 23, 500, 12
	REQUIRE(d.lines.size() == 4);
	const char *quantities[] = {"10", "23", "500", "12"};
	for (size_t i = 0; i < 4; i++) {
		CHECK(d.lines[i].id == std::to_string(i + 1));
		CHECK(d.lines[i].quantity == quantities[i]);
		CHECK(d.lines[i].unit == "EA");
		CHECK(d.lines[i].unit_source == "EA");
		CHECK(d.lines[i].order_reference == "4321");
		CHECK(d.lines[i].order_line_id == std::to_string(i + 1));
		CHECK(d.lines[i].package_id == d.packages[i < 2 ? 0 : 1].id);
		CHECK(d.lines[i].ssccs == d.packages[i < 2 ? 0 : 1].ssccs);
		CHECK(d.lines[i].package_path == Strs {d.packages[i < 2 ? 0 : 1].id});
	}
	CHECK(d.lines[0].item.name == "Wondercure medicare kit");
	CHECK(d.lines[0].item.standard_id.scheme == "0160");
	CHECK(d.lines[0].item.standard_id.id == "05702938473625");
	// ItemInstance: SerialID 1234567, LotNumberID 898A123, ExpiryDate 2021-07-01
	REQUIRE(d.lines[0].instances.size() == 1);
	CHECK(d.lines[0].instances[0].serial == "1234567");
	CHECK(d.lines[0].instances[0].lot == "898A123");
	CHECK(d.lines[0].instances[0].expiry_date == "2021-07-01");
	CHECK(d.lines[3].instances.empty());
	// 34012345000000001 + check digit 4: the digit should be 7
	CHECK(Find(w, "map.value", "340123450000000014") != nullptr);
	CHECK(Find(w, "map.value", "354123450000000106") == nullptr); // valid
	CheckPackageTree(d);
}

TEST_CASE("UBL DespatchAdvice UC5: one THU id with two type codes is one package; tracking, mode and carrier", "[despatch][ubl]") {
	DespatchAdvice d;
	std::vector<Diagnostic> w;
	if (!MapPeppol("DespatchAdvice-BIS3_UseCase5.xml", d, w)) {
		SUCCEED("external fixture missing");
		return;
	}
	// THU 173111000000000013 under lines 1 (BX) and 2 (PA); 3A: ...020; 3B: ...037; 4: ...044
	Strs ids;
	for (auto &p : d.packages) {
		ids.push_back(p.id);
	}
	CHECK(ids == Strs {"173111000000000013", "173111000000000020", "173111000000000037", "173111000000000044"});
	REQUIRE(d.packages.size() == 4);
	CHECK(d.packages[0].type_code == "BX"); // the first element wins
	REQUIRE(d.lines.size() == 5);
	CHECK(d.lines[2].id == "3A");
	CHECK(d.lines[2].quantity == "3.0");
	CHECK(d.lines[2].unit == "KGM");
	CHECK(d.lines[2].package_id == "173111000000000020");
	CHECK(d.lines[3].id == "3B");
	CHECK(d.lines[3].quantity == "0.975");
	// Delivery/TrackingID, ShipmentStage/TransportModeCode, CarrierParty
	CHECK(d.shipment.tracking_id == "1178298510DK");
	CHECK(d.shipment.transport_mode == "2");
	CHECK(d.shipment.carrier_name == "Danske post");
	CHECK(d.shipment.carrier_id == "5541277710");
	// the sum over the lines of the first article equals the source: 23 + 6
	CheckPackageTree(d);
}

TEST_CASE("UBL DespatchAdvice: a line with two THUs keeps its quantity once", "[despatch][ubl]") {
	const std::string xml =
	    "<?xml version=\"1.0\"?><DespatchAdvice xmlns=\"urn:oasis:names:specification:ubl:schema:xsd:DespatchAdvice-2\" "
	    "xmlns:cac=\"urn:oasis:names:specification:ubl:schema:xsd:CommonAggregateComponents-2\" "
	    "xmlns:cbc=\"urn:oasis:names:specification:ubl:schema:xsd:CommonBasicComponents-2\">"
	    "<cbc:ID>X1</cbc:ID><cbc:IssueDate>2026-01-02</cbc:IssueDate>"
	    "<cac:DespatchLine><cbc:ID>1</cbc:ID><cbc:DeliveredQuantity unitCode=\"C62\">10</cbc:DeliveredQuantity>"
	    "<cac:Item><cbc:Name>N</cbc:Name><cac:BuyersItemIdentification><cbc:ID>ART</cbc:ID></cac:BuyersItemIdentification></cac:Item>"
	    "<cac:Shipment><cbc:ID>NA</cbc:ID>"
	    "<cac:TransportHandlingUnit><cbc:ID>340123456789012340</cbc:ID></cac:TransportHandlingUnit>"
	    "<cac:TransportHandlingUnit><cbc:ID>PALLET-2</cbc:ID></cac:TransportHandlingUnit></cac:Shipment></cac:DespatchLine>"
	    "<cac:DespatchLine><cbc:ID>2</cbc:ID><cbc:DeliveredQuantity unitCode=\"C62\">4</cbc:DeliveredQuantity>"
	    "<cac:Item><cbc:Name>M</cbc:Name><cac:BuyersItemIdentification><cbc:ID>ART2</cbc:ID></cac:BuyersItemIdentification></cac:Item>"
	    "<cac:Shipment><cbc:ID>NA</cbc:ID><cac:TransportHandlingUnit/></cac:Shipment></cac:DespatchLine>"
	    "</DespatchAdvice>";
	ParseContext ctx;
	auto doc = ParseXml(ByteView(xml), ctx);
	std::vector<Diagnostic> w;
	auto d = MapUblDespatchAdvice(doc, w);
	REQUIRE(d.lines.size() == 2);
	CHECK(d.lines[0].quantity == "10"); // once
	CHECK(d.lines[0].package_id.empty());
	CHECK(d.lines[0].package_ids == Strs {"340123456789012340", "PALLET-2"});
	CHECK(Sum(d, "ART") == 10);
	CHECK(Find(w, "map.value", "10") != nullptr);
	// a THU without an ID is THU1; PALLET-2 is no SSCC and stays a mark
	REQUIRE(d.packages.size() == 3);
	CHECK(d.packages[2].id == "THU1");
	CHECK(d.lines[1].package_id == "THU1");
	CHECK(d.packages[0].ssccs == Strs {"340123456789012340"});
	REQUIRE(d.packages[1].other_marks.size() == 1);
	CHECK(d.packages[1].other_marks[0].id == "PALLET-2");
}

TEST_CASE("UBL ActualPackage ids that repeat in another THU are qualified, never merged (crew F11)", "[despatch][ubl]") {
	auto thu = [](const std::string &id) {
		return "<cac:TransportHandlingUnit><cbc:ID>" + id +
		       "</cbc:ID><cac:ActualPackage><cbc:ID>1</cbc:ID><cac:ContainedPackage><cbc:ID>9</cbc:ID>"
		       "</cac:ContainedPackage></cac:ActualPackage></cac:TransportHandlingUnit>";
	};
	auto line = [&](const std::string &n, const std::string &t) {
		return "<cac:DespatchLine><cbc:ID>" + n + "</cbc:ID><cbc:DeliveredQuantity unitCode=\"C62\">1</cbc:DeliveredQuantity>"
		       "<cac:Item><cbc:Name>N</cbc:Name></cac:Item><cac:Shipment><cbc:ID>NA</cbc:ID>" + thu(t) +
		       "</cac:Shipment></cac:DespatchLine>";
	};
	const std::string xml =
	    "<?xml version=\"1.0\"?><DespatchAdvice xmlns=\"urn:oasis:names:specification:ubl:schema:xsd:DespatchAdvice-2\" "
	    "xmlns:cac=\"urn:oasis:names:specification:ubl:schema:xsd:CommonAggregateComponents-2\" "
	    "xmlns:cbc=\"urn:oasis:names:specification:ubl:schema:xsd:CommonBasicComponents-2\">"
	    "<cbc:ID>X2</cbc:ID><cbc:IssueDate>2026-01-02</cbc:IssueDate>" + line("1", "T1") + line("2", "T2") + "</DespatchAdvice>";
	ParseContext ctx;
	auto doc = ParseXml(ByteView(xml), ctx);
	std::vector<Diagnostic> w;
	auto d = MapUblDespatchAdvice(doc, w);
	std::vector<std::string> ids, parents;
	for (auto &p : d.packages) {
		ids.push_back(p.id);
		parents.push_back(p.parent_id);
	}
	CHECK(ids == Strs {"T1", "1", "9", "T2", "T2/1", "T2/1/9"});
	CHECK(parents == Strs {"", "T1", "1", "", "T2", "T2/1"});
	CHECK(Find(w, "map.value", "T2/1") != nullptr);
	CheckPackageTree(d);
}

TEST_CASE("DESADV DTM 137 with format 102 has a date and no time (crew F4)", "[despatch][edifact]") {
	// ediflow: DTM+137:20260503:102
	auto r = MapFile("ediflow/desadv.edi", false);
	REQUIRE(r.advices.size() == 1);
	CHECK(r.advices[0].issue_date == "2026-05-03");
	CHECK(r.advices[0].issue_time.empty());
}

TEST_CASE("Every EDI and UBL ASN keeps the sum of its quantities", "[despatch]") {
	auto sum = [](const DespatchAdvice &d) {
		double s = 0;
		for (auto &l : d.lines) {
			s += std::stod(l.quantity);
		}
		return s;
	};
	auto a = MapFile("lailarallc/856_clean.edi", true);
	auto b = MapFile("lailarallc/856_pallet_only_sscc.x12", true);
	auto c = MapFile("apiome/03-typical-desadv-d01b.edi", false);
	auto e = MapFile("ediflow/desadv.edi", false);
	REQUIRE(a.advices.size() == 1);
	REQUIRE(b.advices.size() == 1);
	REQUIRE(c.advices.size() == 1);
	REQUIRE(e.advices.size() == 1);
	CHECK(sum(a.advices[0]) == 156);
	CHECK(sum(b.advices[0]) == 156);
	CHECK(sum(c.advices[0]) == 150);
	CHECK(sum(e.advices[0]) == 150);
}

TEST_CASE("856 hostile: many lots over many packs are not repeated on every line", "[despatch][x12][hostile]") {
	// one item with 400 lots (CLD / REF*LT) above 300 packs of one piece: 120 000 instances if repeated
	std::string s = "ISA*00*          *00*          *ZZ*S              *ZZ*R              *260101*0000*U*00501*000000001*0*P*>~"
	                "GS*SH*S*R*20260101*0000*1*X*005010~ST*856*0001~BSN*00*N1*20260101*0000~HL*1**S~HL*2*1*I~SN1**300*EA~";
	for (int i = 0; i < 400; i++) {
		s += "CLD*1*1~REF*LT*LOT" + std::to_string(i) + "~";
	}
	for (int i = 0; i < 300; i++) {
		s += "HL*" + std::to_string(i + 3) + "*2*P~SN1**1*EA~";
	}
	s += "SE*1406*0001~GE*1*1~IEA*1*000000001~";
	auto r = MapBytes(s, true);
	REQUIRE(r.advices.size() == 1);
	REQUIRE(r.advices[0].lines.size() == 300);
	for (auto &line : r.advices[0].lines) {
		CHECK(line.instances.empty());
	}
	CHECK(Find(r.warnings[0], "map.value", "too many lots") != nullptr);
}

TEST_CASE("856 hostile: many items with many lots over many packs share one budget", "[despatch][x12][hostile]") {
	// 20 items, each with 316 lots (CLD / REF*LT) above 316 packs: 99 856 instances each, two million in all
	std::string s = "ISA*00*          *00*          *ZZ*S              *ZZ*R              *260101*0000*U*00501*000000001*0*P*>~"
	                "GS*SH*S*R*20260101*0000*1*X*005010~ST*856*0001~BSN*00*N1*20260101*0000~HL*1**S~";
	int hl = 1;
	for (int item = 0; item < 20; item++) {
		const int at = ++hl;
		s += "HL*" + std::to_string(at) + "*1*I~LIN**VP*A~";
		for (int i = 0; i < 316; i++) {
			s += "CLD*1*1~REF*LT*LOT" + std::to_string(i) + "~";
		}
		for (int i = 0; i < 316; i++) {
			s += "HL*" + std::to_string(++hl) + "*" + std::to_string(at) + "*P~SN1**1*EA~";
		}
	}
	s += "SE*1*0001~GE*1*1~IEA*1*000000001~";
	auto r = MapBytes(s, true);
	REQUIRE(r.advices.size() == 1);
	REQUIRE(r.advices[0].lines.size() == 20 * 316);
	size_t instances = 0;
	for (auto &line : r.advices[0].lines) {
		instances += line.instances.size();
	}
	CHECK(instances <= 100000);
	CHECK(instances >= 99856); // the first item's still are on its lines
	size_t said = 0;
	for (auto &w : r.warnings[0]) {
		said += w.message.find("too many lots") != std::string::npos;
	}
	CHECK(said == 1);
}

TEST_CASE("DESADV hostile: many dates of a line and many labels stay linear", "[despatch][edifact][hostile]") {
	const int n = 20000;
	std::vector<std::string> segments {"BGM+351+DN-1+9", "CPS+1", "LIN+1++A:EN"};
	segments.insert(segments.end(), n, "DTM+36:20270101:102");
	for (int i = 0; i < n; i++) {
		segments.push_back("PCI+33E");
		segments.push_back("GIN+BX+L" + std::to_string(i));
	}
	auto bytes = Desadv(segments);
	auto t0 = std::chrono::steady_clock::now();
	auto r = MapBytes(bytes, false);
	CHECK(edi_test::Seconds(t0) < edi_test::Budget(3.0));
	REQUIRE(r.advices.size() == 1);
	REQUIRE(r.advices[0].lines.size() == 1);
	auto &instances = r.advices[0].lines[0].instances;
	REQUIRE(instances.size() == static_cast<size_t>(n));
	CHECK(instances.back().lot == "L19999");
	CHECK(instances.back().expiry_date == "2027-01-01");
}

TEST_CASE("DESADV hostile: a very long lot is not copied to every serial", "[despatch][edifact][hostile]") {
	std::vector<std::string> segments {"BGM+351+DN-1+9", "CPS+1", "LIN+1++A:EN", "GIN+BX+" + std::string(10000, 'L')};
	for (int i = 0; i < 2000; i++) {
		segments.push_back("GIN+BN+S" + std::to_string(i));
	}
	auto r = MapBytes(Desadv(segments), false);
	REQUIRE(r.advices.size() == 1);
	auto &instances = r.advices[0].lines[0].instances;
	REQUIRE(instances.size() == 2000);
	CHECK(instances.front().lot.size() == 10000); // the serial that joined it
	CHECK(instances.back().lot.empty());
}

// ---- the instance rule (ADR 0012): lots, serials and their dates -----------------------------------------------------

namespace {

//! A case of the rule in short form. L1 is a lot, S1 a serial (L1+L2 both in one GIN), D1 and D2 expiry dates (2027,
//! 2028), B1 a best before date (2029), `|` starts a PCI. In an 856 `C` starts a CLD loop and LIN:L1 puts the lot in LIN.
//! `rows` are the instances expected, `lost` the GIN, REF and DTM that are not carried.
struct InstanceCase {
	const char *message, *rows, *lost;
};

std::vector<std::string> Words(const std::string &text) {
	std::istringstream in(text);
	std::vector<std::string> out;
	for (std::string w; in >> w;) {
		out.push_back(w);
	}
	return out;
}

std::string DateOf(const std::string &name) {
	return name == "D1" ? "20270101" : name == "D2" ? "20280101" : "20290101";
}

std::string Short(const std::string &iso) {
	return iso == "2027-01-01" ? "D1" : iso == "2028-01-01" ? "D2" : iso == "2029-01-01" ? "B1" : iso;
}

std::string Rows(const std::vector<ItemInstance> &instances) {
	std::string out;
	for (auto &x : instances) {
		std::string row;
		for (auto &v : {x.lot, x.serial, Short(x.expiry_date), Short(x.best_before_date)}) {
			if (!v.empty()) {
				row += (row.empty() ? "" : ",") + v;
			}
		}
		out += "(" + row + ")";
	}
	return out;
}

//! The not-carried findings for identifiers and dates, "DTM+36 (2×)" and the like, in the order of the warnings.
std::string Lost(const std::vector<Diagnostic> &warnings) {
	std::string out;
	for (auto &w : warnings) {
		auto key = w.message.substr(0, w.message.find(" has no place"));
		if (w.rule == "map.not_carried" &&
		    (key.rfind("GIN", 0) == 0 || key.rfind("REF", 0) == 0 || key.rfind("DTM", 0) == 0)) {
			out += (out.empty() ? "" : "; ") + key;
		}
	}
	return out;
}

std::string DesadvLine(const std::string &message) {
	std::vector<std::string> segments {"BGM+351+DN-1+9", "CPS+1", "LIN+1++A:EN"};
	for (auto &w : Words(message)) {
		if (w == "|") {
			segments.push_back("PCI+33E");
		} else if (w[0] == 'D' || w[0] == 'B') {
			segments.push_back(std::string("DTM+") + (w[0] == 'D' ? "36" : "361") + ":" + DateOf(w) + ":102");
		} else {
			std::string gin = std::string("GIN+") + (w[0] == 'L' ? "BX" : "BN") + "+" + w;
			segments.push_back(gin);
		}
	}
	return Desadv(segments);
}

std::string Ship856(const std::string &body) {
	return "ISA*00*          *00*          *ZZ*S              *ZZ*R              *260101*0000*U*00401*000000001*0*P*>~"
	       "GS*SH*S*R*20260101*0000*1*X*004010~ST*856*0001~BSN*00*N1*20260101*0000~HL*1**S~" +
	       body + "SE*1*0001~GE*1*1~IEA*1*000000001~";
}

std::string Item856(const std::string &message) {
	std::string lin = "LIN*1*VP*A", rest;
	for (auto &w : Words(message)) {
		if (w.rfind("LIN:", 0) == 0) {
			lin += "*LT*" + w.substr(4);
		} else if (w == "C") {
			rest += "CLD*1*5*CTN~";
		} else if (w[0] == 'D') {
			rest += "DTM*036*" + DateOf(w) + "~";
		} else {
			rest += "REF*LT*" + w + "~";
		}
	}
	return Ship856("HL*2*1*I~" + lin + "~SN1**10*EA~" + rest);
}

void CheckCases(const std::vector<InstanceCase> &cases, bool x12) {
	for (auto &c : cases) {
		INFO(c.message);
		auto r = MapBytes(x12 ? Item856(c.message) : DesadvLine(c.message), x12);
		REQUIRE(r.advices.size() == 1);
		REQUIRE(r.advices[0].lines.size() == 1);
		CHECK(Rows(r.advices[0].lines[0].instances) == c.rows);
		CHECK(Lost(r.warnings[0]) == c.lost);
	}
}

} // namespace

TEST_CASE("Instance rule, step 1: the units of a place", "[despatch][instances]") {
	CheckCases(
	    {
	        {"L1 S1 S2", "(L1,S1)(L1,S2)", ""},
	        {"S1 L1 S2 L2", "(L1,S1)(L2,S2)", ""},
	        {"L1 S1 L2 S2", "(L1,S1)(L2,S2)", ""},
	        {"| S1 L1 S2 L2", "(L1,S1)(L2,S2)", ""},
	        {"L1 L2 S1 S2", "(L1)(L2)(S1)(S2)", ""},
	        {"S1 S2 L1 L2", "(S1)(S2)(L1)(L2)", ""},
	        {"L1+L2 S1+S2", "(L1)(L2)(S1)(S2)", ""},
	        {"L1 D1 L2 S1 S2", "(L1,D1)(L2)(S1)(S2)", ""},
	        {"S1+S2 L1", "(L1,S1)(L1,S2)", ""},
	        {"L1 L1 S1 L1", "(L1,S1)", ""},
	        {"L1 S1 S1 S2", "(L1,S1)(L1,S2)", ""},
	        {"L1 L2 S1", "(L1)(L2)(S1)", ""},
	        {"S1 L1 L2", "(S1)(L1)(L2)", ""},
	        {"L1+L2 S1", "(L1)(L2)(S1)", ""},
	        {"S1 L1+L2", "(S1)(L1)(L2)", ""},
	        {"S1 S2 L1 S3 S4 L2", "(L1,S1)(L1,S2)(L2,S3)(L2,S4)", ""},
	        {"| S1 S2 L1 | S3 S4 L2", "(L1,S1)(L1,S2)(L2,S3)(L2,S4)", ""},
	        {"| S1+S2 L1 | S3+S4 L2", "(L1,S1)(L1,S2)(L2,S3)(L2,S4)", ""},
	        {"| S1 S2 L1 S3 S4 L2", "(L1,S1)(L1,S2)(L2,S3)(L2,S4)", ""},
	        {"S1 L1 S2", "(L1,S1)(L1,S2)", ""},
	    },
	    false);
}

TEST_CASE("Instance rule, step 2: the dates of a place with units", "[despatch][instances]") {
	CheckCases(
	    {
	        {"L1 D1 L2 D2", "(L1,D1)(L2,D2)", ""},
	        {"D1 L1 D2 L2", "(L1,D1)(L2,D2)", ""},
	        {"| D1 L1 D2 L2", "(L1,D1)(L2,D2)", ""},
	        {"L1 L2 D1", "(L1,D1)(L2,D1)", ""},
	        {"L1 L2 D1 D2", "(L1)(L2)", "DTM+36 (2×)"},
	        {"D1 D2 L1", "(L1)", "DTM+36 (2×)"},
	        {"L1 D1 D2", "(L1)", "DTM+36 (2×)"},
	        {"L1 D1 D1 L2 D2", "(L1,D1)(L2,D2)", ""},
	        {"L1 D1 L2 D1 L3 D2", "(L1,D1)(L2,D1)(L3,D2)", ""},
	        {"L1 B1 L2 D1", "(L1,D1,B1)(L2,D1)", ""},
	        {"L1 D1 L2", "(L1,D1)(L2)", ""},
	        {"D1 L1 L2", "(L1,D1)(L2,D1)", ""},
	        {"D1 L1 L2 D1", "(L1,D1)(L2,D1)", ""},
	        {"L1 D1 S1 S2", "(L1,S1,D1)(L1,S2,D1)", ""},
	        {"L1 S1 D1 L2 S2", "(L1,S1,D1)(L2,S2)", ""},
	        {"L1 D1 B1", "(L1,D1,B1)", ""},
	        // one date, repeated: a copy without a number of its own says nothing against the others
	        {"D1 L1 D1 L2 D1", "(L1,D1)(L2,D1)", ""},
	        {"D1 L1 D2 L2 D1", "(L1)(L2)", "DTM+36 (3×)"},
	        // two lots next to a serial: a date between them is not the serial's
	        {"S1 L1 D1 L2 D2", "(S1)(L1,D1)(L2,D2)", ""},
	        {"S1 L1 D1 L2", "(S1)(L1,D1)(L2)", ""},
	        {"S1 D1 L1 L2 D2", "(S1,D1)(L1,D2)(L2,D2)", ""},
	        {"S1 L1 D1 L2 D1", "(S1,D1)(L1,D1)(L2,D1)", ""},
	        {"S1 L1 L2 D1", "(S1,D1)(L1,D1)(L2,D1)", ""},
	        {"L1 D1 L2 D1 S1", "(L1,D1)(L2,D1)(S1,D1)", ""},
	        {"S1 D1 L1 L2 S2", "(S1,D1)(L1)(L2)(S2)", ""},
	        {"S1 L1 D1 B1 L2 D2 B1", "(S1,B1)(L1,D1,B1)(L2,D2,B1)", ""},
	        // a serial's own date says nothing about another serial, nor about the lots
	        {"S1 D2 L1 D1 L2 D1 S2", "(S1,D2)(L1,D1)(L2,D1)(S2,D1)", ""},
	        {"S1 D2 S2 L1 D1 L2 D1", "(S1,D2)(S2,D1)(L1,D1)(L2,D1)", ""},
	        {"S1 L1 D1 L2 D1 S2 D2", "(S1,D1)(L1,D1)(L2,D1)(S2,D2)", ""},
	        {"S1 L1 L2 D1 L1", "(S1,D1)(L1,D1)(L2,D1)", ""},
	        {"L1 L2 D1 S1 L1", "(L1,D1)(L2,D1)(S1,D1)", ""},
	        // a lot named again after a date shares the next one with the serial
	        {"L2 L1 D2 L1 S1 D1", "(L2,D2)(L1,D1)(S1)", ""},
	        {"D2 L2 L1 D1 L1 S1", "(L2,D2)(L1,D1)(S1)", ""},
	    },
	    false);
}

TEST_CASE("Instance rule, step 3: one line from its places", "[despatch][instances]") {
	CheckCases(
	    {
	        {"L1 | S1 | S2", "(L1,S1)(L1,S2)", ""},
	        {"S1 | L1", "(L1,S1)", ""},
	        {"L1 | L2 D1", "(L1)(L2,D1)", ""},
	        {"L1 | D1 L2", "(L1)(L2,D1)", ""},
	        {"L1 | D1 L1", "(L1,D1)", ""},
	        {"S1 S2 | L1 | L1", "(L1,S1)(L1,S2)", ""},
	        {"L1 S1 L2 | L2 S2", "(L1,S1)(L2,S2)", ""},
	        {"L1 | L1 S1 L1 S2", "(L1,S1)(L1,S2)", ""},
	        {"L1 D1 | L1 S1", "(L1,S1,D1)", ""},
	        {"S1 D1 | L1 S1", "(L1,S1,D1)", ""},
	        {"L1 | L2 | S1", "(L1)(L2)(S1)", ""},
	        {"D1 L1 | D2 L1", "(L1,D2)", "DTM+36"},
	        // the line's only lot may stand in another place than its serials and their one date
	        {"L1 | S1 D1 S2", "(L1,S1,D1)(L1,S2,D1)", ""},
	        {"S1 D1 S2 | L1", "(L1,S1,D1)(L1,S2,D1)", ""},
	        {"L1 | S1 D1 S2 | D2", "(L1,S1,D1)(L1,S2,D1)", "DTM+36"},
	        {"L1 | S1 D1 S2 | S3 D2", "(L1,S1,D1)(L1,S2)(L1,S3,D2)", ""},
	        {"L1 | L2 | S1 D1 S2", "(L1)(L2)(S1,D1)(S2)", ""},
	        {"L1 | S1 B1 S2", "(L1,S1,B1)(L1,S2,B1)", ""},
	        // the line's date does not fill a serial that is of one of two lots with dates of their own
	        {"D2 | S1 L1 D2 L2 D1", "(S1)(L1,D2)(L2,D1)", ""},
	        {"B1 | S1 L1 D2 L2 D1", "(S1,B1)(L1,D2,B1)(L2,D1,B1)", ""},
	        // the final dates of the lots next to it decide, also when another place or the line gives them
	        {"S1 L1 L2 D1 | L2 D2", "(S1)(L1,D1)(L2,D2)", ""},
	        {"S1 L1 L2 D1 | L1 D2", "(S1)(L1,D2)(L2,D1)", ""},
	        {"S1 L1 L2 B1 | L2 D2", "(S1,B1)(L1,B1)(L2,D2,B1)", ""},
	        {"D1 | S1 L1 L2 | L1 D2", "(S1)(L1,D2)(L2,D1)", ""},
	        {"S1 L1 L2 | L1 D1 | L2 D2", "(S1)(L1,D1)(L2,D2)", ""},
	        {"S1 L1 L2 | L1 D1 | L2 D1", "(S1,D1)(L1,D1)(L2,D1)", ""},
	        {"D1 | S1 L1 D1 L2", "(S1,D1)(L1,D1)(L2,D1)", ""},
	        {"S1 L1 D1 L2 | L2 D1", "(S1,D1)(L1,D1)(L2,D1)", ""},
	        {"D1 | S1 | S1 L1 D2 L2 D1", "(S1)(L1,D2)(L2,D1)", ""},
	        {"S1 L1 L2 D1 | S1 L3 L4 D2", "(S1)(L1,D1)(L2,D1)(L3,D2)(L4,D2)", ""},
	        {"S1 L1 L2 D1 | S1 L3 L4 D1", "(S1,D1)(L1,D1)(L2,D1)(L3,D1)(L4,D1)", ""},
	        {"S1 L1 L2 D1 | L3 D2", "(S1,D1)(L1,D1)(L2,D1)(L3,D2)", ""}, // L3 stands elsewhere
	        // the pairs of a lot have other dates than the lot itself: no telling which one is the unclear serial's
	        {"S1 L1 L2 D1 | L1 S2 D2 | L2 S3 D2", "(S1)(L1,S2,D2)(L2,S3,D2)", "DTM+36"},
	        {"S1 L1 L2 D1 | L1 S2 | L2 S3", "(S1,D1)(L1,S2,D1)(L2,S3,D1)", ""},
	        {"S1 L1 L2 | L1 S2 D2 | L2 S3 D2", "(S1,D2)(L1,S2,D2)(L2,S3,D2)", ""},
	        {"S1 L1 D1 L2 D2 | L1 S1", "(L2,D2)(L1,S1,D1)", ""},
	        {"S1 D1 L1 D1 L2 D1 | L2 D2", "(S1,D1)(L1,D1)(L2,D2)", ""},
	    },
	    false);
}

TEST_CASE("DESADV hostile: many serials next to many lots under many labels stay linear",
          "[despatch][edifact][hostile][instances]") {
	std::vector<std::string> segments {"BGM+351+DN-1+9", "CPS+1", "LIN+1++A:EN"};
	const int n = 20000;
	for (int i = 0; i < n; i++) {
		auto k = std::to_string(i);
		// every label: one serial that all share, one of its own, two lots, the first of all labels
		segments.push_back("PCI+33E");
		segments.push_back("GIN+BN+S+S" + k);
		segments.push_back("GIN+BX+L+L" + k);
		segments.push_back("DTM+36:20270101:102");
	}
	auto r = MapBytes(Desadv(segments), false); // quadratic time would not end here
	REQUIRE(r.advices.size() == 1);
	auto &rows = r.advices[0].lines[0].instances;
	REQUIRE(rows.size() == size_t(2 * n + 2));
	CHECK(std::all_of(rows.begin(), rows.end(), [](const ItemInstance &x) { return x.expiry_date == "2027-01-01"; }));
}

TEST_CASE("Instance rule: a serial next to several dated lots has no date, and one warning says so",
          "[despatch][instances]") {
	auto warned = [](const std::string &message) {
		auto r = MapBytes(DesadvLine(message), false);
		int n = 0;
		for (auto &w : r.warnings[0]) {
			n += w.rule == "map.value" && w.message.find("next to several lots") != std::string::npos;
		}
		return n;
	};
	CHECK(warned("S1 L1 D1 L2 D2") == 1);
	CHECK(warned("S1 S2 L1 D1 L2 D2") == 1);
	CHECK(warned("L1 D1 L2 S1") == 1);
	CHECK(warned("S1 L1 L2 D1") == 0);
	CHECK(warned("S1 L1 L2") == 0);
	CHECK(warned("S1 L1 D1 S2 L2 D2") == 0);
	CHECK(warned("D2 | S1 L1 D2 L2 D1") == 1);
	CHECK(warned("L1 L2 D1 S1 D2 S2") == 0); // both lots have the date that S2 then has
	CHECK(warned("S1 D1 L1 L2 S2") == 0); // no lot has a date
	CHECK(warned("S1 D1 S2 L1 L2") == 0);
	CHECK(warned("L1 D1 L2 D1 S1") == 0);
	CHECK(warned("S1 L1 L2 D1 | L2 D2") == 1);
	CHECK(warned("D1 | S1 L1 L2 | L1 D2") == 1);
	CHECK(warned("S1 L1 L2 | L1 D1 | L2 D2") == 1);
	CHECK(warned("S1 L1 L2 D1 | L1 S2 D2 | L2 S3 D2") == 1);
	CHECK(warned("S1 L1 D1 L2 D2 | L1 S1") == 0);
	CHECK(warned("D1 | S1 L1 D1 L2") == 0);
	CHECK(warned("S1 D2 L1 D1 L2 D1 S2") == 0);
	CHECK(warned("S1 L1 D1 L2 D2 | S1 D2") == 0); // the label says it
}

TEST_CASE("Instance rule, step 4: dates without units", "[despatch][instances]") {
	CheckCases(
	    {
	        {"| L1 | L1 | D1", "(L1,D1)", ""},
	        {"L1 | L1 | D1", "(L1,D1)", ""},
	        {"D1 | L1 | D2", "(L1,D1)", "DTM+36"},
	        {"D1 | L1 | L2", "(L1,D1)(L2,D1)", ""},
	        {"D1 D2 | L1", "(L1)", "DTM+36 (2×)"},
	        {"| D1 L1 | D2", "(L1,D1)", "DTM+36"},
	        {"| L1 | L2 | D1", "(L1)(L2)", "DTM+36"},
	        {"| L1 | D1 D2", "(L1)", "DTM+36 (2×)"},
	        {"| L1 | B1 | D1", "(L1,D1,B1)", ""},
	        {"D1", "(D1)", ""},
	        {"D1 D2", "(D2)", "DTM+36"},
	        {"| D1", "(D1)", ""},
	        {"L1 S1 S2 | D1", "(L1,S1,D1)(L1,S2,D1)", ""},
	        {"L1 S1+S2 | D1 | D1", "(L1,S1,D1)(L1,S2,D1)", ""},
	        {"L1 S1 | L2 | D1", "(L1,S1)(L2)", "DTM+36"},
	        {"S1 S2 | D1", "(S1)(S2)", "DTM+36"},
	        {"L1 | D1 | D2", "(L1)", "DTM+36 (2×)"},
	        {"| D1 | L1 | D2 | L2", "(L1)(L2)", "DTM+36 (2×)"},
	        {"D1 | D2", "(D1)", "DTM+36"},
	        {"| D1 | D2 B1", "(D2,B1)", "DTM+36"},
	    },
	    false);
}

TEST_CASE("Instance rule: an 856 item with its CLD loops is one place", "[despatch][instances]") {
	CheckCases(
	    {
	        {"C L1 D1 C L2 D2", "(L1,D1)(L2,D2)", ""},
	        {"L1 D1 L2 D2", "(L1,D1)(L2,D2)", ""},
	        {"L1 C L2", "(L1)(L2)", ""},
	        {"LIN:L3 L3", "(L3)", ""},
	        {"LIN:L5 L6", "(L5)(L6)", ""},
	        {"L1 C L1 D1", "(L1,D1)", ""},
	        {"C L1 C L2 D1", "(L1,D1)(L2,D1)", ""}, // by the directory a DTM after the loads is the item's
	        {"C D1 L1 C D2 L2", "(L1,D1)(L2,D2)", ""},
	        {"C D1 L1", "(L1,D1)", ""},
	        {"D2 C D1 L1", "(L1)", "DTM+036 (2×)"},
	        {"D1 C L1 C L2", "(L1,D1)(L2,D1)", ""},
	        {"C L1 D1 C L2", "(L1,D1)(L2)", ""},
	        {"L1 D1 C L2", "(L1,D1)(L2)", ""},
	        {"D1 C L1 D1 C L2 D1", "(L1,D1)(L2,D1)", ""},
	        {"D1", "(D1)", ""},
	    },
	    true);
}

TEST_CASE("Instance rule: only the start of a GIN range is read, and a warning says it", "[despatch][instances]") {
	auto r = MapBytes(Desadv({"BGM+351+DN-1+9", "CPS+1", "LIN+1++A:EN", "GIN+BN+S1:S5+S9"}), false);
	CHECK(Rows(r.advices[0].lines[0].instances) == "(S1)(S9)");
	CHECK(Find(r.warnings[0], "map.value", "start of the range") != nullptr);
}

TEST_CASE("Instance rule: a GIN range of one number loses nothing", "[despatch][instances]") {
	auto r = MapBytes(Desadv({"BGM+351+DN-1+9", "CPS+1", "LIN+1++A:EN", "GIN+BN+S1:S1"}), false);
	CHECK(Rows(r.advices[0].lines[0].instances) == "(S1)");
	CHECK(Find(r.warnings[0], "map.value", "start of the range") == nullptr);
}

TEST_CASE("Instance rule: the line's own segments after a label count in file order", "[despatch][instances]") {
	// IMD closes the PCI, so the GIN and DTM after it are the line's own, and later in the file than the label's
	auto later = MapBytes(Desadv({"BGM+351+DN-1+9", "CPS+1", "LIN+1++A:EN", "PCI+33E", "DTM+36:20270101:102",
	                              "GIN+BX+L1", "IMD+F++:::Product", "GIN+BX+L1", "DTM+36:20280101:102"}),
	                      false);
	CHECK(Rows(later.advices[0].lines[0].instances) == "(L1,D2)");
	CHECK(Lost(later.warnings[0]) == "DTM+36");
	auto order = MapBytes(Desadv({"BGM+351+DN-1+9", "CPS+1", "LIN+1++A:EN", "PCI+33E", "GIN+BX+L1",
	                              "IMD+F++:::Product", "GIN+BX+L2"}),
	                      false);
	CHECK(Rows(order.advices[0].lines[0].instances) == "(L1)(L2)");
}

TEST_CASE("Instance rule: a lot longer than 100 characters is kept and not copied", "[despatch][instances]") {
	const std::string lot(101, 'X');
	auto r = MapBytes(Desadv({"BGM+351+DN-1+9", "CPS+1", "LIN+1++A:EN", "GIN+BX+" + lot, "PCI+33E", "GIN+BN+S1"}),
	                  false);
	CHECK(Rows(r.advices[0].lines[0].instances) == "(" + lot + ")(S1)");
	CHECK(Lost(r.warnings[0]).empty());
}

TEST_CASE("856 hostile: the budget of repeated instances counts their size", "[despatch][x12][hostile]") {
	// 90 lots of 10 000 characters above 1000 packs (900 KB); and one lot of 100 000 characters above 200 packs
	for (auto &shape : {std::make_pair(90, 10000), std::make_pair(1, 100000)}) {
		std::string body = "HL*2*1*I~LIN**VP*A~";
		for (int i = 0; i < shape.first; i++) {
			body += "CLD*1*1~REF*LT*" + std::string(shape.second, 'L') + std::to_string(i) + "~";
		}
		for (int i = 0; i < (shape.first > 1 ? 1000 : 200); i++) {
			body += "HL*" + std::to_string(i + 3) + "*2*P~SN1**1*EA~";
		}
		auto r = MapBytes(Ship856(body), true);
		REQUIRE(r.advices.size() == 1);
		size_t characters = 0;
		for (auto &line : r.advices[0].lines) {
			for (auto &x : line.instances) {
				characters += x.lot.size();
			}
		}
		CHECK(characters <= 100 * 100000);
		CHECK(Find(r.warnings[0], "map.value", "too many lots") != nullptr);
	}
}

TEST_CASE("DESADV hostile: many lots, serials, labels and dates stay linear", "[despatch][edifact][hostile]") {
	const int n = 10000;
	std::vector<std::string> segments {"BGM+351+DN-1+9", "CPS+1", "LIN+1++A:EN"};
	for (int i = 0; i < n; i++) { // a lot with its date each, and a serial without one
		segments.push_back("GIN+BX+L" + std::to_string(i));
		segments.push_back("DTM+36:" + std::to_string(20270101 + i % 28) + ":102");
		segments.push_back("GIN+BN+S" + std::to_string(i));
	}
	for (int i = 0; i < n; i++) { // the same lot in every label, and labels with only a date
		segments.push_back("PCI+33E");
		segments.push_back("GIN+BX+L0");
		segments.push_back("PCI+33E");
		segments.push_back("DTM+361:20290101:102");
	}
	auto bytes = Desadv(segments);
	auto t0 = std::chrono::steady_clock::now();
	auto r = MapBytes(bytes, false);
	CHECK(edi_test::Seconds(t0) < edi_test::Budget(3.0));
	CHECK(r.advices[0].lines[0].instances.size() == static_cast<size_t>(n));
}
