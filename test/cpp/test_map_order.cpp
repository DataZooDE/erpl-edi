// Orders, order changes and order responses from UBL, EDIFACT ORDERS, X12 850 and 855 (ADR 0008). Every expected value
// is read by hand from the file; the segment or element it comes from is quoted next to it.
#include "catch.hpp"
#include "edi_map_order.hpp"
#include "test_timing.hpp"

#include <chrono>

#include <fstream>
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

template <class T>
struct Mapped {
	std::vector<T> docs;
	std::vector<std::vector<Diagnostic>> warnings;
};

//! Maps every message of the given type in the bytes.
template <class T, class Fn>
Mapped<T> MapType(const std::string &bytes, bool x12, const std::string &type, Fn fn) {
	ParseContext ctx;
	auto interchanges = x12 ? ParseX12(ByteView(bytes), ctx) : ParseEdifact(ByteView(bytes), ctx);
	Mapped<T> out;
	for (auto &ic : interchanges) {
		for (auto &m : ic.messages) {
			REQUIRE_FALSE(m.failed);
			if (m.type != type) {
				continue;
			}
			out.warnings.emplace_back();
			out.docs.push_back(fn(ic, m, out.warnings.back()));
		}
	}
	return out;
}
Mapped<Order> Orders850(const std::string &path) {
	return MapType<Order>(Slurp("test/data/committed/" + path), true, "850", MapX12Order850);
}
Mapped<OrderResponse> Ack855(const std::string &bytes) {
	return MapType<OrderResponse>(bytes, true, "855", MapX12OrderResponse855);
}
Mapped<OrderResponse> Ack855File(const std::string &path) {
	return Ack855(Slurp("test/data/committed/" + path));
}
//! An 855 from segments (after ST): the envelope is fixed; SE count is right.
std::string X855(const std::vector<std::string> &segments) {
	std::string s = "ISA*00*          *00*          *ZZ*S              *ZZ*R              *260101*0000*U*00401*000000001*0*P*>~"
	                "GS*PR*S*R*20260101*0000*1*X*004010~ST*855*0001~";
	for (auto &seg : segments) {
		s += seg + "~";
	}
	s += "SE*" + std::to_string(segments.size() + 2) + "*0001~GE*1*1~IEA*1*000000001~";
	return s;
}

const Diagnostic *Find(const std::vector<Diagnostic> &ws, const std::string &rule, const std::string &in_message = "") {
	for (auto &w : ws) {
		if (w.rule == rule && w.message.find(in_message) != std::string::npos) {
			return &w;
		}
	}
	return nullptr;
}
using Strs = std::vector<std::string>;

const std::string POACC = "test/data/external/peppol-poacc/";

template <class T, class Fn>
bool MapPeppol(const std::string &name, T &out, std::vector<Diagnostic> &warnings, Fn fn) {
	bool found = false;
	auto bytes = Slurp(POACC + name, &found);
	if (!found) {
		return false;
	}
	ParseContext ctx;
	auto doc = ParseXml(ByteView(bytes), ctx);
	out = fn(doc, warnings);
	return true;
}

} // namespace

// ---- code tables (decision 12) --------------------------------------------------------------------------------------

TEST_CASE("Order: status and response words", "[order]") {
	CHECK(LineStatusWord("1") == "added");
	CHECK(LineStatusWord("2") == "deleted");
	CHECK(LineStatusWord("3") == "changed");
	CHECK(LineStatusWord("4") == "unchanged");
	CHECK(LineStatusWord("5") == "accepted");
	CHECK(LineStatusWord("7") == "rejected");
	CHECK(LineStatusWord("6").empty());
	CHECK(ResponseCodeWord("AP") == "accepted");
	CHECK(ResponseCodeWord("RE") == "rejected");
	CHECK(ResponseCodeWord("CA") == "conditionally_accepted");
	CHECK(ResponseCodeWord("AB") == "acknowledged");
	CHECK(ResponseCodeWord("XX").empty());
}

// ---- EDIFACT ORDERS ---------------------------------------------------------------------------------------------------

TEST_CASE("ORDERS staedi C1441747: buyer, seller, line and quantity", "[order][edifact]") {
	auto r = MapType<Order>(Slurp("test/data/committed/staedi/orders-with-group.edi"), false, "ORDERS", MapEdifactOrders);
	REQUIRE(r.docs.size() == 1);
	auto &o = r.docs[0];
	// BGM+220+C1441747; DTM+137:200105022200:203
	CHECK(o.type_code == "220");
	CHECK(o.number == "C1441747");
	CHECK(o.issue_date == "2001-05-02");
	CHECK(o.issue_time == "22:00");
	CHECK(o.envelope.sender.id == "5400110000009"); // UNB+UNOA:3+5400110000009:14+5013546107732:14
	// FTX+PUR+1++THIS IS AN EXAMPLE OF EDIFACT FILE.
	REQUIRE(o.notes.size() == 1);
	CHECK(o.notes[0].subject_code == "PUR");
	CHECK(o.notes[0].text == "THIS IS AN EXAMPLE OF EDIFACT FILE.");
	// NAD+BY+5400110000009::9 and NAD+SU+5013546107732::9+COMPANY ABC
	REQUIRE(o.buyer.ids.size() == 1);
	CHECK(o.buyer.ids[0].scheme == "0088");
	CHECK(o.buyer.ids[0].id == "5400110000009");
	CHECK(o.seller.name == "COMPANY ABC");
	CHECK(o.seller.ids[0].id == "5013546107732");
	// LIN+1++5400111864181:EN; PIA+1+8641800:BP; IMD+C++CU::9:WIDGETS; IMD+F++:::0.7066 EURO; QTY+21:288; PRI+AAA:12.80:CT:AAE
	REQUIRE(o.lines.size() == 1);
	auto &l = o.lines[0];
	CHECK(l.id == "1");
	CHECK(l.item.standard_id.scheme == "0160");
	CHECK(l.item.standard_id.id == "5400111864181");
	CHECK(l.item.buyer_item_id == "8641800");
	CHECK(l.item.name == "WIDGETS");
	CHECK(l.item.description == "0.7066 EURO");
	CHECK(l.quantity == "288");
	CHECK(l.unit.empty()); // QTY+21:288 has no unit
	CHECK(l.unit_source.empty());
	CHECK(l.price.net == "12.8"); // EdiNumber writes the canonical decimal: 12.80 becomes 12.8
}

TEST_CASE("ORDERS DTM 2 with format 718 is a date range, in the header and on the line (crew F3)", "[order][edifact]") {
	// orders_718_range.edi (hand-edited from staedi): DTM+2:20010510-20010515:718; on the line DTM+2:20010511-20010512:718
	auto r = MapType<Order>(Slurp("test/data/committed/staedi/orders_718_range.edi"), false, "ORDERS", MapEdifactOrders);
	REQUIRE(r.docs.size() == 1);
	auto &o = r.docs[0];
	CHECK(o.requested_delivery.start_date == "2001-05-10");
	CHECK(o.requested_delivery.end_date == "2001-05-15");
	REQUIRE(o.lines.size() == 1);
	CHECK(o.lines[0].requested_delivery.start_date == "2001-05-11");
	CHECK(o.lines[0].requested_delivery.end_date == "2001-05-12");
	CHECK(Find(r.warnings[0], "map.value") == nullptr);
}

// ---- X12 850 --------------------------------------------------------------------------------------------------------

TEST_CASE("850 in staedi's dual file: S115921858 with four PO1 lines in C62 [EA]", "[order][x12]") {
	auto r = Orders850("staedi/invoice810_po850_dual.edi");
	REQUIRE(r.docs.size() == 1);
	auto &o = r.docs[0];
	// BEG*00*NE*S115921858*1017760*040317
	CHECK(o.type_code == "NE");
	CHECK(o.number == "S115921858");
	CHECK(o.issue_date == "040317"); // six digits: kept as written
	// REF*PD*040209, REF*MU*0.3492, REF*WH*24 and BEG04 (the release)
	bool pd = false;
	for (auto &ref : o.document_references) {
		pd = pd || (ref.type_code == "PD" && ref.id == "040209");
	}
	CHECK(pd);
	// FOB*CC
	CHECK(o.delivery_terms == "CC");
	// N1*BY*SHIPPING GROUP, INC.*1*999999999 and N1*ST*CARGO LIMITED #112*92 with N3 and N4
	CHECK(o.buyer.name == "SHIPPING GROUP, INC.");
	REQUIRE(o.buyer.ids.size() == 1);
	CHECK(o.buyer.ids[0].id == "999999999");
	CHECK(o.delivery_party.name == "CARGO LIMITED #112");
	CHECK(o.delivery_party.address.lines == Strs {"3000 LONG BEACH DRIVE"});
	CHECK(o.delivery_party.address.city == "SAN PEDRO");
	CHECK(o.delivery_party.address.subdivision == "CA");
	CHECK(o.delivery_party.address.postcode == "83308");
	// PO1*1*150*EA***IN*02006; PO1*2*50*EA...*02008; PO1*3*25*EA...*01019; PO1*4*25*EA...*01220
	REQUIRE(o.lines.size() == 4);
	const char *quantities[] = {"150", "50", "25", "25"};
	const char *items[] = {"02006", "02008", "01019", "01220"};
	for (size_t i = 0; i < 4; i++) {
		CHECK(o.lines[i].id == std::to_string(i + 1));
		CHECK(o.lines[i].quantity == quantities[i]);
		CHECK(o.lines[i].unit == "C62");
		CHECK(o.lines[i].unit_source == "EA");
		CHECK(o.lines[i].item.buyer_item_id == items[i]);
	}
}

TEST_CASE("850 stupidedi X357 basic-po: price, manufacturer part number and the transaction total", "[order][x12]") {
	auto r = Orders850("stupidedi/004010__X357__basic-po.edi");
	REQUIRE(r.docs.size() == 1);
	auto &o = r.docs[0];
	// BEG*00*RL*508517*1001*20000506
	CHECK(o.type_code == "RL");
	CHECK(o.number == "508517");
	CHECK(o.issue_date == "2000-05-06");
	// N1*BY*ABC Aerospace Corporation*9*123456789-0101 with N3 and N4
	CHECK(o.buyer.name == "ABC Aerospace Corporation");
	CHECK(o.buyer.address.city == "SOMEWHERE");
	// PO1*1*48*EA*3*PE*MG*R5656-2 and AMT*TT*144
	REQUIRE(o.lines.size() == 1);
	CHECK(o.lines[0].quantity == "48");
	CHECK(o.lines[0].unit == "C62");
	CHECK(o.lines[0].price.net == "3");
	CHECK(o.lines[0].item.seller_item_id == "R5656-2"); // MG: the manufacturer's part number
	CHECK(o.totals.payable == "144");
}

TEST_CASE("850 seller: N1 SU is the seller, like 855 and 856 (crew F9)", "[order][x12]") {
	std::string x850 = "ISA*00*          *00*          *ZZ*S              *ZZ*R              *260101*0000*U*00401*000000001*0*P*>~"
	                   "GS*PO*S*R*20260101*0000*1*X*004010~ST*850*0001~BEG*00*NE*PO-1**20260101~N1*BY*BUYER CO~"
	                   "N1*SU*SUPPLIER CO~PO1*1*5*EA*1.00**BP*A~CTT*1~SE*8*0001~GE*1*1~IEA*1*000000001~";
	auto r = MapType<Order>(x850, true, "850", MapX12Order850);
	REQUIRE(r.docs.size() == 1);
	CHECK(r.docs[0].seller.name == "SUPPLIER CO");
	CHECK(r.docs[0].buyer.name == "BUYER CO");
	CHECK(r.docs[0].other_parties.empty());
}

// ---- X12 855 --------------------------------------------------------------------------------------------------------

TEST_CASE("855 stupidedi X358 minor changes: ACK01 codes give 3, 5 and 7", "[order][x12]") {
	auto r = Ack855File("stupidedi/004010__X358__po-ack-minor-changes.edi");
	REQUIRE(r.docs.size() == 1);
	auto &o = r.docs[0];
	auto &w = r.warnings[0];
	// BAK*11*AC*XX-1234*20170406***AE123
	CHECK(o.response_code == "CA"); // AC
	CHECK(o.response == "conditionally_accepted");
	CHECK(o.response_code_source == "AC");
	CHECK(o.order_reference == "XX-1234");
	CHECK(o.order_issue_date == "2017-04-06");
	// no BAK09: the date of GS*SC*...*20131001 stands in, and the reader says so
	CHECK(o.issue_date == "2013-10-01");
	CHECK(Find(w, "map.assumed", "GS04") != nullptr);
	REQUIRE(o.lines.size() == 3);
	// PO1*1*25*EA*9.5*CT*MG*XX-1234; ACK*IP; ACK*DR***106*20170520; ACK*IQ*20; ACK*IS******MG*XX-1234-A
	auto &l1 = o.lines[0];
	CHECK(l1.order_line_id == "1");
	CHECK(l1.status_code == "3");
	CHECK(l1.line_status == "changed");
	CHECK(l1.status_detail == Strs {"IP", "DR", "IQ", "IS"});
	CHECK(l1.quantity == "20"); // ACK*IQ*20
	CHECK(l1.unit == "C62");    // no unit on the ACK: the PO1's EA
	CHECK(l1.unit_source == "EA");
	CHECK(l1.promised_delivery.start_date == "2017-05-20"); // ACK04 106, ACK05
	CHECK(l1.price.net == "9.5");
	CHECK(l1.item.seller_item_id == "XX-1234");
	CHECK(l1.substituted_item.seller_item_id == "XX-1234-A");
	// PO1*2*75*EA*6.95*CT*MG*LL-5678; ACK*IA
	CHECK(o.lines[1].status_code == "5");
	CHECK(o.lines[1].line_status == "accepted");
	CHECK(o.lines[1].status_detail == Strs {"IA"});
	// PO1*3*48*EA*3*CT*MG*RR-1357*BP*AB123-2; ACK*IR
	CHECK(o.lines[2].status_code == "7");
	CHECK(o.lines[2].line_status == "rejected");
	CHECK(o.lines[2].item.buyer_item_id == "AB123-2");
	CHECK(Find(w, "map.value") == nullptr);
}

TEST_CASE("855 stupidedi X358 ship details and the basic acknowledgements: BAK02 and lines without ACK", "[order][x12]") {
	auto r = Ack855File("stupidedi/004010__X358__po-ack-ship-details.edi");
	REQUIRE(r.docs.size() == 1);
	// BAK*11*AD*XX-1234*20170406
	CHECK(r.docs[0].response_code == "AP");
	CHECK(r.docs[0].response == "accepted");
	CHECK(r.docs[0].response_code_source == "AD");
	// three PO1 without ACK: silence is not acceptance
	REQUIRE(r.docs[0].lines.size() == 3);
	for (auto &l : r.docs[0].lines) {
		CHECK(l.status_code.empty());
		CHECK(l.line_status.empty());
		CHECK(l.status_detail.empty());
	}
	CHECK(Find(r.warnings[0], "map.missing", "ACK") != nullptr);
	CHECK(Find(r.warnings[0], "map.value") == nullptr);

	auto rej = Ack855File("stupidedi/004010__X358__basic-po-ack-rejected.edi"); // BAK*11*RJ
	REQUIRE(rej.docs.size() == 1);
	CHECK(rej.docs[0].response_code == "RE");
	CHECK(rej.docs[0].response == "rejected");
	CHECK(rej.docs[0].lines.empty());
	auto acc = Ack855File("stupidedi/004010__X358__basic-po-ack-accepted.edi"); // BAK*11*AT
	REQUIRE(acc.docs.size() == 1);
	CHECK(acc.docs[0].response_code == "AP");
	CHECK(acc.docs[0].response_code_source == "AT");
}

TEST_CASE("855 promised delivery: DTM 067/068 and line SCH, never the buyer's requested DTM 002 (crew F8)", "[order][x12]") {
	auto r = Ack855(X855({"BAK*00*AC*PO1*20260101*****20260102", "DTM*002*20260301", "DTM*068*20260305",
	                      "PO1*1*5*EA*1.00**BP*A", "ACK*IA", "SCH*2*EA***068*20260310", "SCH*3*EA***068*20260320"}));
	REQUIRE(r.docs.size() == 1);
	CHECK(r.docs[0].promised_delivery.start_date == "2026-03-05");
	CHECK(r.docs[0].promised_delivery.end_date == "2026-03-05");
	REQUIRE(r.docs[0].lines.size() == 1);
	CHECK(r.docs[0].lines[0].promised_delivery.start_date == "2026-03-10"); // the first and the last SCH date
	CHECK(r.docs[0].lines[0].promised_delivery.end_date == "2026-03-20");
	CHECK(Find(r.warnings[0], "map.not_carried", "SCH") == nullptr);
	// stupidedi X358 ship details: PO1*1 with SCH*12*EA***068*20170501 and SCH*13*EA***068*20170515
	auto ship = Ack855File("stupidedi/004010__X358__po-ack-ship-details.edi");
	REQUIRE(ship.docs.size() == 1);
	REQUIRE(ship.docs[0].lines.size() == 3);
	CHECK(ship.docs[0].lines[0].promised_delivery.start_date == "2017-05-01");
	CHECK(ship.docs[0].lines[0].promised_delivery.end_date == "2017-05-15");
	CHECK(ship.docs[0].lines[1].promised_delivery.end_date == "2017-07-15"); // SCH*25*EA***068*20170715
	CHECK(Find(ship.warnings[0], "map.not_carried", "SCH") == nullptr);
}

TEST_CASE("855 stupidedi PR855: seller order number, date and the seller", "[order][x12]") {
	auto r = Ack855File("stupidedi/004010__PR855__pass__1.edi");
	REQUIRE(r.docs.size() == 1);
	auto &o = r.docs[0];
	// BAK*00*AT*1D711419*20170502****338093*20170425*CJ
	CHECK(o.number == "338093");
	CHECK(o.issue_date == "2017-04-25");
	CHECK(o.order_reference == "1D711419");
	CHECK(o.order_issue_date == "2017-05-02");
	CHECK(o.response_code == "AP");
	CHECK(o.seller.name == "SHRADER CANADA"); // N1*SU*SHRADER CANADA*92*SHRAA
	// PO1*0001*72*EA*47.34*UM*BP*C000900237
	REQUIRE(o.lines.size() == 1);
	CHECK(o.lines[0].order_line_id == "0001");
	CHECK(o.lines[0].price.net == "47.34");
	CHECK(o.lines[0].item.buyer_item_id == "C000900237");
	CHECK(Find(r.warnings[0], "map.assumed") == nullptr); // BAK09 is there
}

TEST_CASE("855 ACK rules: R* is rejected, ID deleted, an unknown code gives NULL with map.value", "[order][x12]") {
	auto code = [&](const std::vector<std::string> &acks, std::vector<Diagnostic> *w = nullptr) {
		std::vector<std::string> segs {"BAK*00*AD*PO1*20260101*****20260102", "PO1*1*5*EA*1.00**BP*A"};
		segs.insert(segs.end(), acks.begin(), acks.end());
		auto r = Ack855(X855(segs));
		REQUIRE(r.docs.size() == 1);
		REQUIRE(r.docs[0].lines.size() == 1);
		if (w) {
			*w = r.warnings[0];
		}
		return r.docs[0].lines[0];
	};
	CHECK(code({"ACK*R2"}).status_code == "7");
	CHECK(code({"ACK*R2"}).line_status == "rejected");
	CHECK(code({"ACK*ID"}).status_code == "2");
	CHECK(code({"ACK*ID"}).line_status == "deleted");
	CHECK(code({"ACK*IC"}).status_code == "3");
	CHECK(code({"ACK*IA", "ACK*IP"}).status_code == "3"); // any change beats an acceptance
	CHECK(code({"ACK*IA", "ACK*ID", "ACK*IP"}).status_code == "2");
	CHECK(code({"ACK*IA", "ACK*ID", "ACK*IP", "ACK*R1"}).status_code == "7");
	CHECK(code({}).status_code.empty());
	std::vector<Diagnostic> w;
	auto unknown = code({"ACK*IA", "ACK*ZZ"}, &w);
	CHECK(unknown.status_code.empty());
	CHECK(unknown.line_status.empty());
	CHECK(unknown.status_detail == Strs {"IA", "ZZ"});
	CHECK(Find(w, "map.value", "ZZ") != nullptr);

	// BAK02 AE is no code of decision 12: NULL with map.value, the code stays in response_code_source
	auto ae = Ack855(X855({"BAK*00*AE*PO1*20260101"}));
	REQUIRE(ae.docs.size() == 1);
	CHECK(ae.docs[0].response_code.empty());
	CHECK(ae.docs[0].response.empty());
	CHECK(ae.docs[0].response_code_source == "AE");
	CHECK(Find(ae.warnings[0], "map.value", "AE") != nullptr);
}

// ---- UBL ------------------------------------------------------------------------------------------------------------

TEST_CASE("UBL Order_Example: header, parties, terms, lines", "[order][ubl]") {
	Order o;
	std::vector<Diagnostic> w;
	if (!MapPeppol("Order_Example.xml", o, w, MapUblOrder)) {
		SUCCEED("external fixture missing");
		return;
	}
	// cbc:ID, SalesOrderID, IssueDate, IssueTime, OrderTypeCode, DocumentCurrencyCode, CustomerReference
	CHECK(o.specification_id == "urn:fdc:peppol.eu:poacc:trns:order:3");
	CHECK(o.number == "34");
	CHECK(o.sales_order_reference == "112233");
	CHECK(o.issue_date == "2018-09-01");
	CHECK(o.issue_time == "12:30:00");
	CHECK(o.type_code == "220");
	CHECK(o.currency == "NOK");
	CHECK(o.buyer_reference == "9000012345");
	CHECK(o.sequence_number.empty());
	REQUIRE(o.notes.size() >= 1);
	CHECK(o.notes[0].text == "Information text for the whole order");
	CHECK(o.buyer.name == "Helseforetak");
	REQUIRE(o.buyer.ids.size() == 1);
	CHECK(o.buyer.ids[0].scheme == "0088");
	CHECK(o.buyer.ids[0].id == "7300010000001");
	CHECK(o.buyer.address.city == "Oslo");
	CHECK(o.seller.name == "Medical");
	CHECK(o.delivery_terms == "FOB");
	// AnticipatedMonetaryTotal: LineExtensionAmount 6525.00, PayableAmount 6363; the first AllowanceCharge is a 400.00 charge
	CHECK(o.totals.line_net == "6525.00");
	CHECK(o.totals.payable == "6363");
	REQUIRE(!o.allowances_charges.empty());
	CHECK(o.allowances_charges[0].is_charge);
	CHECK(o.allowances_charges[0].amount == "400.00");
	CHECK(o.allowances_charges[0].reason_code == "ABK");
	CHECK(o.allowances_charges[0].reason == "Miscellaneous services");
	// OrderLine 1: Quantity unitCode="EA" 120, LineExtensionAmount 6300.00, PartialDeliveryIndicator false, PriceAmount 50.000
	REQUIRE(o.lines.size() >= 2);
	CHECK(o.lines[0].id == "1");
	CHECK(o.lines[0].quantity == "120");
	CHECK(o.lines[0].unit == "EA");
	CHECK(o.lines[0].unit_source == "EA");
	CHECK(o.lines[0].net_amount == "6300.00");
	CHECK(o.lines[0].partial_delivery == "false");
	CHECK(o.lines[0].price.net == "50.000");
	CHECK(o.lines[0].item.name == "Needle 4mm");
	REQUIRE(o.lines[0].notes.size() == 1);
	CHECK(o.lines[0].notes[0].text == "Freetext note on line 1");
	CHECK(o.lines[1].quantity == "15");
	CHECK(o.lines[1].partial_delivery == "true");
}

TEST_CASE("UBL OrderChange: Change-1 and sc2 carry the change codes 3, 4 and 2", "[order][ubl]") {
	Order c1;
	std::vector<Diagnostic> w1;
	if (!MapPeppol("OrderChange_Example.xml", c1, w1, MapUblOrder)) {
		SUCCEED("external fixture missing");
		return;
	}
	// cbc:ID Change-1, SequenceNumberID 1, OrderReference/ID Order-1, DocumentCurrencyCode EUR
	CHECK(c1.number == "Change-1");
	CHECK(c1.sequence_number == "1");
	CHECK(c1.order_reference == "Order-1");
	CHECK(c1.issue_date == "2022-02-01");
	CHECK(c1.currency == "EUR");
	CHECK(c1.buyer.name == "City Hospital");
	CHECK(c1.seller.name == "The Supplier AB");
	CHECK(c1.delivery_party.name == "Hospital Tourist Department");
	CHECK(c1.requested_delivery.start_date == "2013-07-15");
	CHECK(c1.requested_delivery.end_date == "2013-07-16");
	CHECK(c1.delivery_location.address.city == "Stockholm");
	CHECK(c1.totals.tax_inclusive == "600");
	// QuotationDocumentReference/ID QuoteID123
	bool quote = false;
	for (auto &ref : c1.document_references) {
		quote = quote || ref.id == "QuoteID123";
	}
	CHECK(quote);
	REQUIRE(c1.lines.size() == 2);
	CHECK(c1.lines[0].status_code == "3");
	CHECK(c1.lines[0].line_status == "changed");
	CHECK(c1.lines[0].quantity == "5");
	CHECK(c1.lines[0].unit == "NAR");
	CHECK(c1.lines[0].net_amount == "200");
	CHECK(c1.lines[1].status_code == "3");
	CHECK(c1.lines[1].quantity == "50");

	Order c2;
	std::vector<Diagnostic> w2;
	REQUIRE(MapPeppol("Advanced Ordering scenarios/advanced_ordering_sc2/OrderChange_sc2.xml", c2, w2, MapUblOrder));
	CHECK(c2.number == "Change-2");
	CHECK(c2.sequence_number == "2");
	CHECK(c2.order_reference == "Order-1");
	REQUIRE(c2.lines.size() == 2);
	CHECK(c2.lines[0].status_code == "4"); // LineStatusCode 4: unchanged
	CHECK(c2.lines[0].line_status == "unchanged");
	CHECK(c2.lines[0].quantity == "5");
	REQUIRE(c2.lines[0].notes.size() == 1);
	CHECK(c2.lines[0].notes[0].text == "No changes to order line");
	CHECK(c2.lines[1].status_code == "2"); // LineStatusCode 2: deleted
	CHECK(c2.lines[1].line_status == "deleted");
	CHECK(c2.lines[1].quantity == "50");
}

TEST_CASE("UBL OrderResponse UC1: conditionally accepted, three lines, one substituted", "[order][ubl]") {
	OrderResponse r;
	std::vector<Diagnostic> w;
	if (!MapPeppol("Order-response use cases/UC1_Order_response.xml", r, w, MapUblOrderResponse)) {
		SUCCEED("external fixture missing");
		return;
	}
	// cbc:ID 101, OrderResponseCode CA, OrderReference/ID 1, PromisedDeliveryPeriod 2013-07-15..2013-07-16
	CHECK(r.number == "101");
	CHECK(r.issue_date == "2013-07-01");
	CHECK(r.response_code == "CA");
	CHECK(r.response == "conditionally_accepted");
	CHECK(r.response_code_source == "CA");
	CHECK(r.order_reference == "1");
	CHECK(r.currency == "EUR");
	CHECK(r.promised_delivery.start_date == "2013-07-15");
	CHECK(r.promised_delivery.end_date == "2013-07-16");
	REQUIRE(r.lines.size() == 3);
	CHECK(r.lines[0].status_code == "5");
	CHECK(r.lines[0].line_status == "accepted");
	CHECK(r.lines[0].order_line_id == "1");
	CHECK(r.lines[0].item.name == "Brown sauce");
	CHECK(r.lines[0].item.seller_item_id == "SN-33");
	CHECK(r.lines[1].status_code == "7");
	CHECK(r.lines[1].line_status == "rejected");
	CHECK(r.lines[2].status_code == "3");
	CHECK(r.lines[2].line_status == "changed");
	CHECK(r.lines[2].order_line_id == "3");
	CHECK(r.lines[2].substituted_item.seller_item_id == "SN-36");
	CHECK(r.lines[2].substituted_item.standard_id.id == "8722700577588");
	CHECK(r.lines[2].substituted_item.standard_id.scheme == "0160");
}

TEST_CASE("UBL OrderResponse UC1 to UC5 give CA, CA, RE, CA, AP", "[order][ubl]") {
	const char *expected[] = {"CA", "CA", "RE", "CA", "AP"};
	for (int i = 1; i <= 5; i++) {
		OrderResponse r;
		std::vector<Diagnostic> w;
		auto name = "Order-response use cases/UC" + std::to_string(i) + "_Order_response.xml";
		if (!MapPeppol(name, r, w, MapUblOrderResponse)) {
			SUCCEED("external fixture missing");
			return;
		}
		INFO(name);
		CHECK(r.response_code == expected[i - 1]);
		CHECK_FALSE(r.response.empty());
	}
}

TEST_CASE("850: an unknown unit warns once per message, not once per line (crew F15)", "[order][x12]") {
	std::string x850 = "ISA*00*          *00*          *ZZ*S              *ZZ*R              *260101*0000*U*00401*000000001*0*P*>~"
	                   "GS*PO*S*R*20260101*0000*1*X*004010~ST*850*0001~BEG*00*NE*PO-2**20260101~"
	                   "PO1*1*5*Q7*1.00**BP*A~PO1*2*6*Q7*1.00**BP*B~CTT*2~SE*6*0001~GE*1*1~IEA*1*000000001~";
	auto r = MapType<Order>(x850, true, "850", MapX12Order850);
	REQUIRE(r.docs.size() == 1);
	REQUIRE(r.docs[0].lines.size() == 2);
	CHECK(r.docs[0].lines[1].unit_source == "Q7");
	size_t n = 0;
	for (auto &w : r.warnings[0]) {
		n += w.message.find("'Q7'") != std::string::npos;
	}
	CHECK(n == 1);
}

TEST_CASE("UBL OrderResponse: an unknown LineStatusCode warns, as in OrderChange (crew F15)", "[order][ubl]") {
	const std::string xml =
	    "<?xml version=\"1.0\"?><OrderResponse xmlns=\"urn:oasis:names:specification:ubl:schema:xsd:OrderResponse-2\" "
	    "xmlns:cac=\"urn:oasis:names:specification:ubl:schema:xsd:CommonAggregateComponents-2\" "
	    "xmlns:cbc=\"urn:oasis:names:specification:ubl:schema:xsd:CommonBasicComponents-2\">"
	    "<cbc:ID>R1</cbc:ID><cbc:IssueDate>2026-01-02</cbc:IssueDate><cbc:OrderResponseCode>CA</cbc:OrderResponseCode>"
	    "<cac:OrderReference><cbc:ID>PO-1</cbc:ID></cac:OrderReference>"
	    "<cac:OrderLine><cac:LineItem><cbc:ID>1</cbc:ID><cbc:LineStatusCode>9</cbc:LineStatusCode>"
	    "<cac:Item><cbc:Name>N</cbc:Name></cac:Item></cac:LineItem></cac:OrderLine></OrderResponse>";
	ParseContext ctx;
	auto doc = ParseXml(ByteView(xml), ctx);
	std::vector<Diagnostic> w;
	auto r = MapUblOrderResponse(doc, w);
	REQUIRE(r.lines.size() == 1);
	CHECK(r.lines[0].status_code == "9");
	CHECK(r.lines[0].line_status.empty());
	CHECK(Find(w, "map.value", "LineStatusCode '9'") != nullptr);
}

TEST_CASE("ORDERS hostile: many CUX out of place and many UNS stay linear", "[order][edifact][hostile]") {
	const int n = 40000;
	std::string s = "UNB+UNOC:3+S:14+B:14+260101:0000+1'UNH+1+ORDERS:D:96A:UN'BGM+220+PO-1+9'LIN+1++A:EN'";
	for (int i = 0; i < n; i++) {
		s += "CUX+2:EUR'";
	}
	for (int i = 0; i < n; i++) {
		s += "UNS+S'";
	}
	s += "UNT+1+1'UNZ+1+1'";
	auto t0 = std::chrono::steady_clock::now();
	auto r = MapType<Order>(s, false, "ORDERS", MapEdifactOrders);
	CHECK(edi_test::Seconds(t0) < edi_test::Budget(3.0));
	REQUIRE(r.docs.size() == 1);
	CHECK(r.docs[0].currency == "EUR");
}

TEST_CASE("ORDERS: a reference of a header SCC or RCS loop has the date that follows it", "[order][edifact]") {
	const std::string s = "UNB+UNOC:3+S:14+B:14+260101:0000+1'UNH+1+ORDERS:D:96A:UN'BGM+220+PO-1+9'DTM+137:20260101:102'"
	                      "SCC+1'RFF+AAN:S-7'DTM+171:20251203:102'RCS+15'RFF+ACE:REG-1'DTM+171:20251201:102'"
	                      "RFF+AIV:A-9'DTM+171:20251202:102'LIN+1++A:EN'UNS+S'UNT+14+1'UNZ+1+1'";
	auto r = MapType<Order>(s, false, "ORDERS", MapEdifactOrders);
	REQUIRE(r.docs.size() == 1);
	auto &refs = r.docs[0].document_references;
	REQUIRE(refs.size() == 3);
	CHECK(refs[0].date == "2025-12-03");
	CHECK(refs[1].date == "2025-12-01");
	CHECK(refs[2].date == "2025-12-02");
	CHECK(Find(r.warnings[0], "map.not_carried", "DTM+171") == nullptr);
}

TEST_CASE("ORDERS: a DTM in a SCC loop is the schedule's, the header's and the line's own date wins",
          "[order][edifact]") {
	auto order = [](const std::string &header, const std::string &line, int segments) {
		auto r = MapType<Order>("UNB+UNOC:3+S:14+B:14+260101:0000+1'UNH+1+ORDERS:D:96A:UN'BGM+220+PO-1+9'"
		                        "DTM+137:20260118:102'" + header + "LIN+1++A:EN'" + line + "UNS+S'UNT+" +
		                            std::to_string(segments) + "+1'UNZ+1+1'",
		                        false, "ORDERS", MapEdifactOrders);
		REQUIRE(r.docs.size() == 1);
		return r.docs[0];
	};
	const std::string own = "DTM+2:20260201:102'", late = "DTM+2:20260301:102'";
	CHECK(order(own + "SCC+1'" + late, "", 8).requested_delivery.start_date == "2026-02-01");
	auto with_reference = order(own + "SCC+1'RFF+AAN:S7'" + late, "", 9);
	CHECK(with_reference.requested_delivery.start_date == "2026-02-01");
	REQUIRE(with_reference.document_references.size() == 1);
	CHECK(with_reference.document_references[0].date.empty()); // a delivery date is never the date of a reference
	const std::string of_reference = "DTM+171:20251203:102'";
	for (auto &dates : {of_reference + late, late + of_reference}) {
		INFO(dates);
		auto both = order(own + "SCC+1'RFF+AAN:S7'" + dates, "", 10);
		CHECK(both.requested_delivery.start_date == "2026-02-01");
		REQUIRE(both.document_references.size() == 1);
		CHECK(both.document_references[0].date == "2025-12-03");
		auto header_has_none = order("RCS+15'RFF+AAN:S7'" + dates, "", 9);
		CHECK(header_has_none.requested_delivery.start_date == "2026-03-01");
		REQUIRE(header_has_none.document_references.size() == 1);
		CHECK(header_has_none.document_references[0].date == "2025-12-03");
	}
	// only a DTM+171 is the date of a reference there; any other one stays visible as not carried
	for (std::string loop : {"SCC+1'", "RCS+15'"}) {
		for (std::string q : {"10", "69", "4", "2", "63", "64", "137"}) {
			INFO(loop << q);
			const std::string other = "DTM+" + q + ":20260210:102'";
			auto message = [&](const std::string &dates, int segments) {
				return MapType<Order>("UNB+UNOC:3+S:14+B:14+260101:0000+1'UNH+1+ORDERS:D:96A:UN'BGM+220+PO-1+9'"
				                      "DTM+137:20260118:102'" + own + loop + "RFF+AAN:S7'" + dates +
				                          "LIN+1++A:EN'UNS+S'UNT+" + std::to_string(segments) + "+1'UNZ+1+1'",
				                      false, "ORDERS", MapEdifactOrders);
			};
			auto both = message(other + of_reference, 11), alone = message(other, 10);
			REQUIRE(both.docs[0].document_references.size() == 1);
			CHECK(both.docs[0].document_references[0].date == "2025-12-03");
			CHECK(Find(both.warnings[0], "map.not_carried", "DTM+" + q) != nullptr);
			CHECK(Find(both.warnings[0], "map.not_carried", "DTM+171") == nullptr);
			REQUIRE(alone.docs[0].document_references.size() == 1);
			CHECK(alone.docs[0].document_references[0].date.empty());
			CHECK(Find(alone.warnings[0], "map.not_carried", "DTM+" + q) != nullptr);
		}
	}
	auto twice = MapType<Order>("UNB+UNOC:3+S:14+B:14+260101:0000+1'UNH+1+ORDERS:D:96A:UN'BGM+220+PO-1+9'"
	                            "DTM+137:20260118:102'SCC+1'RFF+AAN:S7'DTM+171:20251203:102'DTM+171:20251204:102'"
	                            "LIN+1++A:EN'UNS+S'UNT+10+1'UNZ+1+1'",
	                            false, "ORDERS", MapEdifactOrders);
	REQUIRE(twice.docs[0].document_references.size() == 1);
	CHECK(twice.docs[0].document_references[0].date == "2025-12-03"); // the one next to it, the other is reported
	CHECK(Find(twice.warnings[0], "map.not_carried", "DTM+171") != nullptr);
	CHECK(order("SCC+1'" + late, "", 7).requested_delivery.start_date == "2026-03-01"); // the header has none
	CHECK(order("", own + "SCC+1'" + late, 8).lines[0].requested_delivery.start_date == "2026-02-01");
}
