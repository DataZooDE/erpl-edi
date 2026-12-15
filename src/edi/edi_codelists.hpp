#pragma once
// Closed code lists of EN 16931 (ADR 0005 decision 7), generated into edi_codelists_gen.cpp by codegen/codelists.py.

#include <cstddef>
#include <string>

namespace edi {

enum class CodeList { DocumentType, CreditNoteType, Currency, TaxPointCode, ReferenceScheme, NoteSubject, Icd, ItemClassification, Country,
                      PaymentMeans, VatCategory, AllowanceReason, ChargeReason, Vatex, Unit, Mime, Eas,
                      PeppolEas, VatPrefix };

struct CodeListInfo {
	const char *name;
	const char *rule; // the BR-CL (or BR-CO-09) rule that checks it
	const char *what; // e.g. "ISO 3166-1 alpha-2 country"
	const char *const *codes; // sorted (byte order)
	size_t count;
};

extern const CodeListInfo CODE_LISTS[];
extern const char *const CODE_LIST_SOURCE;

const CodeListInfo &Info(CodeList list);
//! Exact match, case-sensitive, as the Schematron compares.
bool InCodeList(CodeList list, const std::string &code);

} // namespace edi
