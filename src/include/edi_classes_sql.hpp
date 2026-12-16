#pragma once
// The DuckDB side of the class registry (ADR 0008, decision 1): one ClassSpec per read_<class> function.
// register_read builds every reader from these, and read_document runs the spec of a document's class for its
// status and warnings, so SELECT status and SELECT * agree in both.

#include "duckdb.hpp"
#include "edi_classes.hpp"
#include "edi_document.hpp"

namespace duckdb {

struct ClassSpec {
	const edi::ClassInfo *info; // name "despatch_advice", noun "despatch advice", article "a"
	const char *function;       // "read_despatch_advice"
	const char *not_status;     // "not_a_despatch_advice"
	const char *not_rule;       // "read.not_a_despatch_advice"
	LogicalType (*type)();      // the class struct, parsed once
	//! The row's class columns; conversion problems are map.value warnings. With a context, a large document polls
	//! for cancellation.
	Value (*to_value)(const ClassSpec &spec, const edi::ParsedDocument &doc, const LogicalType &type,
	                  std::vector<edi::Diagnostic> &warnings, ClientContext *context);
	//! status 'ok' needs a minimum per class; otherwise map.missing (ADR 0008, Surface). to_value and check_minimum get
	//! their spec: the row has taken the document's detection by then.
	void (*check_minimum)(const ClassSpec &spec, const edi::ParsedDocument &doc, std::vector<edi::Diagnostic> &warnings);
	//! What a row keeps until its chunk is emitted (the chunk byte budget).
	idx_t (*row_bytes)(const edi::ParsedDocument &doc);
	const char *description; // duckdb_functions()
	const char *example;
};

const vector<ClassSpec> &ClassSpecs();
//! The reader of a class; nullptr for a class without one (parked, or not wired yet).
const ClassSpec *FindClassSpec(const string &cls);
//! Does the document carry the mapped model of its class?
bool HasModel(const edi::ParsedDocument &doc);

} // namespace duckdb
