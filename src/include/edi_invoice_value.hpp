#pragma once
// The canonical invoice (edi::Invoice, exact decimal strings) as a value of the edi_invoice SQL type.
//
// Amounts, quantities, rates and dates are converted strictly. A value that is not a decimal number
// (or a date), or does not fit its column, becomes NULL **and** a map.value warning that names the
// column path ("totals.payable", "lines[3].price.net") and the text found; a value with more decimal
// places than its column is rounded with a map.value warning (only when a dropped digit is not 0:
// 10.000000 fits DECIMAL(19,4) exactly). Nothing turns NULL silently.
//
// Empty strings and empty lists are NULL; a struct whose fields are all NULL is NULL (so an absent
// payee is NULL, not a struct of NULLs).

#include "duckdb.hpp"
#include "edi_core.hpp"
#include "edi_model.hpp"
#include "edi_fields.hpp"

namespace duckdb {

//! invoice_type is ParseEdiType(EdiInvoiceTypeSql()). Warnings are appended. With a context, a large
//! invoice polls for cancellation (InterruptException) while its lines are built.
Value InvoiceToValue(const edi::Invoice &invoice, const LogicalType &invoice_type,
                     std::vector<edi::Diagnostic> &warnings, ClientContext *context = nullptr);

//! A class from its descriptor table (ADR 0008, decision 3) as a value of the type generated from the same table,
//! converted as above. The result is never NULL: a row always has its columns.
Value FieldsToValue(const edi::FieldTable &table, const void *object, const LogicalType &type,
                    std::vector<edi::Diagnostic> &warnings, ClientContext *context = nullptr);

} // namespace duckdb
