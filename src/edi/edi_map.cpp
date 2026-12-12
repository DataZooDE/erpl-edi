// Helpers shared by the syntax mappers.

#include "edi_map.hpp"

#include <cstdint>

namespace edi {

bool DecodeBase64(const std::string &in, std::string &out) {
	out.clear();
	uint32_t acc = 0;
	int bits = 0;
	size_t chars = 0, pad = 0;
	for (char c : in) {
		int v;
		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
			continue;
		}
		chars++;
		if (c == '=') {
			pad++;
			continue;
		}
		if (pad) {
			return false; // data after the padding
		}
		if (c >= 'A' && c <= 'Z') {
			v = c - 'A';
		} else if (c >= 'a' && c <= 'z') {
			v = c - 'a' + 26;
		} else if (c >= '0' && c <= '9') {
			v = c - '0' + 52;
		} else if (c == '+') {
			v = 62;
		} else if (c == '/') {
			v = 63;
		} else {
			return false;
		}
		acc = (acc << 6) | static_cast<uint32_t>(v);
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out.push_back(static_cast<char>((acc >> bits) & 0xFF));
		}
	}
	return pad <= 2 && chars % 4 == 0;
}

} // namespace edi
