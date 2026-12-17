#pragma once

// The IDoc table macros are registered from C++ (DefaultTableMacro): their bodies bind at call time, so erpl_edi
// loads without erpl_idoc. Shared by register_idoc.cpp (INVOIC02 forward) and register_idoc_reverse.cpp (reverse).

#include "duckdb.hpp"

#include <initializer_list>
#include <utility>

namespace duckdb {

//! A table macro with positional and named parameters (name, default SQL), documented in duckdb_functions().
void RegisterIdocTableMacro(ExtensionLoader &loader, const char *name, std::initializer_list<const char *> params,
                            std::initializer_list<std::pair<const char *, const char *>> named, const char *sql,
                            const string &description, const string &example);

//! ADR 0011: invoic02_to_invoice, invoic02_to_invoice_fields, invoic02_field_contract and their internals.
void RegisterIdocReverseFunctions(ExtensionLoader &loader);

} // namespace duckdb
