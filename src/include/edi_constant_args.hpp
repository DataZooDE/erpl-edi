#pragma once
// Named arguments that must be constants (options of the write and XAdES scalars): one helper for every binder, so
// the message is the same everywhere.

#include "duckdb.hpp"
#include "duckdb/function/scalar_function.hpp"

namespace duckdb {

//! The constant at argument `i`, or NULL when the call does not reach it. `caller` and `name` make the binder error
//! for an argument that is not a constant ("to_ksef: prepared_at must be a constant").
inline Value ConstantArgument(BindScalarFunctionInput &input, idx_t i, const string &caller, const char *name) {
	auto &args = input.GetArguments();
	if (i >= args.size()) {
		return Value();
	}
	if (!args[i]->IsFoldable()) {
		throw BinderException("%s: %s must be a constant", caller, name);
	}
	return input.GetConstant(i);
}

} // namespace duckdb
