#pragma once
// EDI message structure rules (ADR 0006, kind edi-structure), independent of mapping: validate_document reports them
// for every message, read_* as warnings.

#include "edi_segments.hpp"

#include <vector>

namespace edi {

//! Structure checks on a message, independent of mapping (so validate_document sees them too): X12 CTT01 against the
//! number of line segments of the transaction set (810 IT1, 850/855 PO1, 856 HL, 830 LIN), as
//! edi.structure.line_count. The first of the ADR 0006 edi-structure rules; segment order follows in E1b.
void CheckEdiStructure(const EdiMessage &message, std::vector<Diagnostic> &into);

} // namespace edi
