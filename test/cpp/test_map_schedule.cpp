// X12 830 planning schedules (ADR 0008, decisions 13 to 15). Every expected value is read by hand from the file; the
// segment it comes from is quoted next to it.
#include "catch.hpp"
#include "edi_fields.hpp"
#include "edi_map_schedule.hpp"

#include <fstream>
#include <map>
#include <sstream>

using namespace edi;

namespace {

struct Mapped {
	std::vector<DeliverySchedule> docs;
	std::vector<std::vector<Diagnostic>> warnings;
};

Mapped MapFile(const std::string &path) {
	std::ifstream f("test/data/committed/" + path, std::ios::binary);
	REQUIRE(f.good());
	std::stringstream ss;
	ss << f.rdbuf();
	auto bytes = ss.str();
	ParseContext ctx;
	Mapped out;
	for (auto &ic : ParseX12(ByteView(bytes), ctx)) {
		for (auto &m : ic.messages) {
			REQUIRE_FALSE(m.failed);
			out.warnings.emplace_back();
			out.docs.push_back(MapX12Schedule830(ic, m, out.warnings.back()));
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

//! The demand per item, period start and unit, as the done-when query sums it: discrete lines of periods that are
//! neither month nor flexible.
std::map<std::string, long> Demand(const DeliverySchedule &d) {
	std::map<std::string, long> out;
	for (auto &item : d.items) {
		for (auto &l : item.schedule) {
			if (l.quantity_basis == "discrete" && l.period_type != "month" && l.period_type != "flexible") {
				out[item.item.standard_id.id + " " + l.period.start_date + " " + l.unit] += std::stol(l.quantity);
			}
		}
	}
	return out;
}

} // namespace

TEST_CASE("830 pyedi830 forecast: SDQ lines carry the period total, the weekly demand adds up", "[schedule]") {
	auto r = MapFile("pyedi830/test_edi_830_forecast.edi");
	REQUIRE(r.docs.size() == 1);
	auto &d = r.docs[0];
	auto &w = r.warnings[0];
	// BFR*00*107917420230130161236**BB*A*20230129*20230729*20230130
	CHECK(d.schedule_kind == "forecast");
	CHECK(d.purpose_code == "00");
	CHECK(d.number == "107917420230130161236");
	CHECK(d.horizon_start == "2023-01-29");
	CHECK(d.horizon_end == "2023-07-29");
	CHECK(d.issue_date == "2023-01-30");
	CHECK(Find(w, "map.value", "BB") == nullptr); // BFR04 BB is a known X12 code: date_kind 'other' (user decision)
	// N1*BY*LOBLAWS INC.*9*2471916380099; N1*TO*Heartland Sweeteners LLC
	CHECK(d.buyer.name == "LOBLAWS INC.");
	REQUIRE(d.other_parties.size() == 1);
	CHECK(d.other_parties[0].role == "TO");
	CHECK(d.other_parties[0].party.name == "Heartland Sweeteners LLC");
	// LIN**UK*10060383117488 and LIN**UK*10060383103115
	REQUIRE(d.items.size() == 2);
	CHECK(d.items[0].item.standard_id.id == "10060383117488");
	CHECK(d.items[0].item.standard_id.scheme == "0160");
	CHECK(d.items[1].item.standard_id.id == "10060383103115");
	// FST*144 with three SDQ and FST*216 with three SDQ per item: one line per SDQ location, and the total beside it
	REQUIRE(d.items[0].schedule.size() == 6);
	REQUIRE(d.items[1].schedule.size() == 12);
	auto &first = d.items[0].schedule[0]; // FST*144*D*X*20230129*20230204, SDQ*CA*9*2471916380028*72
	CHECK(first.source == "sdq");
	CHECK(first.period_total == "144");
	CHECK(first.quantity == "72");
	CHECK(first.unit == "XCS");
	CHECK(first.unit_source == "CA");
	CHECK(first.location.id.scheme == "9");
	CHECK(first.location.id.id == "2471916380028");
	CHECK(first.commitment == "planning");
	CHECK(first.commitment_code == "D");
	CHECK(first.quantity_basis == "discrete");
	CHECK(first.period.start_date == "2023-01-29");
	CHECK(first.period.end_date == "2023-02-04");
	CHECK(first.period_type == "other"); // FST03 X is no period code
	CHECK(first.period_code == "X");
	auto demand = Demand(d);
	CHECK(demand["10060383117488 2023-01-29 XCS"] == 144);
	CHECK(demand["10060383117488 2023-02-05 XCS"] == 216);
	CHECK(demand["10060383103115 2023-01-29 XCS"] == 175);
	CHECK(demand["10060383103115 2023-02-05 XCS"] == 325);
	CHECK(Find(w, "map.totals") == nullptr); // every SDQ group adds up to its FST01
}

TEST_CASE("830 SDQ mismatch (hand-edited): the lines count, the stated total stays, map.totals says so", "[schedule]") {
	// FST*100*D*X*20230129*20230204 with SDQ*CA*9*2471916380028*40 and SDQ*CA*9*2471916380022*50
	auto r = MapFile("pyedi830/830_sdq_mismatch.x12");
	REQUIRE(r.docs.size() == 1);
	auto &d = r.docs[0];
	REQUIRE(d.items.size() == 1);
	REQUIRE(d.items[0].schedule.size() == 2);
	CHECK(d.items[0].schedule[0].quantity == "40");
	CHECK(d.items[0].schedule[1].quantity == "50");
	CHECK(d.items[0].schedule[0].period_total == "100");
	CHECK(d.items[0].schedule[1].period_total == "100");
	auto *w = Find(r.warnings[0], "map.totals");
	REQUIRE(w != nullptr);
	CHECK(w->message.find("100") != std::string::npos);
	CHECK(w->message.find("90") != std::string::npos);
	CHECK(Demand(d)["10060383117488 2023-01-29 XCS"] == 90);
}

TEST_CASE("830 mixed units (hand-edited): the same week has two units", "[schedule]") {
	// the second SDQ of the first FST*144 uses EA: SDQ*EA*9*2489580680020*0
	auto r = MapFile("pyedi830/830_mixed_units.x12");
	REQUIRE(r.docs.size() == 1);
	REQUIRE(r.docs[0].items.size() == 2);
	REQUIRE(r.docs[0].items[0].schedule.size() == 6);
	auto &line = r.docs[0].items[0].schedule[1];
	CHECK(line.unit == "C62");
	CHECK(line.unit_source == "EA");
	CHECK(r.docs[0].items[0].schedule[0].unit == "XCS");
	auto demand = Demand(r.docs[0]);
	CHECK(demand["10060383117488 2023-01-29 XCS"] == 144);
	CHECK(demand["10060383117488 2023-01-29 C62"] == 0);
}

TEST_CASE("830 stupidedi PS830: FST lines, flexible periods, firm and planning, cumulative shipments", "[schedule]") {
	auto r = MapFile("stupidedi/004010__PS830__pass__1.edi");
	REQUIRE(r.docs.size() == 1);
	auto &d = r.docs[0];
	// BFR*00*0259083902*0259083903*SH*A*20030401*20040331*20030728
	CHECK(d.purpose_code == "00");
	CHECK(d.number == "0259083902");
	CHECK(d.horizon_start == "2003-04-01");
	CHECK(d.horizon_end == "2004-03-31");
	CHECK(d.issue_date == "2003-07-28");
	CHECK(d.buyer.name.find("NISSAN NORTH AMERICA, INC.") != std::string::npos); // N1*BT
	REQUIRE(d.items.size() == 2);
	auto &a = d.items[0];
	REQUIRE(d.items[1].schedule.size() == 1);
	// LIN**BP*2371M5S111RE; UIT*PC>>>LB>>3.25*432.65; PID*F****ENGINE CONTROL MODULE; N1*SF*NMMC/HITACHI AUTOMOTIVE PRODUCT*92*FH0001101
	CHECK(a.item.buyer_item_id == "2371M5S111RE");
	CHECK(a.item.name == "ENGINE CONTROL MODULE");
	CHECK(a.unit == "H87");
	CHECK(a.ship_from.name == "NMMC/HITACHI AUTOMOTIVE PRODUCT");
	// six FST: 3 C, 4 D, 3 D, 4 D, 3 D, 3 D, all F (flexible), 20030401 to 20030812 for the first
	REQUIRE(a.schedule.size() == 6);
	const char *quantities[] = {"3", "4", "3", "4", "3", "3"};
	for (size_t i = 0; i < 6; i++) {
		CHECK(a.schedule[i].source == "fst");
		CHECK(a.schedule[i].quantity == quantities[i]);
		CHECK(a.schedule[i].unit == "H87");
		CHECK(a.schedule[i].unit_source == "PC");
		CHECK(a.schedule[i].period_type == "flexible");
		CHECK(a.schedule[i].period_code == "F");
		CHECK(a.schedule[i].quantity_basis == "discrete");
		CHECK(a.schedule[i].period_total.empty());
	}
	CHECK(a.schedule[0].commitment == "firm");
	CHECK(a.schedule[0].commitment_code == "C");
	CHECK(a.schedule[1].commitment == "planning");
	CHECK(a.schedule[0].period.start_date == "2003-04-01");
	CHECK(a.schedule[0].period.end_date == "2003-08-12");
	CHECK(a.schedule[5].period.end_date == "2004-01-28");
	// SHP*02*24*011*20030821: a cumulative quantity
	CHECK(a.cumulative_quantity == "24");
	CHECK(a.cumulative_since == "2003-08-21");
	CHECK(a.last_receipts.empty());
	// the second LIN: N1*ST*NISSAN SMYRNA*92*NMC18, FST*3*C*F, SHP*02*20*011*20030821
	auto &b = d.items[1];
	CHECK(b.ship_to.name == "NISSAN SMYRNA");
	REQUIRE(b.schedule.size() == 1);
	CHECK(b.schedule[0].quantity == "3");
	CHECK(b.cumulative_quantity == "20");
	// flexible periods stay out of the weekly demand
	CHECK(Demand(d).empty());
}

TEST_CASE("830 roles and ids as described: LIN01 or nothing, other in-LIN roles kept, BFR04 BB is other (crew F9, F14)",
          "[schedule]") {
	// pyedi830: LIN**UK*10060383117488 has no LIN01; BFR04 BB (customer production based) is a known X12 code
	auto r = MapFile("pyedi830/test_edi_830_forecast.edi");
	REQUIRE(r.docs.size() == 1);
	REQUIRE(r.docs[0].items.size() == 2);
	CHECK(r.docs[0].items[0].id.empty());
	CHECK(r.docs[0].items[0].schedule[0].date_kind == "other");
	// the code is kept: date_kind_code
	CHECK(FieldsToJson(DeliveryScheduleFields(), &r.docs[0]).find("\"date_kind_code\":\"BB\"") != std::string::npos);
	CHECK(Find(r.warnings[0], "map.value", "BB") == nullptr);
	// an in-LIN N1 BT is neither ship_to nor ship_from: it is kept in other_parties; an unknown BFR04 still warns
	std::string x830 = "ISA*00*          *00*          *ZZ*S              *ZZ*R              *260101*0000*U*00401*000000001*0*P*>~"
	                   "GS*PS*S*R*20260101*0000*1*X*004010~ST*830*0001~BFR*00*F-1**ZZ*A*20260101*20260131*20260101~"
	                   "LIN*7*BP*A-1~N1*BT*BILL TO CO~FST*5*C*W*20260105*20260111~CTT*1~SE*7*0001~GE*1*1~IEA*1*000000001~";
	ParseContext ctx;
	std::vector<Diagnostic> w;
	DeliverySchedule d;
	for (auto &ic : ParseX12(ByteView(x830), ctx)) {
		for (auto &m : ic.messages) {
			d = MapX12Schedule830(ic, m, w);
		}
	}
	REQUIRE(d.items.size() == 1);
	CHECK(d.items[0].id == "7");
	REQUIRE(d.other_parties.size() == 1);
	CHECK(d.other_parties[0].role == "BT");
	CHECK(d.other_parties[0].party.name == "BILL TO CO");
	CHECK(d.items[0].schedule[0].date_kind.empty());
	CHECK(Find(w, "map.value", "ZZ") != nullptr);
}

TEST_CASE("830 hostile: SDQ sums that disagree with every FST stay within the finding cap (crew F7)", "[schedule][hostile]") {
	// one LIN, 20000 FSTs of 5 whose SDQ says 1: every FST disagrees with its SDQ
	std::string x830 = "ISA*00*          *00*          *ZZ*S              *ZZ*R              *260101*0000*U*00401*000000001*0*P*>~"
	                   "GS*PS*S*R*20260101*0000*1*X*004010~ST*830*0001~BFR*00*F-1**DL*A*20260101*20260131*20260101~"
	                   "LIN*1*BP*A-1~UIT*EA~";
	for (int i = 0; i < 20000; i++) {
		x830 += "FST*5*C*D*20260105~SDQ*EA**L1*1~";
	}
	x830 += "CTT*1~SE*1*0001~GE*1*1~IEA*1*000000001~";
	ParseContext ctx;
	std::vector<Diagnostic> w;
	DeliverySchedule d;
	for (auto &ic : ParseX12(ByteView(x830), ctx)) {
		for (auto &m : ic.messages) {
			d = MapX12Schedule830(ic, m, w);
		}
	}
	REQUIRE(d.items.size() == 1);
	CHECK(Find(w, "map.totals", "add up to 1") != nullptr);
	CHECK(w.size() <= kMaxEdiDiagnostics + 25); // the money exemption is bounded too
}

TEST_CASE("830 SHP 01 receipt keeps the unit as written, like every other unit (crew F15)", "[schedule]") {
	std::string x830 = "ISA*00*          *00*          *ZZ*S              *ZZ*R              *260101*0000*U*00401*000000001*0*P*>~"
	                   "GS*PS*S*R*20260101*0000*1*X*004010~ST*830*0001~BFR*00*F-2**DL*A*20260101*20260131*20260101~"
	                   "LIN*1*BP*A-1~UIT*EA~FST*5*C*D*20260105~SHP*01*7*050*20260103~REF*SI*SHIP-9~CTT*1~SE*9*0001~"
	                   "GE*1*1~IEA*1*000000001~";
	ParseContext ctx;
	std::vector<Diagnostic> w;
	DeliverySchedule d;
	for (auto &ic : ParseX12(ByteView(x830), ctx)) {
		for (auto &m : ic.messages) {
			d = MapX12Schedule830(ic, m, w);
		}
	}
	REQUIRE(d.items.size() == 1);
	auto json = FieldsToJson(DeliveryScheduleFields(), &d);
	CHECK(json.find("\"unit\":\"C62\",\"unit_source\":\"EA\",\"date\":\"2026-01-03\",\"reference\":\"SHIP-9\"") !=
	      std::string::npos);
}

TEST_CASE("Field tables: a child table of another struct is refused when the table is built (crew F15)", "[fields]") {
	// ScheduleItem::item is an Item: the Party table does not describe it
	CHECK_THROWS(FieldsOf<ScheduleItem>().Obj("item", &ScheduleItem::item, PartyFields(), "wrong table"));
	CHECK_NOTHROW(FieldsOf<ScheduleItem>().Obj("item", &ScheduleItem::item, ItemFields(), "right table"));
}
