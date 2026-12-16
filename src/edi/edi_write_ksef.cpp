// KSeF FA(3) writer: stub for the red tests (ADR 0009).
#include "edi_write_ksef.hpp"

namespace edi {

const std::vector<std::string> &KsefDroppablePaths() {
	static const std::vector<std::string> none;
	return none;
}

bool KsefDroppable(const std::string &) {
	return false;
}

bool ValidNip(const std::string &) {
	return false;
}

WriteOutcome WriteKsefInvoice(Invoice, const WriteRequest &, const KsefOptions &) {
	return WriteOutcome();
}

} // namespace edi
