#pragma once

// The IDoc table macros are registered from C++ (DefaultTableMacro): their bodies bind at call time, so erpl_edi
// loads without erpl_idoc. Shared by register_idoc.cpp (INVOIC02 forward) and register_idoc_reverse.cpp (reverse).

#include "duckdb.hpp"

#include <initializer_list>
#include <utility>

// The first erpl_idoc release with R1 and R2 (erpl-idoc #103): the reverse reads with R1, and the forward encodes with
// R2 (invoic02_fields_to_records, ADR 0011 decision 11). A local build (a commit hash) passes the guard.
#define ERPL_EDI_IDOC_MIN_VERSION "v2026.12.18"

namespace duckdb {

//! A table macro with positional and named parameters (name, default SQL), documented in duckdb_functions() with the
//! categories edi, einvoice and idoc. RegisterDocTableMacro (edi_doc.hpp) with the category idoc.
void RegisterIdocTableMacro(ExtensionLoader &loader, const char *name, std::initializer_list<const char *> params,
                            std::initializer_list<std::pair<const char *, const char *>> named, const char *sql,
                            const string &description, const string &example);

//! ADR 0011: invoic02_to_invoice, invoic02_to_invoice_fields, invoic02_field_contract and their internals.
void RegisterIdocReverseFunctions(ExtensionLoader &loader);

} // namespace duckdb
