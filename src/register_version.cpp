#include "erpl_edi_functions.hpp"
#include "erpl_edi_banner.hpp"
#include "edi_doc.hpp"

namespace duckdb {

static void EdiVersionFun(DataChunk &args, ExpressionState &, Vector &result) {
	result.SetVectorType(VectorType::CONSTANT_VECTOR);
	ConstantVector::GetData<string_t>(result)[0] = StringVector::AddString(result, ERPL_EDI_BANNER.version);
}

void RegisterVersionFunctions(ExtensionLoader &loader) {
	RegisterDocScalarFunction(loader,
	                          ScalarFunction("erpl_edi_version", {}, LogicalType::VARCHAR,
	                                         DATAZOO_GUARD(ERPL_EDI_BANNER, EdiVersionFun)),
	                          "The version of the loaded erpl_edi extension.", {"SELECT erpl_edi_version()"}, {});
}

} // namespace duckdb
