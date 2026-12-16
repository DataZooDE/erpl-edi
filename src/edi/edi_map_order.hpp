#pragma once

// Orders, order changes and order responses (ADR 0008, mapping tables "Order" and "OrderResponse"): UBL Order,
// OrderChange and OrderResponse, EDIFACT ORDERS, X12 850 and X12 855 onto Order and OrderResponse. Problems are
// warnings (map.value, map.not_carried, map.missing), never exceptions.

#include "edi_core.hpp"
#include "edi_model_classes.hpp"
#include "edi_segments.hpp"
#include "edi_xml.hpp"

#include <string>
#include <vector>

namespace edi {

//! UNCL1229 line action code to its word: 1 added, 2 deleted, 3 changed, 4 unchanged, 5 accepted, 7 rejected; "" else.
std::string LineStatusWord(const std::string &code);
//! UNCL1225 response code to its word: AP accepted, RE rejected, CA conditionally_accepted, AB acknowledged; "" else.
std::string ResponseCodeWord(const std::string &code);

//! EDIFACT ORDERS (any directory) and X12 850.
Order MapEdifactOrders(const EdiInterchange &interchange, const EdiMessage &message, std::vector<Diagnostic> &warnings);
Order MapX12Order850(const EdiInterchange &interchange, const EdiMessage &message, std::vector<Diagnostic> &warnings);
//! UBL Order or OrderChange (the root element says which; change-only fields stay empty on an Order).
Order MapUblOrder(const XmlDocument &doc, std::vector<Diagnostic> &warnings);

//! X12 855 (decision 12: BAK02 and ACK01 are normalised, with the code as written kept) and UBL OrderResponse.
OrderResponse MapX12OrderResponse855(const EdiInterchange &interchange, const EdiMessage &message,
                                     std::vector<Diagnostic> &warnings);
OrderResponse MapUblOrderResponse(const XmlDocument &doc, std::vector<Diagnostic> &warnings);

} // namespace edi
