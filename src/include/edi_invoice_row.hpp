#pragma once
// An invoice given as a SQL row: the check of its columns, and the amounts the totals check reads. The writers read whole
// invoices (register_write.cpp); check_totals and apply_partner_rules (register_partner_rules.cpp) need only these.

#include "duckdb.hpp"
#include "edi_model.hpp"

namespace duckdb {

//! Throws a BinderException "<caller>: ..." that lists what does not fit the invoice model. Reader columns (filename,
//! status, segments ...) are allowed.
void CheckInvoiceColumns(const string &caller, const LogicalType &given);

//! What edi::CheckTotals reads of an invoice row: totals, the lines' id and net_amount, the tax of vat_breakdown, amount
//! and direction of allowances_charges. Everything else is empty. Amounts have the model's 4 decimals at most, so that
//! 0.1 + 0.2 as DOUBLE is 0.3.
edi::Invoice InvoiceAmounts(const Value &row);

} // namespace duckdb
