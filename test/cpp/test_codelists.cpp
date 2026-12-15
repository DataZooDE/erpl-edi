// The generated code lists, against values from the published lists (read by hand) and absent ones.
#include "catch.hpp"
#include "edi_codelists.hpp"

#include "edi_write.hpp"

#include <cstring>

using edi::CodeList;
using edi::InCodeList;

TEST_CASE("code lists: published codes are in, common mistakes are not", "[codelists]") {
	struct Case {
		CodeList list;
		const char *in, *out;
	} cases[] = {
	    {CodeList::Country, "DE", "Deutschland"}, {CodeList::Country, "GR", "de"},
	    {CodeList::Currency, "EUR", "€"},           {CodeList::Currency, "CHF", "eur"},
	    {CodeList::PeppolEas, "0088", "EM"},       {CodeList::Eas, "EM", "em"},
	    {CodeList::Unit, "H87", "Stk"},             {CodeList::Unit, "C62", "pcs"},
	    {CodeList::Unit, "HUR", "h"},               {CodeList::Unit, "XPP", "PCE"},
	    {CodeList::VatCategory, "AE", "V"},         {CodeList::VatCategory, "S", "19"},
	    {CodeList::PaymentMeans, "58", "SEPA"},     {CodeList::PaymentMeans, "30", "0"},
	    {CodeList::DocumentType, "380", "999"},     {CodeList::DocumentType, "381", "invoice"}, {CodeList::CreditNoteType, "503", "380"},
	    {CodeList::Vatex, "VATEX-EU-AE", "AE"},     {CodeList::Eas, "EM", "email"},
	    {CodeList::Eas, "0204", "LEITWEG"},         {CodeList::Icd, "0088", "88"},
	    {CodeList::Mime, "application/pdf", "application/zip"},
	    {CodeList::TaxPointCode, "432", "5"},       {CodeList::NoteSubject, "REG", "reg"},
	};
	for (auto &c : cases) {
		INFO(edi::Info(c.list).name << " " << c.in << " / " << c.out);
		CHECK(InCodeList(c.list, c.in));
		CHECK_FALSE(InCodeList(c.list, c.out));
	}
}

TEST_CASE("code lists: sorted, so that lookups find every code", "[codelists]") {
	for (size_t i = 0; i <= static_cast<size_t>(CodeList::Eas); i++) {
		auto &info = edi::Info(static_cast<CodeList>(i));
		INFO(info.name);
		CHECK(info.count > 2);
		for (size_t k = 0; k < info.count; k++) {
			CHECK(InCodeList(static_cast<CodeList>(i), info.codes[k]));
			if (k) {
				CHECK(std::strcmp(info.codes[k - 1], info.codes[k]) < 0);
			}
		}
	}
}

TEST_CASE("the UBL root follows the official credit note list", "[codelists]") {
	for (auto *c : {"81", "83", "261", "262", "296", "308", "381", "396", "420", "458", "502", "503", "532"}) {
		INFO(c);
		CHECK(edi::IsCreditNoteType(c));
	}
	for (auto *c : {"380", "384", "389", "326", "875", ""}) {
		INFO(c);
		CHECK_FALSE(edi::IsCreditNoteType(c));
	}
}
