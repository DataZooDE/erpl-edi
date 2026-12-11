#pragma once

// The `raw` view (CONTRACTS.md §3): a grouped, query-friendly JSON rendering of the
// ordered XML tree, cast to VARIANT by the DuckDB layer.
//   element  -> key "prefix:Local" with a fixed canonical prefix per namespace
//               (unknown namespaces keep the local name only)
//   attrs    -> "@name"
//   text     -> a string if the element has neither attributes nor children,
//               else "#text"
//   repeated -> an array when the element name occurs more than once under the
//               same parent (schema-aware arrays come with the XSD tables, P1b)
// Values are always strings: typing happens in the canonical model.

#include "edi_xml.hpp"

#include <string>

namespace edi {

std::string RawJson(const XmlDocument &doc);

//! Append `s` to `out` as a JSON string literal (quotes and escapes included).
void AppendJsonString(std::string &out, const std::string &s);

} // namespace edi
