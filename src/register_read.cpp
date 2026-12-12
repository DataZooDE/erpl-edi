// read_document / read_invoice: the scan (__erpl_edi_scan) and the public macros.

#include "erpl_edi_functions.hpp"
#include "erpl_edi_banner.hpp"
#include "edi_doc.hpp"
#include "edi_types.hpp"

#include "edi_document.hpp"
#include "edi_xml.hpp"

#include "duckdb/catalog/default/default_table_functions.hpp"
#include "duckdb/common/file_system.hpp"
#include "duckdb/function/table_function.hpp"
#include "duckdb/main/extension/extension_loader.hpp"
#include "utf8proc_wrapper.hpp"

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

vector<string> ResolvePaths(ClientContext &context, const Value &arg, const string &caller) {
	vector<string> patterns;
	if (arg.IsNull()) {
		throw BinderException("%s: files must not be NULL", caller);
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
			throw BinderException("%s: no files match '%s' [read.no_files]", caller, p);
		}
	}
	std::sort(out.begin(), out.end());
	out.erase(std::unique(out.begin(), out.end()), out.end());
	return out;
}

string ReadWholeFile(ClientContext &context, const string &path, idx_t max_size, const string &caller) {
	auto &fs = FileSystem::GetFileSystem(context);
	unique_ptr<FileHandle> handle;
	idx_t size;
	try {
		handle = fs.OpenFile(path, FileFlags::FILE_FLAGS_READ);
		size = static_cast<idx_t>(handle->GetFileSize());
	} catch (IOException &e) {
		// name the rule: an unreadable file is about the input, not a bug in the extension
		throw IOException("%s [read.io]", ErrorData(e).RawMessage());
	}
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
			throw IOException("%s: short read on '%s' [read.io]", caller, path);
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
	//! The public function the user called (read_document / read_invoice): error prefixes and the
	//! read_invoice contract (non-invoices are rows with a read.not_an_invoice warning).
	string caller = "read_document";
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
                                  vector<LogicalType> &return_types, vector<Identifier> &names) {
	auto bind = make_uniq<ScanBindData>();
	for (auto &kv : input.named_parameters) {
		if (!kv.second.IsNull() && StringUtil::Lower(kv.first.GetIdentifierName()) == "caller") {
			bind->caller = kv.second.ToString();
		}
	}
	bind->files = ResolvePaths(context, input.inputs[0], bind->caller);
	for (auto &kv : input.named_parameters) {
		if (kv.second.IsNull()) {
			continue;
		}
		auto key = StringUtil::Lower(kv.first.GetIdentifierName());
		if (key == "format") {
			bind->format = StringUtil::Lower(kv.second.ToString());
		} else if (key == "ignore_errors") {
			bind->ignore_errors = BooleanValue::Get(kv.second);
		} else if (key == "maximum_object_size") {
			auto v = kv.second.GetValue<int64_t>();
			if (v <= 0) {
				throw BinderException("%s: maximum_object_size must be positive, got %lld", bind->caller, (long long)v);
			}
			bind->maximum_object_size = static_cast<idx_t>(v);
		} else if (key == "include_raw") {
			bind->include_raw = BooleanValue::Get(kv.second);
		}
	}
	static const char *formats[] = {"auto", "zugferd", "xrechnung", "peppol", "cii", "ubl", nullptr};
	bool known = false;
	for (auto f = formats; *f; f++) {
		known |= bind->format == *f;
	}
	if (!known) {
		throw BinderException("%s: unknown format '%s' (use auto, zugferd, xrechnung, peppol, cii or ubl)",
		                      bind->caller, bind->format);
	}
	for (auto &n : COLUMN_NAMES) {
		names.emplace_back(Identifier(n));
	}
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

edi::Diagnostic NotAnInvoice(const edi::Detection &d) {
	edi::Diagnostic w;
	w.kind = edi::DiagKind::Mapping;
	w.severity = edi::Severity::Warning;
	w.rule = "read.not_an_invoice";
	w.message = d.format == "none" ? "the PDF has no embedded e-invoice"
	                               : "a " + (d.document_class.empty() ? d.format : d.document_class) +
	                                     ", not an invoice: invoice columns are NULL (see read_document)";
	return w;
}

void ParseFile(ClientContext &context, const ScanBindData &bind, const string &path, vector<ScanRow> &rows) {
	// Cancellation stops the query: never an error row, never the next (possibly remote) file.
	if (context.IsInterrupted()) {
		throw InterruptException();
	}
	try {
		auto bytes = ReadWholeFile(context, path, bind.maximum_object_size, bind.caller);
		edi::Limits limits;
		limits.max_input_bytes = bind.maximum_object_size;
		edi::ParseContext ctx(limits);
		ctx.SetCancelCheck([&context] { return context.IsInterrupted(); });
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
			if (bind.caller == "read_invoice" && row.detection.document_class != "invoice") {
				row.warnings.push_back(NotAnInvoice(row.detection));
			}
			rows.push_back(std::move(row));
		}
	} catch (edi::EdiError &e) {
		if (e.diag.rule == "limit.cancelled") {
			throw InterruptException();
		}
		auto msg = string(e.diag.message) + " [" + e.diag.rule + "]" +
		           (e.diag.location.empty() ? "" : " at " + e.diag.location);
		if (!bind.ignore_errors) {
			throw InvalidInputException("%s: %s: %s (use ignore_errors := true to get an error row instead)",
			                            bind.caller, path, msg);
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
		row.error = ErrorData(e).RawMessage(); // the message, not DuckDB's exception JSON
		rows.push_back(std::move(row));
	} catch (Exception &) {
		throw; // DuckDB's own (interrupt, out of memory from the buffer manager, ...): never an error row
	} catch (std::bad_alloc &) {
		// Safety net: the core charges its budgets, but a library allocation can still fail.
		if (!bind.ignore_errors) {
			throw OutOfMemoryException("%s: %s: out of memory while parsing [limit.memory]", bind.caller, path);
		}
		ScanRow row;
		row.filename = path;
		row.error = "out of memory while parsing [limit.memory]";
		rows.push_back(std::move(row));
	} catch (std::exception &e) {
		// Safety net for a core invariant violation: name it, keep the scan going under ignore_errors.
		string what = e.what();
		if (what.size() > 200) {
			what = what.substr(0, 200) + "..."; // CONTRACTS §4: no unbounded text in errors
		}
		auto msg = "internal error while parsing: " + what + " [internal]";
		if (!bind.ignore_errors) {
			throw InternalException("%s: %s: %s", bind.caller, path, msg);
		}
		ScanRow row;
		row.filename = path;
		row.error = msg;
		rows.push_back(std::move(row));
	}
}

//! Everything the core returns should be valid UTF-8; this is the last line of defence before
//! DuckDB's Value (which rejects invalid UTF-8 outside the per-file try block).
//! Same repair as the core (U+FFFD per offending byte), so a value never depends on the layer.
string ValidUtf8(string s) {
	if (Utf8Proc::Analyze(s.data(), s.size()) == UnicodeType::INVALID) {
		return edi::SanitizeUtf8(s.data(), s.size());
	}
	return s;
}

Value StrOrNull(const string &s) {
	return s.empty() ? Value(LogicalType::VARCHAR) : Value(ValidUtf8(s));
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
	vector<LogicalType> arg_types = {LogicalType::VARCHAR, LogicalType::LIST(LogicalType::VARCHAR)};
	for (auto &arg : arg_types) {
		TableFunction f(Identifier("__erpl_edi_scan"), vector<LogicalType> {arg},
		                EDI_GUARD(ScanFunction), EDI_GUARD(ScanBind),
		                ScanInitGlobal, ScanInitLocal);
		// 2.0: optional named parameters are typed **kwargs on the signature (as read_csv).
		f.GetSignature().WithTypedKwargs(Identifier("options"), [](auto &kwargs) {
			kwargs.Add(Identifier("format"), LogicalType::VARCHAR);
			kwargs.Add(Identifier("ignore_errors"), LogicalType::BOOLEAN);
			kwargs.Add(Identifier("maximum_object_size"), LogicalType::BIGINT);
			kwargs.Add(Identifier("include_raw"), LogicalType::BOOLEAN);
			kwargs.Add(Identifier("caller"), LogicalType::VARCHAR);
		});
		set.AddFunction(std::move(f));
	}
	return set;
}

// --- public macros -----------------------------------------------------------------

#define EDI_SCAN_ARGS(caller)                                                                                     \
	"files, format := format, ignore_errors := ignore_errors, maximum_object_size := maximum_object_size, "      \
	"include_raw := include_raw, caller := '" caller "'"

const DefaultTableMacro READ_MACROS[] = {
    {DEFAULT_SCHEMA,
     "read_document",
     {"files", nullptr},
     {{"format", "'auto'"},
      {"ignore_errors", "false"},
      {"maximum_object_size", "16777216"},
      {"include_raw", "true"},
      {nullptr, nullptr}},
     // Columns are qualified (s.): an unqualified "format" would be the macro parameter.
     "SELECT s.filename, s.document_index, s.format, s.syntax, s.container, s.version, s.profile, s.\"class\", "
     "s.specification_id, s.document_json::JSON::VARIANT AS document, s.raw_json::JSON::VARIANT AS raw, "
     "s.warnings, s.error "
     "FROM __erpl_edi_scan(" EDI_SCAN_ARGS("read_document") ") AS s"},
    {DEFAULT_SCHEMA,
     "read_invoice",
     {"files", nullptr},
     {{"format", "'auto'"},
      {"ignore_errors", "false"},
      {"maximum_object_size", "16777216"},
      {"include_raw", "false"},
      {nullptr, nullptr}},
     "SELECT s.filename, s.document_index, s.format, s.syntax, s.container, s.version, s.profile, "
     // Every file is a row: a non-invoice (a plain PDF, an order) has NULL invoice columns and a
     // read.not_an_invoice warning, so nothing in an inbox disappears silently.
     "UNNEST(json_transform(CASE WHEN s.\"class\" = 'invoice' THEN s.document_json END, @INVOICE_STRUCTURE@)"
     "::edi_invoice), "
     "s.raw_json::JSON::VARIANT AS raw, s.warnings, s.error "
     "FROM __erpl_edi_scan(" EDI_SCAN_ARGS("read_invoice") ") AS s"},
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
	// json_transform, not a cast: the document JSON omits empty fields, and a JSON -> STRUCT cast
	// requires every key. The structure literal is generated from the edi_invoice type itself.
	static string invoice_macro;
	invoice_macro = READ_MACROS[1].macro;
	auto structure = "'" + StringUtil::Replace(JsonTransformStructure(ParseEdiType(EdiInvoiceTypeSql())), "'", "''") + "'";
	invoice_macro = StringUtil::Replace(invoice_macro, "@INVOICE_STRUCTURE@", structure);
	for (idx_t i = 0; READ_MACROS[i].name != nullptr; i++) {
		auto def = READ_MACROS[i];
		if (i == 1) {
			def.macro = invoice_macro.c_str();
		}
		auto info = DefaultTableFunctionGenerator::CreateTableMacroInfo(def);
		info->descriptions.push_back(MacroDoc(docs[i], {examples[i]},
		                                      {"files", "format", "ignore_errors", "maximum_object_size",
		                                       "include_raw"}));
		loader.RegisterFunction(*info);
	}
}

} // namespace duckdb
