#include "erpl_edi_functions.hpp"

namespace duckdb {

void RegisterEdiFunctions(ExtensionLoader &loader) {
	RegisterVersionFunctions(loader);
	RegisterReadFunctions(loader);
	RegisterScalarFunctions(loader);
	RegisterValidateFunctions(loader);
	RegisterSegmentFunctions(loader);
	RegisterEdiValueFunctions(loader);
	RegisterIdocFunctions(loader);
	RegisterWriteFunctions(loader);
	RegisterPartnerRuleFunctions(loader);
	RegisterXadesFunctions(loader);
	RegisterLlmSecrets(loader);
}

} // namespace duckdb
