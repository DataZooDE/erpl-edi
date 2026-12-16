// Order mappers (ADR 0008). Red stub: the tests come first.
#include "edi_map_order.hpp"

namespace edi {

std::string LineStatusWord(const std::string &) {
	return std::string();
}
std::string ResponseCodeWord(const std::string &) {
	return std::string();
}
Order MapEdifactOrders(const EdiInterchange &, const EdiMessage &, std::vector<Diagnostic> &) {
	return Order();
}
Order MapX12Order850(const EdiInterchange &, const EdiMessage &, std::vector<Diagnostic> &) {
	return Order();
}
Order MapUblOrder(const XmlDocument &, std::vector<Diagnostic> &) {
	return Order();
}
OrderResponse MapX12OrderResponse855(const EdiInterchange &, const EdiMessage &, std::vector<Diagnostic> &) {
	return OrderResponse();
}
OrderResponse MapUblOrderResponse(const XmlDocument &, std::vector<Diagnostic> &) {
	return OrderResponse();
}

} // namespace edi
