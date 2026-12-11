#include "erpl_edi_functions.hpp"

namespace duckdb {

void RegisterEdiFunctions(ExtensionLoader &loader) {
	RegisterVersionFunctions(loader);
	RegisterReadFunctions(loader);
}

} // namespace duckdb
