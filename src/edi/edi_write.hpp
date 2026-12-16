#pragma once
// Writing an invoice as UBL 2.1 or CII (ADR 0005). The writers serialise; they do not complete, compute or check:
// that is edi_complete, which runs first. What a writer cannot express in its syntax and profile it reports in
// `dropped` as a model path ("other_parties", "lines[3].despatch_advice_reference"); it never drops a value silently.
//
// Input conventions (as the readers produce them): absent = empty string; dates "YYYY-MM-DD"; amounts, quantities,
// rates as decimal text, written as given (edi_complete has normalised them). No DuckDB.

#include "edi_model.hpp"

#include <string>
#include <utility>
#include <vector>

namespace edi {

struct Written {
	std::string payload;              // the document's bytes: XML in UTF-8 with a declaration, or EDI as sent
	std::vector<std::string> dropped; // model paths of filled values the document cannot hold
};

//! UBL 2.1 Invoice, or CreditNote for a credit note type code (IsCreditNoteType). `extension`: the XRechnung
//! extension's sub-lines (cac:SubInvoiceLine) may be written; otherwise lines with a parent_line_id are dropped.
Written WriteUbl(const Invoice &inv, bool extension);

//! CII (rsm:CrossIndustryInvoice). `extended`: the EXTENDED profile's elements may be written (other parties, a line's
//! own order and delivery note, sub-lines); otherwise only EN 16931 content.
Written WriteCii(const Invoice &inv, bool extended);

//! The UNTDID 1001 codes of a UBL CreditNote (EN 16931 BR-CL-01): 81, 83, 261, 262, 296, 308, 381, 396, 420, 458,
//! 502, 503, 532.
bool IsCreditNoteType(const std::string &type_code);

//! A small XML builder: elements, attributes and escaped text, nothing inserted raw.
class XmlOut {
public:
	XmlOut();
	//! Opens <qname attrs...>. `ns` declarations are attributes like any other ({"xmlns:cbc", "urn:..."}).
	void Open(const std::string &qname, const std::vector<std::pair<std::string, std::string>> &attrs = {});
	void Close();
	//! <qname attrs>text</qname>; nothing at all when text is empty.
	void Leaf(const std::string &qname, const std::string &text,
	          const std::vector<std::pair<std::string, std::string>> &attrs = {});
	//! Attributes with an empty value are left out.
	std::string Finish(); // closes what is open
private:
	std::string out_;
	std::vector<std::string> open_;
	void Attrs(const std::vector<std::pair<std::string, std::string>> &attrs);
};

std::string EscapeXml(const std::string &text, bool attribute);

} // namespace edi
