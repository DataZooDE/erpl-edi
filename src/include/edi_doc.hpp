#pragma once

// Register functions with inline documentation (description, examples, parameter
// names) so every function documents itself via duckdb_functions(). DuckDB 2.0.1 API.

#include "duckdb.hpp"
#include "duckdb/parser/parsed_data/create_scalar_function_info.hpp"
#include "duckdb/parser/parsed_data/create_table_function_info.hpp"

namespace duckdb {

namespace edi_doc_detail {
template <class FN>
void NameParameters(FN &fn, const vector<string> &names) {
	auto &signature = fn.GetSignature();
	for (idx_t i = 0; i < signature.GetParameterCount() && i < names.size(); i++) {
		auto &param = signature.GetParameter(i);
		if (!param.AcceptsPosition()) {
			break;
		}
		param.SetName(Identifier(names[i]));
	}
}
inline FunctionDescription Describe(string description, vector<string> examples, vector<string> parameter_names) {
	FunctionDescription d;
	d.description = std::move(description);
	d.examples = std::move(examples);
	// Internal helpers (description starts with "Internal") stay out of the edi category, so
	// `'edi' = ANY(categories)` lists only what users call.
	if (d.description.rfind("Internal", 0) != 0) {
		d.categories = {"edi", "einvoice"};
	}
	d.parameter_names = std::move(parameter_names);
	return d;
}
} // namespace edi_doc_detail

inline void RegisterDocTableFunction(ExtensionLoader &loader, TableFunction fun, string description,
                                     vector<string> examples, vector<string> parameter_names = {}) {
	edi_doc_detail::NameParameters(fun, parameter_names);
	CreateTableFunctionInfo info(std::move(fun));
	info.descriptions.push_back(
	    edi_doc_detail::Describe(std::move(description), std::move(examples), std::move(parameter_names)));
	loader.RegisterFunction(std::move(info));
}

//! One description for every overload (duckdb_functions() uses a single entry for all).
inline void RegisterDocTableFunctionSet(ExtensionLoader &loader, TableFunctionSet set, string description,
                                        vector<string> examples, vector<string> parameter_names = {}) {
	set.ApplyToFunctions([&](TableFunction &fun) { edi_doc_detail::NameParameters(fun, parameter_names); });
	CreateTableFunctionInfo info(std::move(set));
	info.descriptions.push_back(
	    edi_doc_detail::Describe(std::move(description), std::move(examples), std::move(parameter_names)));
	loader.RegisterFunction(std::move(info));
}

//! Every erpl_edi scalar can throw on malformed input; 2.0 turns an error from a
//! function not marked fallible into an INTERNAL error, so mark them all.
inline void RegisterDocScalarFunction(ExtensionLoader &loader, ScalarFunction fun, string description,
                                      vector<string> examples, vector<string> parameter_names = {}) {
	edi_doc_detail::NameParameters(fun, parameter_names);
	fun.SetFallible();
	CreateScalarFunctionInfo info(std::move(fun));
	info.descriptions.push_back(
	    edi_doc_detail::Describe(std::move(description), std::move(examples), std::move(parameter_names)));
	loader.RegisterFunction(std::move(info));
}

//! Overloads under one name (e.g. BLOB and VARCHAR), one description, all fallible. 2.0 sets hold
//! const functions, so each overload is named and marked before it goes into the set.
inline void RegisterDocScalarFunctionSet(ExtensionLoader &loader, const string &name, vector<ScalarFunction> overloads,
                                         string description, vector<string> examples,
                                         vector<string> parameter_names = {}) {
	ScalarFunctionSet set {Identifier(name)};
	for (auto &fun : overloads) {
		edi_doc_detail::NameParameters(fun, parameter_names);
		fun.SetFallible();
		set.AddFunction(std::move(fun));
	}
	CreateScalarFunctionInfo info(std::move(set));
	info.descriptions.push_back(
	    edi_doc_detail::Describe(std::move(description), std::move(examples), std::move(parameter_names)));
	loader.RegisterFunction(std::move(info));
}

} // namespace duckdb
