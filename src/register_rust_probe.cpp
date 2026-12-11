#include "erpl_edi_functions.hpp"
#include "edi_doc.hpp"
#include "erpl_edi_rs.h"

namespace duckdb {

static void EdiRustAbiFun(DataChunk &args, ExpressionState &, Vector &result) {
	result.SetVectorType(VectorType::CONSTANT_VECTOR);
	ConstantVector::GetData<int32_t>(result)[0] = static_cast<int32_t>(erpl_edi_rs_abi_version());
}

void RegisterRustProbeFunctions(ExtensionLoader &loader) {
	RegisterDocScalarFunction(loader, ScalarFunction("erpl_edi_rust_abi", {}, LogicalType::INTEGER, EdiRustAbiFun),
	                          "The ABI version of the Rust library linked into erpl_edi.", {"SELECT erpl_edi_rust_abi()"},
	                          {});
}

} // namespace duckdb
