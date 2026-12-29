#pragma once

#include "duckdb.hpp"

namespace duckdb {

//! The registration hub. Each module adds one Register<Module>(loader) in its own
//! register_<module>.cpp; only the integrator edits this list.
void RegisterEdiFunctions(ExtensionLoader &loader);

void RegisterVersionFunctions(ExtensionLoader &loader);
void RegisterReadFunctions(ExtensionLoader &loader);
void RegisterScalarFunctions(ExtensionLoader &loader);
void RegisterValidateFunctions(ExtensionLoader &loader);
void RegisterSegmentFunctions(ExtensionLoader &loader);
void RegisterEdiValueFunctions(ExtensionLoader &loader);
void RegisterIdocFunctions(ExtensionLoader &loader);
void RegisterWriteFunctions(ExtensionLoader &loader);
void RegisterPartnerRuleFunctions(ExtensionLoader &loader);
void RegisterXadesFunctions(ExtensionLoader &loader);
void RegisterLlmSecrets(ExtensionLoader &loader);

} // namespace duckdb
