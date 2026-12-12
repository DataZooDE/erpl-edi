// validate_document (table) and document_valid (scalar): structural XSD validation (P1b, HLD §8).
// Business rules (EN 16931 / XRechnung / Peppol Schematron) are not executed; scope = 'structural'.

#include "erpl_edi_functions.hpp"
#include "erpl_edi_banner.hpp"
#include "edi_doc.hpp"
#include "edi_files.hpp"

#include "edi_validate.hpp"
#include "edi_xsd.hpp"

#include "duckdb/function/table_function.hpp"
#include "duckdb/main/extension/extension_loader.hpp"

#include <atomic>

namespace duckdb {

namespace {

const char *const CALLER = "validate_document";

struct ValidateBindData : public TableFunctionData {
	vector<string> files;
	bool allow_empty = false;
	string schema;
	idx_t maximum_object_size = 16 * 1024 * 1024;
	idx_t max_violations = 1000;
};

struct ValidateGlobalState : public GlobalTableFunctionState {
	std::atomic<idx_t> next_file {0};
	idx_t max_threads = 1;
	idx_t MaxThreads() const override {
		return max_threads;
	}
};

struct ValidateOut {
	int64_t document_index; // -1: a file-level row (NULL in SQL)
	string schema;
	edi::ValidationRow row;
};

struct ValidateLocalState : public LocalTableFunctionState {
	string filename;
	vector<ValidateOut> rows;
	idx_t pos = 0;
};

[[noreturn]] void ThrowRuleError(const string &path, const edi::EdiError &e) {
	throw InvalidInputException("%s: %s: %s [%s]", CALLER, path, e.diag.message, e.diag.rule);
}

unique_ptr<FunctionData> ValidateBind(ClientContext &context, TableFunctionBindInput &input,
                                      vector<LogicalType> &return_types, vector<Identifier> &names) {
	auto bind = make_uniq<ValidateBindData>();
	for (auto &kv : input.named_parameters) {
		auto key = StringUtil::Lower(kv.first.GetIdentifierName());
		if (kv.second.IsNull()) {
			if (key == "schema") {
				continue; // schema := NULL is the default: pick the schema per document
			}
			throw BinderException("%s: %s must not be NULL [read.option]", CALLER, key);
		}
		if (key == "allow_empty") {
			bind->allow_empty = BooleanValue::Get(kv.second);
		} else if (key == "schema") {
			bind->schema = StringUtil::Lower(kv.second.ToString());
		} else if (key == "maximum_object_size" || key == "max_violations") {
			auto v = kv.second.GetValue<int64_t>();
			if (v <= 0) {
				throw BinderException("%s: %s must be a positive number, got %lld [read.option]", CALLER, key,
				                      (long long)v);
			}
			(key == "max_violations" ? bind->max_violations : bind->maximum_object_size) = static_cast<idx_t>(v);
		}
	}
	bind->files = ResolvePaths(context, input.inputs[0], CALLER, bind->allow_empty);
	if (!bind->schema.empty()) {
		// fail at bind time, not per file: a typo in schema := is a usage error
		if (!edi::xsd::FindSchema(bind->schema)) {
			throw BinderException("%s: unknown schema '%s' (known: %s) [validate.schema]", CALLER,
			                      edi::BoundedSnippet(bind->schema), edi::KnownSchemas());
		}
	}
	for (auto n : {"filename", "document_index", "schema", "kind", "severity", "location", "rule", "message",
	               "scope"}) {
		names.emplace_back(Identifier(n));
	}
	return_types = {LogicalType::VARCHAR, LogicalType::BIGINT,  LogicalType::VARCHAR,
	                LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::VARCHAR,
	                LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::VARCHAR};
	return std::move(bind);
}

unique_ptr<GlobalTableFunctionState> ValidateInitGlobal(ClientContext &, TableFunctionInitInput &input) {
	auto &bind = input.bind_data->Cast<ValidateBindData>();
	auto state = make_uniq<ValidateGlobalState>();
	state->max_threads = MaxValue<idx_t>(1, bind.files.size());
	return std::move(state);
}

unique_ptr<LocalTableFunctionState> ValidateInitLocal(ExecutionContext &, TableFunctionInitInput &,
                                                      GlobalTableFunctionState *) {
	return make_uniq<ValidateLocalState>();
}

void ValidateFile(ClientContext &context, const ValidateBindData &bind, const string &path, ValidateLocalState &out) {
	out.filename = path;
	out.rows.clear();
	out.pos = 0;
	if (context.IsInterrupted()) {
		throw InterruptException();
	}
	try {
		string bytes;
		try {
			bytes = ReadWholeFile(context, path, bind.maximum_object_size);
		} catch (const edi::EdiError &e) {
			// a file that cannot be read, or is over maximum_object_size, is a finding about that file:
			// one bad path must not end the batch
			out.rows.push_back({-1, "", edi::FindingFor(e.diag)});
			return;
		}
		// The same limits as read_document: maximum_object_size bounds the file and the parse.
		edi::ParseContext ctx(FileLimits(context, bind.maximum_object_size, bytes.size()));
		ctx.SetCancelCheck([&context] { return context.IsInterrupted(); });
		for (auto &doc : edi::ValidateDocuments(edi::ByteView(bytes), ctx, bind.schema, bind.max_violations)) {
			for (auto &r : doc.rows) {
				out.rows.push_back(
				    {doc.file_level ? -1 : static_cast<int64_t>(doc.document_index), doc.schema, std::move(r)});
			}
		}
	} catch (const edi::EdiError &e) {
		if (e.diag.rule == "limit.cancelled") {
			throw InterruptException();
		}
		ThrowRuleError(path, e);
	} catch (std::bad_alloc &) {
		throw OutOfMemoryException("%s: %s: out of memory while validating [limit.memory]", CALLER, path);
	}
}

Value StrOrNull(const string &s) {
	return s.empty() ? Value(LogicalType::VARCHAR) : Value(ValidUtf8(s));
}

void ValidateFunction(ClientContext &context, TableFunctionInput &input, DataChunk &output) {
	auto &bind = input.bind_data->Cast<ValidateBindData>();
	auto &global = input.global_state->Cast<ValidateGlobalState>();
	auto &local = input.local_state->Cast<ValidateLocalState>();
	idx_t count = 0;
	while (count < STANDARD_VECTOR_SIZE) {
		if (local.pos >= local.rows.size()) {
			auto i = global.next_file.fetch_add(1);
			if (i >= bind.files.size()) {
				break;
			}
			ValidateFile(context, bind, bind.files[i], local);
			continue;
		}
		auto &o = local.rows[local.pos++];
		output.SetValue(0, count, Value(local.filename));
		output.SetValue(1, count, o.document_index < 0 ? Value(LogicalType::BIGINT) : Value::BIGINT(o.document_index));
		output.SetValue(2, count, StrOrNull(o.schema));
		output.SetValue(3, count, Value(o.row.kind));
		output.SetValue(4, count, Value(o.row.severity));
		output.SetValue(5, count, StrOrNull(o.row.location));
		output.SetValue(6, count, StrOrNull(o.row.rule));
		output.SetValue(7, count, StrOrNull(o.row.message));
		output.SetValue(8, count, Value("structural"));
		count++;
	}
	output.SetChildCardinality(count);
}

TableFunctionSet ValidateSet() {
	TableFunctionSet set(CALLER);
	vector<LogicalType> arg_types = {LogicalType::VARCHAR, LogicalType::LIST(LogicalType::VARCHAR)};
	for (auto &arg : arg_types) {
		TableFunction f(Identifier(CALLER), vector<LogicalType> {arg}, EDI_GUARD(ValidateFunction),
		                EDI_GUARD(ValidateBind), ValidateInitGlobal, ValidateInitLocal);
		f.GetSignature().WithTypedKwargs(Identifier("options"), [](auto &kwargs) {
			kwargs.Add(Identifier("schema"), LogicalType::VARCHAR);
			kwargs.Add(Identifier("maximum_object_size"), LogicalType::BIGINT);
			kwargs.Add(Identifier("max_violations"), LogicalType::BIGINT);
			kwargs.Add(Identifier("allow_empty"), LogicalType::BOOLEAN);
		});
		set.AddFunction(std::move(f));
	}
	return set;
}

template <class FN>
void ForEachRow(DataChunk &args, Vector &result, FN &&fn) {
	auto count = args.size();
	auto &input = args.data[0];
	for (idx_t i = 0; i < count; i++) {
		auto v = input.GetValue(i);
		// optional second argument: the schema id ("" = chosen from the detected profile)
		Value schema = args.ColumnCount() > 1 ? args.data[1].GetValue(i) : Value("");
		if (v.IsNull() || schema.IsNull()) {
			result.SetValue(i, Value(result.GetType()));
			continue;
		}
		result.SetValue(i, fn(v.type().id() == LogicalTypeId::BLOB ? StringValue::Get(v) : v.ToString(),
		                      schema.ToString()));
	}
	if (args.AllConstant()) {
		result.SetVectorType(VectorType::CONSTANT_VECTOR);
	}
}

//! false: any finding (incl. unreadable input); NULL: no document had a schema; true otherwise.
Value Validity(const vector<edi::DocumentValidation> &docs) {
	bool checked = false;
	for (auto &d : docs) {
		for (auto &r : d.rows) {
			if (r.kind != "scope") {
				return Value::BOOLEAN(false);
			}
		}
		checked = checked || !d.schema.empty();
	}
	return checked ? Value::BOOLEAN(true) : Value(LogicalType::BOOLEAN);
}

void DocumentValidFun(DataChunk &args, ExpressionState &state, Vector &result) {
	auto &context = state.GetContext();
	ForEachRow(args, result, [&](const string &bytes, const string &schema) {
		edi::ParseContext ctx(FileLimits(context, edi::Limits().max_input_bytes, bytes.size()));
		ctx.SetCancelCheck([&context] { return context.IsInterrupted(); });
		try {
			return Validity(edi::ValidateDocuments(edi::ByteView(bytes), ctx, StringUtil::Lower(schema)));
		} catch (const edi::EdiError &e) {
			if (e.diag.rule == "limit.cancelled") {
				throw InterruptException();
			}
			throw InvalidInputException("document_valid: %s [%s]", e.diag.message, e.diag.rule);
		} catch (std::bad_alloc &) {
			throw OutOfMemoryException("document_valid: out of memory while validating [limit.memory]");
		}
	});
}

} // namespace

void RegisterValidateFunctions(ExtensionLoader &loader) {
	const string description =
	    "Structural (XSD) validation of e-invoices: one row per violation, none for a valid document. Covers CII "
	    "invoices (Factur-X/ZUGFeRD 2.x profiles MINIMUM to EXTENDED, XRechnung CII; the schema follows the "
	    "detected profile) and UBL 2.1 Invoice/CreditNote (XRechnung UBL, Peppol BIS), also embedded in PDFs. "
	    "location is an XPath. Unreadable input is a row (kind io, syntax, limit or pdf), not a failed query. "
	    "schema := overrides the choice (" + edi::KnownSchemas() + "). Business rules (EN 16931, XRechnung, "
	    "Peppol Schematron) are not checked: scope is 'structural'.";
	RegisterDocTableFunctionSet(
	    loader, ValidateSet(), description,
	    {"SELECT filename, rule, location, message FROM validate_document('inbox/*.{pdf,xml}')"},
	    {"files", "schema", "maximum_object_size", "max_violations", "allow_empty"});
	vector<ScalarFunction> valid;
	for (auto &in : {LogicalType::BLOB, LogicalType::VARCHAR}) {
		valid.push_back(ScalarFunction({in}, LogicalType::BOOLEAN, EDI_GUARD(DocumentValidFun)));
		valid.push_back(ScalarFunction({in, LogicalType::VARCHAR}, LogicalType::BOOLEAN, EDI_GUARD(DocumentValidFun)));
	}
	RegisterDocScalarFunctionSet(
	    loader, "document_valid", std::move(valid),
	    "True if the content (BLOB or XML text) is an e-invoice that passes structural (XSD) validation under the "
	    "schema of its detected profile, or under the schema named as second argument (" + edi::KnownSchemas() +
	        "); false for any violation or unreadable input; NULL for a document no schema covers (ZUGFeRD 1.0, "
	        "Order-X, a PDF without an e-invoice). Business rules are not checked. To see why, run "
	        "validate_document on the file.",
	    {"SELECT filename, document_valid(content) FROM read_blob('inbox/*.xml')",
	     "SELECT document_valid(content, 'cii-en16931') FROM read_blob('invoice.xml')"},
	    {"content", "schema"});
}

} // namespace duckdb
