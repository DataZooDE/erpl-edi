// read_document / read_invoice: the scan (__erpl_edi_scan) and the public macros.

#include "erpl_edi_functions.hpp"
#include "erpl_edi_banner.hpp"
#include "edi_doc.hpp"
#include "edi_types.hpp"

#include "edi_document.hpp"

#include "duckdb/catalog/default/default_table_functions.hpp"
#include "duckdb/common/file_system.hpp"
#include "duckdb/function/table_function.hpp"
#include "duckdb/main/extension/extension_loader.hpp"

#include <algorithm>
#include <atomic>
#include <mutex>

namespace duckdb {

namespace {

// --- file list ------------------------------------------------------------------

//! Expand {a,b} alternatives (nestable) before globbing: DuckDB's Glob has no braces.
void ExpandBraces(const string &pattern, vector<string> &out) {
	auto open = pattern.find('{');
	if (open == string::npos) {
		out.push_back(pattern);
		return;
	}
	int depth = 0;
	size_t close = string::npos;
	vector<size_t> commas;
	for (size_t i = open; i < pattern.size(); i++) {
		if (pattern[i] == '{') {
			depth++;
		} else if (pattern[i] == '}') {
			if (--depth == 0) {
				close = i;
				break;
			}
		} else if (pattern[i] == ',' && depth == 1) {
			commas.push_back(i);
		}
	}
	if (close == string::npos) {
		out.push_back(pattern); // unbalanced: take literally
		return;
	}
	auto head = pattern.substr(0, open);
	auto tail = pattern.substr(close + 1);
	size_t start = open + 1;
	commas.push_back(close);
	for (auto c : commas) {
		ExpandBraces(head + pattern.substr(start, c - start) + tail, out);
		start = c + 1;
	}
}

vector<string> ResolvePaths(ClientContext &context, const Value &arg) {
	vector<string> patterns;
	if (arg.IsNull()) {
		throw BinderException("read_document: files must not be NULL");
	}
	if (arg.type().id() == LogicalTypeId::LIST) {
		for (auto &e : ListValue::GetChildren(arg)) {
			if (!e.IsNull()) {
				patterns.push_back(e.ToString());
			}
		}
	} else {
		patterns.push_back(arg.ToString());
	}
	auto &fs = FileSystem::GetFileSystem(context);
	vector<string> out;
	for (auto &p : patterns) {
		vector<string> expanded;
		ExpandBraces(p, expanded);
		bool any = false;
		for (auto &e : expanded) {
			if (!FileSystem::HasGlob(e)) {
				out.push_back(e);
				any = true;
				continue;
			}
			for (auto &f : fs.Glob(e)) {
				out.push_back(f.path);
				any = true;
			}
		}
		if (!any) {
			throw BinderException("read_document: no files match '%s'", p);
		}
	}
	std::sort(out.begin(), out.end());
	out.erase(std::unique(out.begin(), out.end()), out.end());
	return out;
}

string ReadWholeFile(ClientContext &context, const string &path, idx_t max_size) {
	auto &fs = FileSystem::GetFileSystem(context);
	auto handle = fs.OpenFile(path, FileFlags::FILE_FLAGS_READ);
	auto size = static_cast<idx_t>(handle->GetFileSize());
	if (size > max_size) {
		edi::Diagnostic d;
		d.kind = edi::DiagKind::Limit;
		d.rule = "limit.input_bytes";
		d.message = "file is " + std::to_string(size) + " bytes, more than maximum_object_size (" +
		            std::to_string(max_size) + ")";
		throw edi::EdiError(std::move(d));
	}
	string buffer;
	buffer.resize(size);
	idx_t total = 0;
	while (total < size) {
		auto n = handle->Read(reinterpret_cast<void *>(&buffer[total]), size - total);
		if (n <= 0) {
			throw IOException("read_document: short read on '%s'", path);
		}
		total += static_cast<idx_t>(n);
	}
	return buffer;
}

// --- the scan ---------------------------------------------------------------------

struct ScanBindData : public TableFunctionData {
	vector<string> files;
	string format = "auto";
	bool ignore_errors = false;
	idx_t maximum_object_size = 16 * 1024 * 1024;
	bool include_raw = true;
};

struct ScanGlobalState : public GlobalTableFunctionState {
	std::atomic<idx_t> next_file {0};
	idx_t max_threads = 1;
	idx_t MaxThreads() const override {
		return max_threads;
	}
};

struct ScanRow {
	string filename;
	int64_t document_index = 0;
	edi::Detection detection;
	string document_json, raw_json, error;
	vector<edi::Diagnostic> warnings;
};

struct ScanLocalState : public LocalTableFunctionState {
	vector<ScanRow> rows;
	idx_t pos = 0;
};

const vector<string> COLUMN_NAMES = {"filename", "document_index", "format",        "syntax",   "container",
                                     "version",  "profile",        "class",         "specification_id",
                                     "document_json", "raw_json",   "warnings",      "error"};

LogicalType WarningsType() {
	child_list_t<LogicalType> w;
	w.emplace_back("kind", LogicalType::VARCHAR);
	w.emplace_back("severity", LogicalType::VARCHAR);
	w.emplace_back("rule", LogicalType::VARCHAR);
	w.emplace_back("location", LogicalType::VARCHAR);
	w.emplace_back("message", LogicalType::VARCHAR);
	return LogicalType::LIST(LogicalType::STRUCT(std::move(w)));
}

unique_ptr<FunctionData> ScanBind(ClientContext &context, TableFunctionBindInput &input,
                                  vector<LogicalType> &return_types, vector<string> &names) {
	auto bind = make_uniq<ScanBindData>();
	bind->files = ResolvePaths(context, input.inputs[0]);
	for (auto &kv : input.named_parameters) {
		if (kv.second.IsNull()) {
			continue;
		}
		if (kv.first == "format") {
			bind->format = StringUtil::Lower(kv.second.ToString());
		} else if (kv.first == "ignore_errors") {
			bind->ignore_errors = BooleanValue::Get(kv.second);
		} else if (kv.first == "maximum_object_size") {
			auto v = kv.second.GetValue<int64_t>();
			if (v <= 0) {
				throw BinderException("read_document: maximum_object_size must be positive, got %lld", (long long)v);
			}
			bind->maximum_object_size = static_cast<idx_t>(v);
		} else if (kv.first == "include_raw") {
			bind->include_raw = BooleanValue::Get(kv.second);
		}
	}
	static const char *formats[] = {"auto", "zugferd", "xrechnung", "peppol", "cii", "ubl", nullptr};
	bool known = false;
	for (auto f = formats; *f; f++) {
		known |= bind->format == *f;
	}
	if (!known) {
		throw BinderException("read_document: unknown format '%s' (use auto, zugferd, xrechnung, peppol, cii or ubl)",
		                      bind->format);
	}
	names = COLUMN_NAMES;
	return_types = {LogicalType::VARCHAR, LogicalType::BIGINT,  LogicalType::VARCHAR, LogicalType::VARCHAR,
	                LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::VARCHAR,
	                LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::VARCHAR, WarningsType(),
	                LogicalType::VARCHAR};
	return std::move(bind);
}

unique_ptr<GlobalTableFunctionState> ScanInitGlobal(ClientContext &context, TableFunctionInitInput &input) {
	auto &bind = input.bind_data->Cast<ScanBindData>();
	auto state = make_uniq<ScanGlobalState>();
	state->max_threads = MaxValue<idx_t>(1, bind.files.size());
	return std::move(state);
}

unique_ptr<LocalTableFunctionState> ScanInitLocal(ExecutionContext &, TableFunctionInitInput &,
                                                  GlobalTableFunctionState *) {
	return make_uniq<ScanLocalState>();
}

bool FormatMatches(const string &want, const edi::Detection &d) {
	return want == "auto" || d.format == want || d.syntax == want;
}

void ParseFile(ClientContext &context, const ScanBindData &bind, const string &path, vector<ScanRow> &rows) {
	try {
		auto bytes = ReadWholeFile(context, path, bind.maximum_object_size);
		edi::Limits limits;
		limits.max_input_bytes = bind.maximum_object_size;
		edi::ParseContext ctx(limits);
		edi::ParseOptions options;
		options.format = bind.format;
		options.include_raw = bind.include_raw;
		auto docs = edi::ParseDocuments(edi::ByteView(bytes), ctx, options);
		int64_t index = 0;
		for (auto &doc : docs) {
			if (!FormatMatches(bind.format, doc.detection)) {
				edi::Diagnostic d;
				d.kind = edi::DiagKind::Parse;
				d.rule = "detect.format_mismatch";
				d.message = "format := '" + bind.format + "' was requested, but the document is " +
				            (doc.detection.format.empty() ? "unknown" : doc.detection.format);
				throw edi::EdiError(std::move(d));
			}
			ScanRow row;
			row.filename = path;
			row.document_index = index++;
			row.detection = std::move(doc.detection);
			row.document_json = std::move(doc.document_json);
			row.raw_json = std::move(doc.raw_json);
			row.warnings = std::move(doc.warnings);
			rows.push_back(std::move(row));
		}
	} catch (edi::EdiError &e) {
		auto msg = string(e.diag.message) + " [" + e.diag.rule + "]" +
		           (e.diag.location.empty() ? "" : " at " + e.diag.location);
		if (!bind.ignore_errors) {
			throw InvalidInputException("read_document: %s: %s (use ignore_errors := true to get an error row "
			                            "instead)",
			                            path, msg);
		}
		ScanRow row;
		row.filename = path;
		row.error = msg;
		rows.push_back(std::move(row));
	} catch (IOException &e) {
		if (!bind.ignore_errors) {
			throw;
		}
		ScanRow row;
		row.filename = path;
		row.error = e.what();
		rows.push_back(std::move(row));
	}
}

Value StrOrNull(const string &s) {
	return s.empty() ? Value(LogicalType::VARCHAR) : Value(s);
}

void ScanFunction(ClientContext &context, TableFunctionInput &input, DataChunk &output) {
	auto &bind = input.bind_data->Cast<ScanBindData>();
	auto &global = input.global_state->Cast<ScanGlobalState>();
	auto &local = input.local_state->Cast<ScanLocalState>();

	idx_t count = 0;
	while (count < STANDARD_VECTOR_SIZE) {
		if (local.pos >= local.rows.size()) {
			local.rows.clear();
			local.pos = 0;
			auto i = global.next_file.fetch_add(1);
			if (i >= bind.files.size()) {
				break;
			}
			ParseFile(context, bind, bind.files[i], local.rows);
			continue;
		}
		auto &r = local.rows[local.pos++];
		auto &d = r.detection;
		output.SetValue(0, count, Value(r.filename));
		output.SetValue(1, count, r.error.empty() ? Value::BIGINT(r.document_index) : Value(LogicalType::BIGINT));
		output.SetValue(2, count, StrOrNull(d.format));
		output.SetValue(3, count, StrOrNull(d.syntax));
		output.SetValue(4, count, StrOrNull(d.container));
		output.SetValue(5, count, StrOrNull(d.version));
		output.SetValue(6, count, StrOrNull(d.profile));
		output.SetValue(7, count, StrOrNull(d.document_class));
		output.SetValue(8, count, StrOrNull(d.specification_id));
		output.SetValue(9, count, StrOrNull(r.document_json));
		output.SetValue(10, count, StrOrNull(r.raw_json));
		vector<Value> warnings;
		auto wtype = ListType::GetChildType(WarningsType());
		for (auto &w : r.warnings) {
			child_list_t<Value> s;
			s.emplace_back("kind", Value(edi::ToString(w.kind)));
			s.emplace_back("severity", Value(edi::ToString(w.severity)));
			s.emplace_back("rule", StrOrNull(w.rule));
			s.emplace_back("location", StrOrNull(w.location));
			s.emplace_back("message", StrOrNull(w.message));
			warnings.push_back(Value::STRUCT(std::move(s)));
		}
		output.SetValue(11, count, Value::LIST(wtype, std::move(warnings)));
		output.SetValue(12, count, StrOrNull(r.error));
		count++;
	}
	output.SetCardinality(count);
}

TableFunctionSet ScanSet() {
	TableFunctionSet set("__erpl_edi_scan");
	for (auto &arg : {LogicalType::VARCHAR, LogicalType::LIST(LogicalType::VARCHAR)}) {
		TableFunction f("__erpl_edi_scan", {arg}, DATAZOO_GUARD(ERPL_EDI_BANNER, ScanFunction),
		                DATAZOO_GUARD(ERPL_EDI_BANNER, ScanBind), ScanInitGlobal, ScanInitLocal);
		f.named_parameters["format"] = LogicalType::VARCHAR;
		f.named_parameters["ignore_errors"] = LogicalType::BOOLEAN;
		f.named_parameters["maximum_object_size"] = LogicalType::BIGINT;
		f.named_parameters["include_raw"] = LogicalType::BOOLEAN;
		set.AddFunction(std::move(f));
	}
	return set;
}

// --- public macros -----------------------------------------------------------------

#define EDI_SCAN_ARGS                                                                                             \
	"files, format := format, ignore_errors := ignore_errors, maximum_object_size := maximum_object_size, "      \
	"include_raw := include_raw"

const DefaultTableMacro READ_MACROS[] = {
    {DEFAULT_SCHEMA,
     "read_document",
     {"files", nullptr},
     {{"format", "'auto'"},
      {"ignore_errors", "false"},
      {"maximum_object_size", "16777216"},
      {"include_raw", "true"},
      {nullptr, nullptr}},
     "SELECT filename, document_index, format, syntax, container, version, profile, \"class\", specification_id, "
     "document_json::JSON::VARIANT AS document, raw_json::JSON::VARIANT AS raw, warnings, error "
     "FROM __erpl_edi_scan(" EDI_SCAN_ARGS ")"},
    {DEFAULT_SCHEMA,
     "read_invoice",
     {"files", nullptr},
     {{"format", "'auto'"},
      {"ignore_errors", "false"},
      {"maximum_object_size", "16777216"},
      {"include_raw", "false"},
      {nullptr, nullptr}},
     "SELECT filename, document_index, format, syntax, container, version, profile, "
     "UNNEST(document_json::JSON::edi_invoice), raw_json::JSON::VARIANT AS raw, warnings, error "
     "FROM __erpl_edi_scan(" EDI_SCAN_ARGS ") "
     "WHERE \"class\" = 'invoice' OR error IS NOT NULL"},
    {nullptr, nullptr, {nullptr}, {{nullptr, nullptr}}, nullptr}};

FunctionDescription MacroDoc(string description, vector<string> examples, vector<string> params) {
	FunctionDescription d;
	d.description = std::move(description);
	d.examples = std::move(examples);
	d.categories = {"edi", "einvoice"};
	d.parameter_names = std::move(params);
	return d;
}

} // namespace

void RegisterReadFunctions(ExtensionLoader &loader) {
	RegisterEdiTypes(loader);
	RegisterDocTableFunctionSet(loader, ScanSet(),
	                            "Internal to read_document / read_invoice; may change without notice. Reads files "
	                            "through DuckDB's file system and returns one row per business document with the "
	                            "canonical document and the raw view as JSON.",
	                            {"SELECT * FROM __erpl_edi_scan('invoice.xml')"}, {"files"});

	const char *docs[] = {
	    "Read e-invoices (ZUGFeRD/Factur-X PDF or XML, XRechnung CII/UBL, Peppol BIS UBL) from a path, a glob "
	    "(with {a,b} alternatives) or a list of paths, through DuckDB's file system (local, s3://, https://, ...). "
	    "One row per business document: the detected format, syntax, container, version, profile and class, the "
	    "canonical document and the raw source tree as VARIANT, warnings, and with ignore_errors := true an error "
	    "row instead of a failed query. The format is detected from the content, never from the file name.",
	    "Read e-invoices into the canonical EN 16931 invoice model: one row per invoice with typed columns "
	    "(number, issue_date, seller, buyer, totals, lines, ...) of the edi_invoice type, from ZUGFeRD/Factur-X "
	    "PDFs and XML, XRechnung CII and UBL, and Peppol BIS Billing 3 alike. Same arguments as read_document; "
	    "include_raw := true adds the raw source tree."};
	const char *examples[] = {
	    "SELECT filename, format, profile, document.number FROM read_document('inbox/*.{pdf,xml}')",
	    "SELECT number, issue_date, seller.name, totals.payable FROM read_invoice('inbox/**/*.{pdf,xml}')"};
	for (idx_t i = 0; READ_MACROS[i].name != nullptr; i++) {
		auto info = DefaultTableFunctionGenerator::CreateTableMacroInfo(READ_MACROS[i]);
		info->descriptions.push_back(MacroDoc(docs[i], {examples[i]},
		                                      {"files", "format", "ignore_errors", "maximum_object_size",
		                                       "include_raw"}));
		loader.RegisterFunction(*info);
	}
}

} // namespace duckdb
