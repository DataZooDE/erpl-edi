#pragma once

#include "duckdb.hpp"

namespace duckdb {

//! SQL text of the canonical class types (HLD §3), with named sub-structs inlined, one function per shared type
//! (ADR 0008, decision 5). Registered as named types at load: edi_party, edi_allowance_charge, edi_invoice.
string EdiSchemeIdTypeSql();
string EdiAddressTypeSql();
string EdiContactTypeSql();
string EdiPartyTypeSql();
string EdiNoteTypeSql();
string EdiOtherPartyTypeSql();
string EdiAllowanceChargeTypeSql();
string EdiItemTypeSql();
string EdiPriceTypeSql();
string EdiTotalsTypeSql();
string EdiEnvelopeTypeSql();
string EdiKsefTypeSql();
string EdiInvoiceOtherPartyTypeSql();
string EdiKsefLineTypeSql();
string EdiInvoiceTypeSql();

//! One row of erpl_edi_model(): what a path of edi_invoice means.
struct EdiModelEntry {
	string path;
	vector<string> terms; // EN 16931 business terms and groups
	string cardinality;   // within the parent
	string description;
};
vector<EdiModelEntry> EdiInvoiceModelEntries();

LogicalType ParseEdiType(const string &sql);
//! The json_transform structure for a type: {"k": ...}, [ ... ], "TYPE".
string JsonTransformStructure(const LogicalType &type);
void RegisterEdiTypes(ExtensionLoader &loader);

} // namespace duckdb
