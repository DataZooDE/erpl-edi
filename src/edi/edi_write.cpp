#include "edi_write.hpp"

namespace edi {

bool IsCreditNoteType(const std::string &t) {
	for (auto *c : {"81", "83", "381", "396", "532", "261", "262", "296", "308", "420", "458"}) {
		if (t == c) {
			return true;
		}
	}
	return false;
}

std::string EscapeXml(const std::string &text, bool attribute) {
	std::string r;
	r.reserve(text.size());
	for (char c : text) {
		switch (c) {
		case '&': r += "&amp;"; break;
		case '<': r += "&lt;"; break;
		case '>': r += "&gt;"; break;
		case '"': r += attribute ? "&quot;" : "\""; break;
		case '\t': r += attribute ? "&#9;" : "\t"; break;
		case '\n': r += attribute ? "&#10;" : "\n"; break;
		case '\r': r += "&#13;"; break;
		default: r += c;
		}
	}
	return r;
}

XmlOut::XmlOut() : out_("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n") {
}

void XmlOut::Attrs(const std::vector<std::pair<std::string, std::string>> &attrs) {
	for (auto &a : attrs) {
		if (!a.second.empty()) {
			out_ += " " + a.first + "=\"" + EscapeXml(a.second, true) + "\"";
		}
	}
}

void XmlOut::Open(const std::string &qname, const std::vector<std::pair<std::string, std::string>> &attrs) {
	out_ += "\n" + std::string(open_.size() * 2, ' ') + "<" + qname;
	Attrs(attrs);
	out_ += ">";
	open_.push_back(qname);
}

void XmlOut::Close() {
	auto q = open_.back();
	open_.pop_back();
	out_ += "\n" + std::string(open_.size() * 2, ' ') + "</" + q + ">";
}

void XmlOut::Leaf(const std::string &qname, const std::string &text,
                  const std::vector<std::pair<std::string, std::string>> &attrs) {
	if (text.empty()) {
		return;
	}
	out_ += "\n" + std::string(open_.size() * 2, ' ') + "<" + qname;
	Attrs(attrs);
	out_ += ">" + EscapeXml(text, false) + "</" + qname + ">";
}

std::string XmlOut::Finish() {
	while (!open_.empty()) {
		Close();
	}
	return out_ + "\n";
}

} // namespace edi
