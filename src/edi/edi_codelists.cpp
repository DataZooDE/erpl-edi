#include "edi_codelists.hpp"

#include <algorithm>
#include <cstring>

namespace edi {

const CodeListInfo &Info(CodeList list) {
	return CODE_LISTS[static_cast<size_t>(list)];
}

bool InCodeList(CodeList list, const std::string &code) {
	auto &info = Info(list);
	return std::binary_search(info.codes, info.codes + info.count, code.c_str(),
	                          [](const char *a, const char *b) { return std::strcmp(a, b) < 0; });
}

} // namespace edi
