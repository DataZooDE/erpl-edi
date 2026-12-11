#include "edi_raw.hpp"

#include <map>

namespace edi {

void AppendJsonString(std::string &out, const std::string &s) {
	static const char *hex = "0123456789abcdef";
	out += '"';
	for (unsigned char c : s) {
		switch (c) {
		case '"':
			out += "\\\"";
			break;
		case '\\':
			out += "\\\\";
			break;
		case '\n':
			out += "\\n";
			break;
		case '\r':
			out += "\\r";
			break;
		case '\t':
			out += "\\t";
			break;
		default:
			if (c < 0x20) {
				out += "\\u00";
				out += hex[c >> 4];
				out += hex[c & 0xF];
			} else {
				out += static_cast<char>(c);
			}
		}
	}
	out += '"';
}

namespace {

std::string Key(const std::string &ns_uri, const std::string &local) {
	const char *prefix = CanonicalPrefix(ns_uri);
	return *prefix ? std::string(prefix) + ":" + local : local;
}

void Emit(std::string &out, const XmlNode &n) {
	if (n.attrs.empty() && n.children.empty()) {
		AppendJsonString(out, n.text);
		return;
	}
	out += '{';
	bool first = true;
	auto sep = [&]() {
		if (!first) {
			out += ',';
		}
		first = false;
	};
	for (auto &a : n.attrs) {
		sep();
		AppendJsonString(out, "@" + (a.ns.empty() ? a.name : Key(a.ns, a.name)));
		out += ':';
		AppendJsonString(out, a.value);
	}
	if (!n.text.empty()) {
		sep();
		AppendJsonString(out, "#text");
		out += ':';
		AppendJsonString(out, n.text);
	}
	// Group children by key in order of first appearance; repeated keys become arrays.
	std::vector<std::string> order;
	std::map<std::string, std::vector<const XmlNode *>> groups;
	for (auto &c : n.children) {
		auto k = Key(c.ns, c.name);
		auto &g = groups[k];
		if (g.empty()) {
			order.push_back(k);
		}
		g.push_back(&c);
	}
	for (auto &k : order) {
		sep();
		AppendJsonString(out, k);
		out += ':';
		auto &g = groups[k];
		if (g.size() == 1) {
			Emit(out, *g[0]);
		} else {
			out += '[';
			for (size_t i = 0; i < g.size(); i++) {
				if (i) {
					out += ',';
				}
				Emit(out, *g[i]);
			}
			out += ']';
		}
	}
	out += '}';
}

} // namespace

std::string RawJson(const XmlDocument &doc) {
	std::string out = "{";
	AppendJsonString(out, Key(doc.root.ns, doc.root.name));
	out += ':';
	Emit(out, doc.root);
	out += '}';
	return out;
}

} // namespace edi
