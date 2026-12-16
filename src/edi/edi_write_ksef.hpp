#pragma once
// Writing an invoice as KSeF FA(3) (ADR 0009 decisions 1-9). One pipeline:
//   1. CompleteInvoice (edi_complete, format ksef);
//   2. ProjectKsef (edi_project_ksef.cpp): buckets, converted allowance lines, annotations, addresses, signs;
//   3. SerialiseKsef (edi_write_ksef.cpp), in the schema's element order;
//   4. write.schema against the generated FA(3) tables;
//   5. read back with MapKsefInvoice and compared with the completed invoice; a difference is write.internal.
// No DuckDB.

#include "edi_complete.hpp"
#include "edi_model.hpp"

#include <string>
#include <vector>

namespace edi {

//! The options of COPY (FORMAT ksef), to_ksef and check_invoice(…, 'ksef').
struct KsefOptions {
	//! Model paths whose values FA(3) has no place for, to leave out with Info write.dropped ("buyer_reference",
	//! "seller.electronic_address", "lines[].item.description"). Each must be one of KsefDroppablePaths().
	std::vector<std::string> drop;
	//! Issuer-level Adnotacje (decision 6, step 3): "true", "false" or "" (not given).
	std::string cash_accounting, self_billing, split_payment, triangular;
	//! DataWytworzeniaFa when the row has no ksef.generated_at: UTC, "YYYY-MM-DD HH:MM:SS[.ffffff]".
	std::string generated_at;
	//! SystemInfo when the row has no ksef.system_info; "" = "erpl_edi".
	std::string system_info;
};

//! The paths `drop` may name: the model paths FA(3) does not carry (decision 1), as written in a drop list.
const std::vector<std::string> &KsefDroppablePaths();
//! Whether `path` may be dropped (one of KsefDroppablePaths()).
bool KsefDroppable(const std::string &path);

//! The NIP check digit (weights 6 5 7 2 3 4 5 6 7, mod 11), as KSeF checks it.
bool ValidNip(const std::string &nip);

struct KsefProjection; // edi_project_ksef.hpp

//! Step 3 alone: the FA(3) XML of a projection.
std::string SerialiseKsef(const KsefProjection &projection);
//! Step 5 alone: read `xml` back and compare it with the completed invoice and its projection; write.internal per
//! difference (empty when it reads back as written).
std::vector<Diagnostic> KsefReadBackCheck(const Invoice &completed, const KsefProjection &projection, const std::string &xml);

//! The whole pipeline above. request.format must be WriteFormat::Ksef. Never throws for a problem of the invoice.
WriteOutcome WriteKsefInvoice(Invoice inv, const WriteRequest &request, const KsefOptions &options);

} // namespace edi
