#include "edi_pdf.hpp"

#include <stdexcept>

namespace edi {

bool LooksLikePdf(ByteView) {
	throw std::logic_error("not implemented");
}

PdfInfo ReadPdf(ByteView, ParseContext &) {
	throw std::logic_error("not implemented");
}

} // namespace edi
