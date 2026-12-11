#include "erpl_edi_functions.hpp"

namespace duckdb {

void RegisterEdiFunctions(ExtensionLoader &loader) {
	RegisterVersionFunctions(loader);
	RegisterRustProbeFunctions(loader);
	RegisterReadFunctions(loader);
	RegisterScalarFunctions(loader);
	RegisterValidateFunctions(loader);
	RegisterSegmentFunctions(loader);
	RegisterIdocFunctions(loader);
	RegisterWriteFunctions(loader);
}

} // namespace duckdb
