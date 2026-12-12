#pragma once
// The canonical invoice (edi::Invoice, exact decimal strings) as a value of the edi_invoice SQL type.
//
// Amounts, quantities, rates and dates are converted strictly. A value that is not a decimal number
// (or a date), or does not fit its column, becomes NULL **and** a map.value warning that names the
// column path ("totals.payable", "lines[3].price.net") and the text found; a value with more decimal
// places than its column is rounded with a map.value warning. Nothing turns NULL silently.
//
// Empty strings and empty lists are NULL; a struct whose fields are all NULL is NULL (so an absent
// payee is NULL, not a struct of NULLs).

#include "duckdb.hpp"
#include "edi_core.hpp"
#include "edi_model.hpp"

namespace duckdb {

//! invoice_type is ParseEdiType(EdiInvoiceTypeSql()). Warnings are appended.
Value InvoiceToValue(const edi::Invoice &invoice, const LogicalType &invoice_type,
                     std::vector<edi::Diagnostic> &warnings);

} // namespace duckdb
