// The core class list and the (class, syntax) mapper table (ADR 0008, decisions 1 and 2).
#include "edi_classes.hpp"
#include "edi_map_despatch.hpp"
#include "edi_map_order.hpp"
#include "edi_map_schedule.hpp"

namespace edi {

const std::vector<ClassInfo> &Classes() {
	// name, noun, article, UBL roots, EDIFACT types, X12 types, parked, parked types, descriptors
	static const std::vector<ClassInfo> CLASSES = {
	    {"invoice", "invoice", "an", {"Invoice", "CreditNote"}, {"INVOIC"}, {"810"}, false, {}, nullptr},
	    {"order", "order", "an", {"Order"}, {"ORDERS"}, {"850"}, false, {}, &OrderFields},
	    // EDIFACT ORDRSP: the only permissive sample is an energy-market message (ADR 0008, Scope)
	    {"order_response", "order response", "an", {"OrderResponse"}, {"ORDRSP"}, {"855"}, false, {"ORDRSP"},
	     &OrderResponseFields},
	    // ORDCHG and X12 860 are parked like 861/862 (ADR 0008, Out of scope)
	    {"order_change", "order change", "an", {"OrderChange"}, {"ORDCHG"}, {"860"}, false, {"ORDCHG", "860"},
	     &OrderChangeFields},
	    {"despatch_advice", "despatch advice", "a", {"DespatchAdvice"}, {"DESADV"}, {"856"}, false, {},
	     &DespatchAdviceFields},
	    // RECADV and UBL ReceiptAdvice: one sample only; read_receiving_advice is not registered
	    {"receiving_advice", "receiving advice", "a", {"ReceiptAdvice"}, {"RECADV"}, {"861"}, true, {}, nullptr},
	    {"delivery_schedule", "delivery schedule", "a", {}, {"DELFOR", "DELJIT"}, {"830", "862"}, false,
	     {"DELFOR", "DELJIT", "862"}, &DeliveryScheduleFields},
	};
	return CLASSES;
}

const ClassInfo *FindClass(const std::string &name) {
	for (auto &c : Classes()) {
		if (name == c.name) {
			return &c;
		}
	}
	return nullptr;
}

std::string ClassWithArticle(const std::string &name) {
	if (auto c = FindClass(name)) {
		return std::string(c->article) + " " + c->noun;
	}
	auto words = name;
	for (auto &ch : words) {
		ch = ch == '_' ? ' ' : ch;
	}
	return words;
}

std::string EdiClass(const std::string &type) {
	for (auto &c : Classes()) {
		for (auto lists : {&c.edifact_types, &c.x12_types}) {
			for (auto t : *lists) {
				if (type == t) {
					return c.name;
				}
			}
		}
	}
	return std::string();
}

std::string UblClass(const std::string &root) {
	for (auto &c : Classes()) {
		for (auto r : c.ubl_roots) {
			if (root == r) {
				return c.name;
			}
		}
	}
	return std::string();
}

const std::vector<ClassMapper> &ClassMappers() {
	static const std::vector<ClassMapper> MAPPERS = {
	    // the invoice: mapped through ParsedDocument::invoice (edi_map.hpp) until E2 writing lands
	    {"invoice", "cii", nullptr, nullptr},
	    {"invoice", "ubl", nullptr, nullptr},
	    {"invoice", "edifact", nullptr, nullptr},
	    {"invoice", "x12", nullptr, nullptr},
	    {"despatch_advice", "ubl",
	     [](const XmlDocument &doc, std::vector<Diagnostic> &w) { return ClassModel(MapUblDespatchAdvice(doc, w)); },
	     nullptr},
	    {"despatch_advice", "edifact", nullptr,
	     [](const EdiInterchange &ic, const EdiMessage &m, std::vector<Diagnostic> &w) {
		     return ClassModel(MapEdifactDesadv(ic, m, w));
	     }},
	    {"despatch_advice", "x12", nullptr,
	     [](const EdiInterchange &ic, const EdiMessage &m, std::vector<Diagnostic> &w) {
		     return ClassModel(MapX12Ship856(ic, m, w));
	     }},
	    {"order", "ubl", [](const XmlDocument &doc, std::vector<Diagnostic> &w) { return ClassModel(MapUblOrder(doc, w)); },
	     nullptr},
	    {"order", "edifact", nullptr,
	     [](const EdiInterchange &ic, const EdiMessage &m, std::vector<Diagnostic> &w) {
		     return ClassModel(MapEdifactOrders(ic, m, w));
	     }},
	    {"order", "x12", nullptr,
	     [](const EdiInterchange &ic, const EdiMessage &m, std::vector<Diagnostic> &w) {
		     return ClassModel(MapX12Order850(ic, m, w));
	     }},
	    // UBL OrderChange: the Order struct, the root element says which (MapUblOrder)
	    {"order_change", "ubl",
	     [](const XmlDocument &doc, std::vector<Diagnostic> &w) { return ClassModel(MapUblOrder(doc, w)); }, nullptr},
	    {"order_response", "ubl",
	     [](const XmlDocument &doc, std::vector<Diagnostic> &w) { return ClassModel(MapUblOrderResponse(doc, w)); },
	     nullptr},
	    {"order_response", "x12", nullptr,
	     [](const EdiInterchange &ic, const EdiMessage &m, std::vector<Diagnostic> &w) {
		     return ClassModel(MapX12OrderResponse855(ic, m, w));
	     }},
	    // X12 830 only: 862, DELFOR and DELJIT are parked (parked_types)
	    {"delivery_schedule", "x12", nullptr,
	     [](const EdiInterchange &ic, const EdiMessage &m, std::vector<Diagnostic> &w) {
		     return ClassModel(MapX12Schedule830(ic, m, w));
	     }},
	};
	return MAPPERS;
}

const ClassMapper *FindMapper(const std::string &cls, const std::string &syntax) {
	for (auto &m : ClassMappers()) {
		if (cls == m.cls && syntax == m.syntax) {
			return &m;
		}
	}
	return nullptr;
}

const void *ModelObject(const ClassModel &model) {
	return std::visit([](const auto &m) -> const void * { return &m; }, model);
}

std::string ClassToJson(const std::string &cls, const ClassModel &model) {
	auto c = FindClass(cls);
	if (!c || !c->fields) {
		return std::string();
	}
	return FieldsToJson(c->fields(), ModelObject(model));
}

} // namespace edi
