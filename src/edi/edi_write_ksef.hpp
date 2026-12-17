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
	//! DataWytworzeniaFa when the row has no ksef.generated_at: UTC, "YYYY-MM-DD HH:MM:SS[.ffffff]". The
	//! SQL layer fills it per execution when prepared_at is not given.
	std::string generated_at;
	//! SystemInfo when the row has no ksef.system_info; "" = "erpl_edi".
	std::string system_info;

	bool operator==(const KsefOptions &o) const {
		return drop == o.drop && cash_accounting == o.cash_accounting && self_billing == o.self_billing &&
		       split_payment == o.split_payment && triangular == o.triangular && generated_at == o.generated_at &&
		       system_info == o.system_info;
	}
};

//! Decision 1's one table (crew F11): what FA(3) does with each model path. A rule covers its pattern and everything
//! below it ("payee" covers "payee.address.city"); the longest rule covering a path classifies it.
enum class KsefPathClass {
	Written,     // carried whenever filled
	Conditional, // carried in some cases (a KOR's preceding invoices, a party in a role FA(3) has, …)
	Derived,     // computed from other paths (vat_breakdown, totals): the buckets and P_15
	Routing,     // e-invoicing network metadata: an Info note only
	NotCarried,  // FA(3) has no place for it
};
//! How the read-back compares it: one by one, by a comparison of its own (buckets, NrRB, a line's bucket,
//! classifications), or not (it reads back in another form: addresses, means of payment).
enum class KsefCompare { Exact, Own, Excused };
struct KsefPathRule {
	const char *pattern; // model path, "[]" for a list ("lines[].item.name")
	KsefPathClass cls;
	bool droppable; // a drop entry; Written, Derived and Routing never are
	KsefCompare compare;
};
const std::vector<KsefPathRule> &KsefPathRules();
//! The rule classifying a path pattern (KsefPattern of a path), or nullptr for a path the table does not know.
const KsefPathRule *KsefRuleFor(const std::string &pattern);
//! The drop entry that leaves the path pattern out: the longest droppable rule covering it, or nullptr.
const KsefPathRule *KsefDropRuleFor(const std::string &pattern);
//! "written", "conditional", "derived", "routing", "not_carried".
const char *ToString(KsefPathClass c);

//! The paths `drop` may name: the droppable rules' patterns, as written in a drop list.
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
