#include "erpl_edi_functions.hpp"

namespace duckdb {

void RegisterEdiFunctions(ExtensionLoader &loader) {
	RegisterVersionFunctions(loader);
	RegisterRustProbeFunctions(loader);
	RegisterReadFunctions(loader);
	RegisterScalarFunctions(loader);
}

} // namespace duckdb
