#pragma once

#include "duckdb.hpp"

namespace duckdb {

//! SQL text of the canonical class types (HLD §3), with named sub-structs inlined.
//! Registered as named types at load: edi_party, edi_allowance_charge, edi_invoice.
string EdiPartyTypeSql();
string EdiAllowanceChargeTypeSql();
string EdiInvoiceTypeSql();

LogicalType ParseEdiType(const string &sql);
//! The json_transform structure for a type: {"k": ...}, [ ... ], "TYPE".
string JsonTransformStructure(const LogicalType &type);
void RegisterEdiTypes(ExtensionLoader &loader);

} // namespace duckdb
