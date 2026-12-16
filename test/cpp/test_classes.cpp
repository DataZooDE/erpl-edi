// The core class list, the (class, syntax) mapper table and the field descriptors (ADR 0008, decisions 1-3).
// Expected document values are read by hand from the files; the segment is quoted next to each.
#include "catch.hpp"
#include "edi_classes.hpp"
#include "edi_document.hpp"

#include <algorithm>
#include <fstream>
#include <set>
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

std::vector<ParsedDocument> Parse(const std::string &bytes) {
	ParseContext ctx;
	ParseOptions options;
	return ParseDocuments(ByteView(bytes), ctx, options);
}

bool Has(const std::vector<Diagnostic> &ws, const std::string &rule) {
	return std::any_of(ws.begin(), ws.end(), [&](const Diagnostic &w) { return w.rule == rule; });
}

bool Contains(const std::vector<const char *> &list, const std::string &s) {
	return std::any_of(list.begin(), list.end(), [&](const char *x) { return s == x; });
}

void WalkTable(const FieldTable &t, const std::string &prefix, std::vector<std::string> &problems, int depth = 0) {
	REQUIRE(depth < 8);
	std::set<std::string> names;
	for (auto &f : t.fields) {
		auto path = prefix + f.name;
		if (f.name.empty() || !names.insert(f.name).second) {
			problems.push_back(path + ": empty or duplicate name");
		}
		if (f.description.empty()) {
			problems.push_back(path + ": no description");
		}
		if (FieldSqlType(f).empty()) {
			problems.push_back(path + ": no SQL type");
		}
		switch (f.type) {
		case FieldType::TextList:
			if (!f.texts) {
				problems.push_back(path + ": no accessor");
			}
			break;
		case FieldType::Struct:
			if (!f.child || !f.table) {
				problems.push_back(path + ": no accessor or child table");
			} else {
				WalkTable(*f.table, path + ".", problems, depth + 1);
			}
			break;
		case FieldType::StructList:
			if (!f.size || !f.at || !f.table) {
				problems.push_back(path + ": no accessor or child table");
			} else {
				WalkTable(*f.table, path + "[].", problems, depth + 1);
			}
			break;
		default:
			if (!f.text) {
				problems.push_back(path + ": no accessor");
			}
		}
	}
}

} // namespace

// ---- the class list (decision 1) ------------------------------------------------------------------------------------

TEST_CASE("Class list: detection reads the message types and UBL roots from it", "[classes]") {
	CHECK(EdiClass("INVOIC") == "invoice");
	CHECK(EdiClass("810") == "invoice");
	CHECK(EdiClass("DESADV") == "despatch_advice");
	CHECK(EdiClass("856") == "despatch_advice");
	CHECK(EdiClass("ORDERS") == "order");
	CHECK(EdiClass("855") == "order_response");
	CHECK(EdiClass("830") == "delivery_schedule");
	CHECK(EdiClass("DELJIT") == "delivery_schedule");
	CHECK(EdiClass("RECADV") == "receiving_advice");
	CHECK(EdiClass("997").empty());
	CHECK(EdiClass("").empty());
	CHECK(UblClass("Invoice") == "invoice");
	CHECK(UblClass("CreditNote") == "invoice");
	CHECK(UblClass("DespatchAdvice") == "despatch_advice");
	CHECK(UblClass("OrderChange") == "order_change");
	CHECK(UblClass("ReceiptAdvice") == "receiving_advice");
	CHECK(UblClass("Catalogue").empty());

	std::set<std::string> names, types, roots;
	for (auto &c : Classes()) {
		CHECK(names.insert(c.name).second);
		CHECK(FindClass(c.name) == &c);
		for (auto t : c.edifact_types) {
			CHECK(types.insert(t).second); // a message type belongs to one class
		}
		for (auto t : c.x12_types) {
			CHECK(types.insert(t).second);
		}
		for (auto r : c.ubl_roots) {
			CHECK(roots.insert(r).second);
		}
	}
	CHECK(FindClass("nonsense") == nullptr);
	CHECK(ClassWithArticle("despatch_advice") == "a despatch advice");
	CHECK(ClassWithArticle("order") == "an order");
	CHECK(ClassWithArticle("invoice") == "an invoice");
	CHECK(ClassWithArticle("order_response") == "an order response");
}

TEST_CASE("Class list: every class has a reader or is parked (ADR 0008, Scope)", "[classes]") {
	for (auto &c : Classes()) {
		INFO("class " << c.name);
		bool any_mapper = false;
		for (auto syntax : {"ubl", "cii", "edifact", "x12"}) {
			any_mapper |= FindMapper(c.name, syntax) != nullptr;
		}
		if (std::string(c.name) == "invoice") { // mapped through ParsedDocument::invoice, no table entry
			CHECK_FALSE(any_mapper);
			continue;
		}
		if (!any_mapper) { // parked as a whole: no descriptor table either
			CHECK(c.fields == nullptr);
			continue;
		}
		// every message type and root of a class with a reader is mapped, or parked by name (a parked type wins over
		// the mapper of its syntax: X12 862 is parked although 830 is mapped)
		auto covered = [&](const char *type, const char *syntax) {
			INFO(type);
			CHECK((FindMapper(c.name, syntax) != nullptr || Contains(c.parked_types, type)));
		};
		for (auto t : c.edifact_types) {
			covered(t, "edifact");
		}
		for (auto t : c.x12_types) {
			covered(t, "x12");
		}
		for (auto r : c.ubl_roots) {
			covered(r, "ubl");
		}
	}
	// the parked messages of the ADR's Scope
	REQUIRE(FindClass("receiving_advice") != nullptr);
	for (auto syntax : {"ubl", "cii", "edifact", "x12"}) {
		CHECK(FindMapper("receiving_advice", syntax) == nullptr);
	}
	CHECK(Contains(FindClass("receiving_advice")->ubl_roots, "ReceiptAdvice"));
	CHECK(Contains(FindClass("delivery_schedule")->parked_types, "DELFOR"));
	CHECK(Contains(FindClass("delivery_schedule")->parked_types, "DELJIT"));
	CHECK(Contains(FindClass("order_response")->parked_types, "ORDRSP"));
	// the despatch advice is read in all three syntaxes
	for (auto syntax : {"ubl", "edifact", "x12"}) {
		auto m = FindMapper("despatch_advice", syntax);
		REQUIRE(m != nullptr);
		CHECK((std::string(syntax) == "ubl" ? m->xml != nullptr : m->edi != nullptr));
	}
}

// ---- the field descriptors (decision 3) -----------------------------------------------------------------------------

TEST_CASE("Descriptors: every path has a type, a description and an accessor", "[classes][fields]") {
	for (auto &c : Classes()) {
		if (!c.fields) {
			continue;
		}
		INFO("class " << c.name);
		std::vector<std::string> problems;
		WalkTable(c.fields(), "", problems);
		CHECK(problems.empty());
		for (auto &p : problems) {
			UNSCOPED_INFO(p);
		}
	}
	for (auto name : {"order", "order_change", "order_response", "despatch_advice", "delivery_schedule"}) {
		INFO(name);
		REQUIRE(FindClass(name) != nullptr);
		REQUIRE(FindClass(name)->fields != nullptr);
		// every class: the shared header first, the envelope last (as read_invoice)
		auto &fields = FindClass(name)->fields().fields;
		REQUIRE(fields.size() > 2);
		CHECK(fields.front().name == "specification_id");
		CHECK(fields.back().name == "envelope");
	}
	REQUIRE(FindClass("invoice") != nullptr);
	CHECK(FindClass("invoice")->fields == nullptr); // hand-written
}

TEST_CASE("Descriptors: the SQL type of the despatch advice, the shared header first and the envelope last", "[classes][fields]") {
	CHECK(SqlType(SchemeIdFields()) == "STRUCT(scheme VARCHAR, id VARCHAR)");
	CHECK(SqlType(NoteFields()) == "STRUCT(subject_code VARCHAR, text VARCHAR)");
	std::vector<std::string> names;
	for (auto &f : DespatchAdviceFields().fields) {
		names.push_back(f.name);
	}
	// envelope last, as in read_invoice; document_references, not the reserved word references
	CHECK(names == std::vector<std::string> {"specification_id", "business_process", "type_code", "number", "issue_date",
	                                         "issue_time", "currency", "notes", "document_references", "other_parties",
	                                         "order_reference", "supplier", "customer", "buyer", "ship_from", "shipment",
	                                         "packages", "lines", "envelope"});
	auto sql = SqlType(DespatchAdviceFields());
	CHECK(sql.find("issue_date DATE") != std::string::npos);
	CHECK(sql.find("ssccs VARCHAR[]") != std::string::npos);
	CHECK(sql.find("quantity DECIMAL(19,6)") != std::string::npos);
	CHECK(sql.find("depth BIGINT") != std::string::npos);
	CHECK(sql.find("instances STRUCT(lot VARCHAR, serial VARCHAR, expiry_date DATE, best_before_date DATE)[]") !=
	      std::string::npos);
}

TEST_CASE("Descriptors: erpl_edi_model() rows with the PAC count scope and level as a position", "[classes][fields]") {
	auto rows = FieldRows(DespatchAdviceFields());
	auto find = [&](const std::string &path) -> const FieldRow * {
		for (auto &r : rows) {
			if (r.path == path) {
				return &r;
			}
		}
		return nullptr;
	};
	REQUIRE(find("lines[]") != nullptr);
	CHECK(find("lines[]")->cardinality == "1..n");
	REQUIRE(find("lines[].quantity") != nullptr);
	CHECK(find("lines[].quantity")->description.find("not multiplied by packages[].count") != std::string::npos);
	REQUIRE(find("packages[].level") != nullptr);
	CHECK(find("packages[].level")->description.find("position") != std::string::npos);
	REQUIRE(find("packages[].ssccs") != nullptr);
	CHECK(find("packages[].ssccs")->cardinality == "0..n");
	REQUIRE(find("supplier.address.city") != nullptr);
	REQUIRE(find("number") != nullptr);
	CHECK(find("number")->cardinality == "1..1");
	CHECK(find("lines[].item.classifications[].scheme") != nullptr);
	std::set<std::string> paths;
	for (auto &r : rows) {
		CHECK(paths.insert(r.path).second);
		CHECK_FALSE(r.description.empty());
	}
}

// ---- mapping through the class table (decision 2) and document_json ------------------------------------------------

TEST_CASE("ParseDocuments maps a DESADV through the class table into a sparse document_json", "[classes][despatch]") {
	auto docs = Parse(Slurp("test/data/committed/apiome/03-typical-desadv-d01b.edi"));
	REQUIRE(docs.size() == 1);
	auto &doc = docs[0];
	CHECK(doc.detection.document_class == "despatch_advice");
	CHECK_FALSE(Has(doc.warnings, "map.not_yet"));
	CHECK(doc.invoice == nullptr);
	REQUIRE(doc.model != nullptr);
	REQUIRE(std::holds_alternative<DespatchAdvice>(*doc.model));
	auto &d = std::get<DespatchAdvice>(*doc.model);
	CHECK(d.number == "DESADV-88120"); // BGM+351+DESADV-88120+9
	auto &j = doc.document_json;
	CHECK(j.find("\"number\":\"DESADV-88120\"") != std::string::npos);
	CHECK(j.find("\"issue_date\":\"2026-08-16\"") != std::string::npos); // DTM+137:202608160700:203
	CHECK(j.find("\"ssccs\":[\"312345678900001234\"]") != std::string::npos); // GIN+BJ+00312345678900001234
	CHECK(j.find("\"buyer_item_id\":\"WIDGET-001\"") != std::string::npos);    // LIN+1++WIDGET-001:BP
	CHECK(j.find("\"quantity\":\"100\"") != std::string::npos);                // QTY+12:100
	CHECK(j.find("\"count\":\"3\"") != std::string::npos);                     // PAC+3++201
	// sparse: QTY+12:100 has no unit, the line has no notes, nothing is written empty
	CHECK(j.find("\"unit\"") == std::string::npos);
	CHECK(j.find("\"notes\"") == std::string::npos);
	CHECK(j.find("\"\"") == std::string::npos);
	CHECK(j.find("{}") == std::string::npos);
	CHECK(j.find("[]") == std::string::npos);
	CHECK(j == ClassToJson("despatch_advice", *doc.model));
	CHECK(j.front() == '{');
	CHECK(j.back() == '}');
}

TEST_CASE("ParseDocuments maps an 856 and a UBL DespatchAdvice; document_json off leaves the model", "[classes][despatch]") {
	auto docs = Parse(Slurp("test/data/committed/lailarallc/856_clean.edi"));
	REQUIRE(docs.size() == 1);
	REQUIRE(docs[0].model != nullptr);
	auto &d = std::get<DespatchAdvice>(*docs[0].model);
	CHECK(d.number == "SHP20260510001"); // BSN*00*SHP20260510001*20260510*1430
	CHECK(docs[0].document_json.find("\"order_reference\":\"4500012345\"") != std::string::npos); // PRF*4500012345

	ParseContext ctx;
	ParseOptions options;
	options.document_json = false;
	auto bytes = Slurp("test/data/committed/lailarallc/856_clean.edi");
	auto quiet = ParseDocuments(ByteView(bytes), ctx, options);
	REQUIRE(quiet[0].model != nullptr);
	CHECK(quiet[0].document_json.empty());

	bool found = false;
	auto xml = Slurp("test/data/external/peppol-poacc/Despatch Advice use cases/DespatchAdvice-BIS3_UseCase3.xml",
	                 &found);
	if (!found) {
		SUCCEED("external fixture missing");
		return;
	}
	auto ubl = Parse(xml);
	REQUIRE(ubl.size() == 1);
	CHECK(ubl[0].detection.document_class == "despatch_advice");
	REQUIRE(ubl[0].model != nullptr);
	CHECK(std::get<DespatchAdvice>(*ubl[0].model).lines.size() == 4); // four cac:DespatchLine
	CHECK_FALSE(Has(ubl[0].warnings, "map.not_yet"));
}

TEST_CASE("A parked message type keeps map.not_yet and no model", "[classes]") {
	// edinet ORDRSP: UNH+...+ORDRSP:D:...; EDIFACT ORDRSP is parked (energy market, not goods)
	auto docs = Parse(Slurp("test/data/committed/edinet/edifact.ORDRSP.edi"));
	REQUIRE_FALSE(docs.empty());
	CHECK(docs[0].detection.document_class == "order_response");
	CHECK(docs[0].model == nullptr);
	CHECK(docs[0].document_json.empty());
	CHECK(Has(docs[0].warnings, "map.not_yet"));
}

// ---- the other E2 classes -------------------------------------------------------------------------------------------

TEST_CASE("Descriptors: an order has no change-only fields, an order change has them", "[classes][fields]") {
	auto paths = [](const char *cls) {
		std::set<std::string> out;
		for (auto &r : FieldRows(FindClass(cls)->fields())) {
			out.insert(r.path);
		}
		return out;
	};
	REQUIRE(FindClass("order")->fields != nullptr);
	REQUIRE(FindClass("order_change")->fields != nullptr);
	auto order = paths("order"), change = paths("order_change");
	for (auto p : {"sequence_number", "order_reference", "lines[].status_code", "lines[].line_status"}) {
		INFO(p);
		CHECK(order.count(p) == 0);
		CHECK(change.count(p) == 1);
	}
	CHECK(order.count("lines[].partial_delivery") == 1);
	CHECK(order.count("totals.payable") == 1);
	CHECK(paths("order_response").count("lines[].status_detail") == 1);
	CHECK(paths("delivery_schedule").count("items[].schedule[].period_total") == 1);
}

TEST_CASE("ParseDocuments maps ORDERS, 850, 855 and 830 through the class table", "[classes]") {
	// BGM+220+C1441747
	auto orders = Parse(Slurp("test/data/committed/staedi/orders-with-group.edi"));
	REQUIRE(orders.size() == 1);
	REQUIRE(orders[0].model != nullptr);
	CHECK(std::get<Order>(*orders[0].model).number == "C1441747");
	CHECK(orders[0].document_json.find("\"number\":\"C1441747\"") != std::string::npos);
	// GS*PO with ST*850*000191240 after two 810s; BEG*00*NE*S115921858
	auto dual = Parse(Slurp("test/data/committed/staedi/invoice810_po850_dual.edi"));
	REQUIRE(dual.size() == 3);
	CHECK(dual[0].invoice != nullptr);
	REQUIRE(dual[2].model != nullptr);
	CHECK(std::get<Order>(*dual[2].model).number == "S115921858");
	// BAK*11*AC*XX-1234*20170406***AE123
	auto ack = Parse(Slurp("test/data/committed/stupidedi/004010__X358__po-ack-minor-changes.edi"));
	REQUIRE(ack.size() == 1);
	REQUIRE(ack[0].model != nullptr);
	CHECK(std::get<OrderResponse>(*ack[0].model).order_reference == "XX-1234");
	CHECK(ack[0].document_json.find("\"status_detail\":[\"IP\",\"DR\",\"IQ\",\"IS\"]") != std::string::npos);
	// BFR*00*107917420230130161236
	auto fc = Parse(Slurp("test/data/committed/pyedi830/test_edi_830_forecast.edi"));
	REQUIRE(fc.size() == 1);
	REQUIRE(fc[0].model != nullptr);
	CHECK(std::get<DeliverySchedule>(*fc[0].model).number == "107917420230130161236");
	CHECK(fc[0].document_json.find("\"period_total\":\"144\"") != std::string::npos); // FST*144
	for (auto *d : {&orders[0], &dual[2], &ack[0], &fc[0]}) {
		CHECK_FALSE(Has(d->warnings, "map.not_yet"));
	}
}
