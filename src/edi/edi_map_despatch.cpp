// Despatch advice mappers (ADR 0008). Red stub: the tests come first.
#include "edi_map_despatch.hpp"

namespace edi {

SsccResult NormaliseSscc(std::string_view) {
	return SsccResult();
}
DespatchAdvice MapEdifactDesadv(const EdiInterchange &, const EdiMessage &, std::vector<Diagnostic> &) {
	return DespatchAdvice();
}
DespatchAdvice MapX12Ship856(const EdiInterchange &, const EdiMessage &, std::vector<Diagnostic> &) {
	return DespatchAdvice();
}
DespatchAdvice MapUblDespatchAdvice(const XmlDocument &, std::vector<Diagnostic> &) {
	return DespatchAdvice();
}

} // namespace edi
