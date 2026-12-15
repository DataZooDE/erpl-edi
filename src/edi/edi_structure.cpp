#include "edi_structure.hpp"

#include <string>
#include <utility>

namespace edi {

void CheckEdiStructure(const EdiMessage &m, std::vector<Diagnostic> &into) {
	static const std::pair<const char *, const char *> line_tags[] = {
	    {"810", "IT1"}, {"850", "PO1"}, {"855", "PO1"}, {"856", "HL"}, {"830", "LIN"}};
	const char *line_tag = nullptr;
	for (auto &t : line_tags) {
		if (m.type == t.first) {
			line_tag = t.second;
		}
	}
	if (line_tag == nullptr) {
		return;
	}
	size_t lines = 0;
	for (size_t i = 0; i < m.SegmentCount(); i++) {
		lines += m.Seg(i).tag() == line_tag ? 1 : 0;
	}
	for (size_t i = 0; i < m.SegmentCount(); i++) {
		auto s = m.Seg(i);
		if (s.tag() != "CTT") {
			continue;
		}
		auto text = s.Get(0);
		size_t stated = 0;
		bool digits = !text.empty() && text.size() <= 9;
		for (char c : text) {
			digits = digits && c >= '0' && c <= '9';
			stated = digits ? stated * 10 + static_cast<size_t>(c - '0') : stated;
		}
		if (!digits || stated != lines) {
			Diagnostic d;
			d.kind = DiagKind::EdiStructure;
			d.severity = Severity::Warning;
			d.rule = "edi.structure.line_count";
			d.location = "segment " + std::to_string(i) + " CTT";
			d.message = "CTT01 says '" + std::string(text) + "' lines, the transaction set has " + std::to_string(lines) +
			            " " + line_tag + " segments";
			AddEdiDiagnostic(into, std::move(d));
		}
	}
}

} // namespace edi
