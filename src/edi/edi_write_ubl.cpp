// UBL 2.1 writer: the inverse of edi_map_ubl.cpp (ADR 0005). Stub until the tests are red.
#include "edi_write.hpp"

namespace edi {

Written WriteUbl(const Invoice &inv, bool extension) {
	(void)inv;
	(void)extension;
	return Written();
}

} // namespace edi
