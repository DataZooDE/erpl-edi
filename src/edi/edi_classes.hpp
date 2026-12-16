#pragma once

// The one core class list (ADR 0008, decision 1, F17) and the (class, syntax) mapper table (decision 2).
// Detection (EdiClass, the UBL roots), the mapping in edi_document and the DuckDB readers all read from here.

#include "edi_core.hpp"
#include "edi_fields.hpp"
#include "edi_model_classes.hpp"
#include "edi_segments.hpp"
#include "edi_xml.hpp"

#include <string>
#include <variant>
#include <vector>

namespace edi {

//! The mapped model of a non-invoice document. The invoice stays in ParsedDocument::invoice until E2 writing lands.
using ClassModel = std::variant<Order, OrderResponse, DespatchAdvice, DeliverySchedule>;

struct ClassInfo {
	const char *name;    // "despatch_advice": Detection::document_class
	const char *noun;    // "despatch advice"
	const char *article; // "a"
	std::vector<const char *> ubl_roots, edifact_types, x12_types;
	//! The whole class waits for real files (receiving advice): no reader, map.not_yet with the raw tree.
	bool parked = false;
	//! Message types of a class with a reader that wait for real files (EDIFACT ORDRSP, DELFOR, ...): map.not_yet.
	std::vector<const char *> parked_types;
	//! The descriptor table of the class (decision 3); nullptr for the invoice, which keeps its hand-written code.
	const FieldTable &(*fields)() = nullptr;
};

const std::vector<ClassInfo> &Classes();
//! nullptr for an unknown name.
const ClassInfo *FindClass(const std::string &name);
//! "a despatch advice", "an order", "an invoice"; for an unknown name the name with spaces.
std::string ClassWithArticle(const std::string &name);
//! The class of an EDI message type (UNH 0065 / ST01): "despatch_advice" for DESADV and 856; "" for none.
std::string EdiClass(const std::string &type);
//! The class of a UBL root element (local name): "invoice" for Invoice and CreditNote; "" for none.
std::string UblClass(const std::string &root);

//! One mapper per (class, syntax). The invoice's entries have no functions: it is mapped through
//! ParsedDocument::invoice (edi_map.hpp). A pair without an entry keeps map.not_yet.
struct ClassMapper {
	const char *cls;
	const char *syntax; // "ubl", "cii", "edifact", "x12"
	ClassModel (*xml)(const XmlDocument &doc, std::vector<Diagnostic> &warnings);
	ClassModel (*edi)(const EdiInterchange &interchange, const EdiMessage &message, std::vector<Diagnostic> &warnings);
};
const std::vector<ClassMapper> &ClassMappers();
const ClassMapper *FindMapper(const std::string &cls, const std::string &syntax);

//! The struct of the model, for the descriptor accessors.
const void *ModelObject(const ClassModel &model);
//! document_json of a mapped class (sparse, from its descriptor table).
std::string ClassToJson(const std::string &cls, const ClassModel &model);

} // namespace edi
