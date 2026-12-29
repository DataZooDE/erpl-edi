// read_document and the class readers (read_invoice, read_despatch_advice, ...): table functions over DuckDB's file
// system. Every class reader is built from its ClassSpec (edi_classes_sql, ADR 0008 decision 1).

#include "erpl_edi_functions.hpp"
#include "erpl_edi_banner.hpp"
#include "edi_doc.hpp"
#include "edi_files.hpp"
#include "edi_types.hpp"
#include "edi_classes_sql.hpp"
#include "edi_llm_sql.hpp"

#include "edi_document.hpp"
#include "edi_xml.hpp"

#include "duckdb/common/vector_operations/vector_operations.hpp"
#include "duckdb/main/extension_helper.hpp"
#include "edi_invoice_value.hpp"
#include "edi_segments_value.hpp"
#include "duckdb/common/file_system.hpp"
#include "duckdb/function/table_function.hpp"
#include "duckdb/main/extension/extension_loader.hpp"
#include "utf8proc_wrapper.hpp"

#include <algorithm>
#include <atomic>
#include <mutex>

namespace duckdb {

namespace {

// --- the scan ---------------------------------------------------------------------
//
// read_document and every class reader are one table function each (not macros over an internal scan), so
// a wrong argument names the function the user called and a misspelt parameter is reported by name.
// A class reader builds its columns in C++ from the mapped model, strictly: a value that does not convert is NULL
// plus a map.value warning, never a silent NULL.

//! Kinds of output column; a class reader's fields are ClassField with their child index.
enum class Col { Filename, DocumentIndex, Status, Format, Syntax, Container, Version, Profile, Class, SpecificationId,
	             Document, Raw, Segments, Warnings, Error, ClassField, Extraction };

const char *const FORMATS[] = {"auto", "zugferd", "xrechnung", "peppol", "order-x", "ksef",
                               "cii",  "ubl",     "edifact",   "x12",    nullptr};

constexpr idx_t DEFAULT_MAXIMUM_OBJECT_SIZE = 16 * 1024 * 1024;
//! A chunk stops taking new files once its files read and its rows keep this many bytes (memory is bounded by
//! bytes, not only by rows: 2048 rows of 16 MiB documents would be 32 GiB).
constexpr idx_t CHUNK_BYTE_BUDGET = 64 * 1024 * 1024;

//! Which class a registered reader is for.
struct ClassFunctionInfo : public TableFunctionInfo {
	explicit ClassFunctionInfo(const ClassSpec &spec) : spec(spec) {
	}
	const ClassSpec &spec;
};

struct ReadBindData : public TableFunctionData {
	string caller; // read_document / read_<class>
	const ClassSpec *cls = nullptr; // nullptr: read_document
	vector<string> files;
	string format = "auto";
	bool ignore_errors = false;
	idx_t maximum_object_size = DEFAULT_MAXIMUM_OBJECT_SIZE;
	bool include_raw = false;
	bool include_segments = false;
	vector<std::pair<Col, idx_t>> columns;
	LogicalType class_type;
	LlmOptions llm; // ADR 0010: read_invoice and read_document only
};

struct ReadGlobalState : public GlobalTableFunctionState {
	std::atomic<idx_t> next_file {0};
	idx_t max_threads = 1;
	vector<column_t> column_ids;
	bool need_document = false, need_raw = false, need_segments = false;
	//! read_document runs the class reader's value checks (map.value, map.missing) when status or warnings is
	//! selected, so one file has one status in both functions.
	bool need_value_checks = false;
	//! llm := 'fallback': the provider access of this execution (the secret resolved when the scan starts).
	shared_ptr<const LlmSession> llm;
	idx_t MaxThreads() const override {
		return max_threads;
	}
};

struct ReadRow {
	string filename;
	bool failed = false;
	int64_t document_index = -1; // -1: the file failed as a whole (NULL); a failed EDI message keeps its index
	edi::Detection detection;
	string status;
	Value value; // a class reader: the class struct (NULL when the document is of another class)
	string document_json, raw_json;
	//! include_segments: the message and where its segments stand; null for anything but a readable EDI message.
	std::shared_ptr<const edi::EdiSegments> segments;
	vector<edi::Diagnostic> warnings;
	edi::Diagnostic error;
	bool extracted = false; // the invoice came from the LLM (status 'extracted')
	bool llm = false;       // the LLM was asked: the extraction column is filled
	Value extraction;       // the extraction column of such a row
};

struct ReadLocalState : public LocalTableFunctionState {
	vector<ReadRow> rows;
	idx_t pos = 0;
};

Value StrOrNull(const string &s) {
	return s.empty() ? Value(LogicalType::VARCHAR) : Value(ValidUtf8(s));
}


unique_ptr<FunctionData> ReadBind(ClientContext &context, TableFunctionBindInput &input,
                                  vector<LogicalType> &return_types, vector<Identifier> &names, const ClassSpec *cls) {
	auto bind = make_uniq<ReadBindData>();
	bind->cls = cls;
	bind->caller = cls ? cls->function : "read_document";
	// The raw column exists only with include_raw (never a silently NULL column): read_document has it by
	// default, a class reader (wide rows, typically SELECT *) as its spec says, false for all of them. It is built
	// only when the query selects it.
	bind->include_raw = !cls; // a class reader has no raw column by default
	bool allow_empty = false;
	for (auto &kv : input.named_parameters) {
		auto key = StringUtil::Lower(kv.first.GetIdentifierName());
		if (kv.second.IsNull()) {
			throw BinderException("%s: %s must not be NULL [read.option]", bind->caller, key);
		}
		if (key == "format") {
			bind->format = StringUtil::Lower(kv.second.ToString());
		} else if (key == "ignore_errors") {
			bind->ignore_errors = BooleanValue::Get(kv.second);
		} else if (key == "maximum_object_size") {
			auto v = kv.second.GetValue<int64_t>();
			if (v <= 0) {
				throw BinderException("%s: maximum_object_size must be a positive number of bytes, got %lld "
				                      "[read.option]",
				                      bind->caller, (long long)v);
			}
			bind->maximum_object_size = static_cast<idx_t>(v);
		} else if (key == "include_raw") {
			bind->include_raw = BooleanValue::Get(kv.second);
		} else if (key == "include_segments") {
			bind->include_segments = BooleanValue::Get(kv.second);
		} else if (key == "allow_empty") {
			allow_empty = BooleanValue::Get(kv.second);
		} else if (IsLlmOption(key)) {
			if (cls && string(cls->info->name) != "invoice") {
				throw BinderException("%s: %s is an argument of read_invoice and read_document only [read.option]",
				                      bind->caller, key);
			}
			LlmParseOption(bind->caller, key, kv.second, bind->llm);
		}
	}
	bool known = false;
	string list;
	for (auto f = FORMATS; *f; f++) {
		known |= bind->format == *f;
		list += (list.empty() ? "" : ", ") + string(*f);
	}
	if (!known) {
		throw BinderException("%s: unknown format '%s' (use one of: %s) [read.option]", bind->caller, bind->format,
		                      list);
	}
	// before the files: a usage mistake of the llm arguments names itself, and nothing is listed or sent
	LlmBindCheck(context, bind->caller, bind->format, bind->llm);
	bind->files = ResolvePaths(context, input.inputs[0], bind->caller, allow_empty);

	auto add = [&](const char *name, Col col, LogicalType type) {
		names.emplace_back(Identifier(name));
		return_types.push_back(std::move(type));
		bind->columns.emplace_back(col, 0);
	};
	add("filename", Col::Filename, LogicalType::VARCHAR);
	add("document_index", Col::DocumentIndex, LogicalType::BIGINT);
	add("status", Col::Status, LogicalType::VARCHAR);
	add("format", Col::Format, LogicalType::VARCHAR);
	add("syntax", Col::Syntax, LogicalType::VARCHAR);
	add("container", Col::Container, LogicalType::VARCHAR);
	add("version", Col::Version, LogicalType::VARCHAR);
	add("profile", Col::Profile, LogicalType::VARCHAR);
	if (cls) {
		bind->class_type = cls->type();
		auto &children = StructType::GetChildTypes(bind->class_type);
		for (idx_t i = 0; i < children.size(); i++) {
			names.emplace_back(Identifier(children[i].first));
			return_types.push_back(children[i].second);
			bind->columns.emplace_back(Col::ClassField, i);
		}
	} else {
		add("class", Col::Class, LogicalType::VARCHAR);
		add("specification_id", Col::SpecificationId, LogicalType::VARCHAR);
		add("document", Col::Document, LogicalType::VARIANT());
	}
	if (bind->include_raw) {
		add("raw", Col::Raw, LogicalType::VARIANT());
	}
	if (bind->include_segments) {
		add("segments", Col::Segments, SegmentsType());
	}
	add("warnings", Col::Warnings, LogicalType::LIST(DiagnosticType()));
	add("error", Col::Error, DiagnosticType());
	if (bind->llm.mode != "off") { // only then (ADR 0004: a new top-level column breaks stored tables)
		add("extraction", Col::Extraction, ExtractionType());
	}
	return std::move(bind);
}

unique_ptr<FunctionData> ReadDocumentBind(ClientContext &context, TableFunctionBindInput &input,
                                          vector<LogicalType> &return_types, vector<Identifier> &names) {
	return ReadBind(context, input, return_types, names, nullptr);
}

unique_ptr<FunctionData> ReadClassBind(ClientContext &context, TableFunctionBindInput &input,
                                       vector<LogicalType> &return_types, vector<Identifier> &names) {
	return ReadBind(context, input, return_types, names, &input.info->Cast<ClassFunctionInfo>().spec);
}

unique_ptr<GlobalTableFunctionState> ReadInitGlobal(ClientContext &context, TableFunctionInitInput &input) {
	auto &bind = input.bind_data->Cast<ReadBindData>();
	auto state = make_uniq<ReadGlobalState>();
	state->max_threads = MaxValue<idx_t>(1, bind.files.size());
	if (bind.llm.Enabled()) { // the thread is the permit (ADR 0010 decision 8)
		state->max_threads = MaxValue<idx_t>(1, MinValue<idx_t>(bind.files.size(), bind.llm.concurrency));
		state->llm = LlmResolve(context, bind.caller, bind.llm);
	}
	state->column_ids = input.column_ids;
	for (auto id : state->column_ids) {
		if (id < bind.columns.size()) {
			state->need_document |= bind.columns[id].first == Col::Document;
			state->need_raw |= bind.columns[id].first == Col::Raw;
			state->need_segments |= bind.columns[id].first == Col::Segments;
			state->need_value_checks |= !bind.cls && (bind.columns[id].first == Col::Status ||
			                                               bind.columns[id].first == Col::Warnings);
		}
	}
	// document and raw are VARIANT built from JSON: the JSON -> VARIANT cast comes with the json extension
	// (statically linked in the release builds; autoloaded only when these columns are selected).
	auto &db = DatabaseInstance::GetDatabase(context);
	if ((state->need_document || state->need_raw) && !db.ExtensionIsLoaded("json")) {
		ExtensionHelper::TryAutoLoadExtension(context, "json");
	}
	if ((state->need_document || state->need_raw) && !db.ExtensionIsLoaded("json")) {
		throw InvalidInputException("%s: the document and raw columns need DuckDB's json extension; run INSTALL "
		                            "json; LOAD json; or leave these columns out [read.json]",
		                            bind.caller);
	}
	return std::move(state);
}

unique_ptr<LocalTableFunctionState> ReadInitLocal(ExecutionContext &, TableFunctionInitInput &,
                                                  GlobalTableFunctionState *) {
	return make_uniq<ReadLocalState>();
}

bool FormatMatches(const string &want, const edi::Detection &d) {
	return want == "auto" || d.format == want || d.syntax == want;
}

string Article(const string &word) {
	return (!word.empty() && string("aeiou").find(word[0]) != string::npos ? "an " : "a ") + word;
}

//! The warning of a class reader's row whose document is of another class (or of none).
edi::Diagnostic NotAClass(const ClassSpec &spec, const edi::Detection &d) {
	edi::Diagnostic w;
	w.kind = edi::DiagKind::Mapping;
	w.severity = edi::Severity::Warning;
	w.rule = spec.not_rule;
	auto columns = string(spec.info->noun) + " columns are NULL";
	if (d.format == "none") {
		w.message = "the PDF has no embedded e-invoice; " + columns;
	} else if (d.document_class.empty()) {
		w.message = edi::DescribeUnknownXml(d) + "; " + columns;
	} else {
		w.message = edi::ClassWithArticle(d.document_class) + " (" + d.format + "), not " +
		            edi::ClassWithArticle(spec.info->name) + "; " + columns + " (see read_document)";
	}
	return w;
}

bool HasWarnings(const vector<edi::Diagnostic> &warnings) {
	for (auto &w : warnings) {
		if (w.severity != edi::Severity::Info) {
			return true;
		}
	}
	return false;
}

//! ok | warning | extracted | unmapped | not_a_<class> | unrecognised | error (see the README).
string Status(const ReadBindData &bind, const ReadRow &row, bool mapped) {
	auto &d = row.detection;
	if (d.document_class.empty()) {
		return "unrecognised"; // a PDF without an e-invoice, XML that is no business document
	}
	if (bind.cls && d.document_class != bind.cls->info->name) {
		return bind.cls->not_status;
	}
	if (!mapped) {
		return "unmapped";
	}
	if (row.extracted) {
		return "extracted"; // always, whatever the warnings (ADR 0010, F1)
	}
	return HasWarnings(row.warnings) ? "warning" : "ok";
}

void ErrorRow(const ReadBindData &bind, const string &path, edi::Diagnostic d, vector<ReadRow> &rows) {
	if (!bind.ignore_errors) {
		auto where = d.location.empty() ? "" : " at " + d.location;
		throw InvalidInputException("%s: %s: %s [%s]%s (use ignore_errors := true to get an error row instead)",
		                            bind.caller, path, d.message, d.rule, where);
	}
	ReadRow row;
	row.filename = path;
	row.failed = true;
	row.status = "error";
	row.error = std::move(d);
	rows.push_back(std::move(row));
}

//! Parse one file into rows; returns its input bytes plus what its rows keep (for the chunk budget).
idx_t ParseFile(ClientContext &context, const ReadBindData &bind, const ReadGlobalState &global, const string &path,
                vector<ReadRow> &rows) {
	// Cancellation stops the query: never an error row, never the next (possibly remote) file.
	if (context.IsInterrupted()) {
		throw InterruptException();
	}
	idx_t size = 0;
	try {
		auto bytes = ReadWholeFile(context, path, bind.maximum_object_size);
		size = bytes.size();
		edi::ParseContext ctx(FileLimits(context, bind.maximum_object_size, bytes.size()));
		ctx.SetCancelCheck([&context] { return context.IsInterrupted(); });
		edi::ParseOptions options;
		options.format = bind.format;
		options.include_raw = global.need_raw;
		options.include_segments = global.need_segments;
		options.document_json = global.need_document;
		options.wanted_class = bind.cls ? bind.cls->info->name : string();
		auto docs = edi::ParseDocuments(edi::ByteView(bytes), ctx, options);
		int64_t index = 0;
		vector<ReadRow> parsed;
		// format := 'edifact' / 'x12' filters the messages of an EDI file (ADR 0006, decision 9); a file without one
		// matching message fails like any other format mismatch. document_index stays the position in the file.
		bool filter_messages = (bind.format == "edifact" || bind.format == "x12") && !docs.empty() &&
		                       docs[0].detection.container == "edi" &&
		                       std::any_of(docs.begin(), docs.end(), [&](const edi::ParsedDocument &d) {
			                       return FormatMatches(bind.format, d.detection);
		                       });
		for (auto &doc : docs) {
			if (filter_messages && !FormatMatches(bind.format, doc.detection)) {
				index++;
				continue;
			}
			if (!FormatMatches(bind.format, doc.detection)) {
				edi::Diagnostic d;
				d.kind = edi::DiagKind::Parse;
				d.rule = "detect.format_mismatch";
				auto found = doc.detection.format == "none"      ? string("no e-invoice")
				             : doc.detection.format.empty() ? string("no known document")
				                                            : Article(doc.detection.format) + " document";
				d.message = "format := '" + bind.format + "' was requested, but the file holds " + found +
				            "; format := insists on a format, to filter use WHERE format = '" + bind.format + "'";
				throw edi::EdiError(std::move(d));
			}
			if (doc.failed) { // one EDI message (ADR 0006, decision 6): the others of the file are still read
				if (!bind.ignore_errors) {
					auto where = doc.error.location.empty() ? "" : " at " + doc.error.location;
					throw InvalidInputException("%s: %s: message %d: %s [%s]%s (use ignore_errors := true to get an "
					                            "error row instead)",
					                            bind.caller, path, index, doc.error.message, doc.error.rule, where);
				}
				ReadRow row;
				row.filename = path;
				row.failed = true;
				row.status = "error";
				row.document_index = index++;
				row.detection = std::move(doc.detection);
				row.warnings = std::move(doc.warnings);
				row.error = std::move(doc.error);
				if (bind.cls) {
					row.value = Value(bind.class_type);
				}
				parsed.push_back(std::move(row));
				continue;
			}
			// ADR 0010 decision 2: only a clean "PDF without an e-invoice" goes to the provider, and only with
			// llm := 'fallback'. Read errors, encrypted or damaged PDFs and unknown files threw above.
			bool extracted = false, asked = false;
			Value llm_value;
			if (global.llm && doc.detection.format == "none" && doc.detection.container == "pdf") {
				auto read = LlmRead(context, *global.llm, bind.llm, bytes);
				auto &ex = read.extraction;
				asked = true;
				llm_value = ExtractionValue(*global.llm, &read);
				// the model's answer (map.value, llm.schema, map.totals), the helper's notes (llm.no_text), then the
				// rating (llm.not_on_page, llm.low_confidence)
				for (auto &w : ex.warnings) {
					doc.warnings.push_back(std::move(w));
				}
				for (auto &w : read.notes) {
					doc.warnings.push_back(std::move(w));
				}
				for (auto &w : read.confidence.warnings) {
					doc.warnings.push_back(std::move(w));
				}
				if (ex.document_kind == "other") { // the model says: no invoice; the row stays unrecognised
					edi::Diagnostic d;
					d.kind = edi::DiagKind::Llm;
					d.severity = edi::Severity::Info;
					d.rule = "llm.not_an_invoice";
					d.message = "the model read the PDF as no invoice; nothing was extracted";
					doc.warnings.push_back(std::move(d));
				} else {
					doc.detection.document_class = "invoice";
					doc.invoice = std::make_shared<const edi::Invoice>(std::move(ex.invoice));
					if (global.need_document) {
						doc.document_json = edi::InvoiceToJson(*doc.invoice);
					}
					extracted = true;
				}
			}
			ReadRow row;
			row.filename = path;
			row.document_index = index++;
			row.extracted = extracted;
			row.llm = asked;
			row.extraction = std::move(llm_value);
			row.detection = std::move(doc.detection);
			row.document_json = std::move(doc.document_json);
			row.raw_json = std::move(doc.raw_json);
			row.segments = std::move(doc.segments);
			row.warnings = std::move(doc.warnings);
			bool mapped = HasModel(doc);
			// the spec of the document's own class: the reader's, or for read_document the one that reads it
			const ClassSpec *spec = bind.cls ? bind.cls : FindClassSpec(row.detection.document_class);
			bool own_class = spec && row.detection.document_class == spec->info->name;
			if (bind.cls) {
				if (own_class && mapped) {
					row.value = spec->to_value(*spec, doc, bind.class_type, row.warnings, &context);
					spec->check_minimum(*spec, doc, row.warnings);
				} else {
					row.value = Value(bind.class_type);
					if (!own_class) {
						row.warnings.push_back(NotAClass(*spec, row.detection));
					}
				}
				// A document of the reader's class that we cannot map yet (KSeF FA(2)) is a warning here, not a note:
				// its class columns are NULL.
				for (auto &w : row.warnings) {
					if (w.rule == "map.not_yet" && own_class) {
						w.severity = edi::Severity::Warning;
					}
				}
			} else if (global.need_value_checks && spec && mapped) {
				spec->to_value(*spec, doc, spec->type(), row.warnings, &context); // the warnings, not the value
				spec->check_minimum(*spec, doc, row.warnings);
			}
			row.status = Status(bind, row, mapped);
			// What the row keeps until the chunk is emitted: the JSON texts, the segments and, roughly, the class Value.
			size += row.raw_json.size() + row.document_json.size();
			if (row.segments) {
				size += SegmentsBytes(*row.segments);
			}
			if (spec && own_class && mapped && (bind.cls || global.need_value_checks)) {
				size += spec->row_bytes(doc);
			}
			parsed.push_back(std::move(row));
		}
		for (auto &r : parsed) {
			rows.push_back(std::move(r));
		}
	} catch (edi::EdiError &e) {
		if (e.diag.rule == "limit.cancelled") {
			throw InterruptException();
		}
		ErrorRow(bind, path, e.diag, rows);
	} catch (Exception &) {
		throw; // DuckDB's own (interrupt, out of memory from the buffer manager, ...): never an error row
	} catch (std::bad_alloc &) {
		// Safety net: the core charges its budgets, but a library allocation can still fail.
		if (!bind.ignore_errors) {
			throw OutOfMemoryException("%s: %s: out of memory while parsing [limit.memory]", bind.caller, path);
		}
		edi::Diagnostic d;
		d.kind = edi::DiagKind::Limit;
		d.rule = "limit.memory";
		d.message = "out of memory while parsing";
		ErrorRow(bind, path, std::move(d), rows);
	} catch (std::exception &e) {
		// Safety net for a core invariant violation: name it, keep the scan going under ignore_errors.
		string what = e.what();
		if (what.size() > 200) {
			what = what.substr(0, 200) + "..."; // CONTRACTS §4: no unbounded text in errors
		}
		if (!bind.ignore_errors) {
			throw InternalException("%s: %s: internal error while parsing: %s", bind.caller, path, what);
		}
		edi::Diagnostic d;
		d.kind = edi::DiagKind::Parse;
		d.rule = "internal";
		d.message = "internal error while parsing: " + what + " (please report it)";
		ErrorRow(bind, path, std::move(d), rows);
	}
	return size;
}

void ReadFunction(ClientContext &context, TableFunctionInput &input, DataChunk &output) {
	auto &bind = input.bind_data->Cast<ReadBindData>();
	auto &global = input.global_state->Cast<ReadGlobalState>();
	auto &local = input.local_state->Cast<ReadLocalState>();

	// The rows of this chunk are moved out of the per-file buffer, so a chunk can span files.
	vector<ReadRow> rows;
	idx_t chunk_bytes = 0;
	while (rows.size() < STANDARD_VECTOR_SIZE) {
		if (local.pos >= local.rows.size()) {
			if (!rows.empty() && chunk_bytes >= CHUNK_BYTE_BUDGET) {
				break;
			}
			local.rows.clear();
			local.pos = 0;
			auto i = global.next_file.fetch_add(1);
			if (i >= bind.files.size()) {
				break;
			}
			chunk_bytes += ParseFile(context, bind, global, bind.files[i], local.rows);
			continue;
		}
		rows.push_back(std::move(local.rows[local.pos++]));
	}
	idx_t count = rows.size();
	vector<ReadRow *> chunk;
	for (auto &r : rows) {
		chunk.push_back(&r);
	}

	Vector json(LogicalType::JSON(), MaxValue<idx_t>(count, 1));
	FlatVector::SetSize(json, count);
	for (idx_t j = 0; j < global.column_ids.size(); j++) {
		auto id = global.column_ids[j];
		auto &vec = output.data[j];
		if (id >= bind.columns.size()) {
			vec.SetVectorType(VectorType::CONSTANT_VECTOR);
			ConstantVector::SetNull(vec, true);
			continue;
		}
		auto col = bind.columns[id];
		if (col.first == Col::Document || col.first == Col::Raw) {
			auto data = FlatVector::GetDataMutable<string_t>(json);
			auto &validity = FlatVector::ValidityMutable(json);
			validity.SetAllValid(count);
			for (idx_t r = 0; r < count; r++) {
				auto &text = col.first == Col::Document ? chunk[r]->document_json : chunk[r]->raw_json;
				if (text.empty()) {
					validity.SetInvalid(r);
				} else {
					data[r] = StringVector::AddString(json, text);
				}
			}
			VectorOperations::Cast(context, json, vec, count);
			continue;
		}
		if (col.first == Col::Segments) {
			vector<const edi::EdiSegments *> segments;
			for (auto row : chunk) {
				segments.push_back(row->segments.get());
			}
			WriteSegments(vec, segments);
			continue;
		}
		for (idx_t r = 0; r < count; r++) {
			auto &row = *chunk[r];
			auto &d = row.detection;
			Value v;
			switch (col.first) {
			case Col::Filename:
				v = Value(ValidUtf8(row.filename));
				break;
			case Col::DocumentIndex:
				v = row.document_index < 0 ? Value(LogicalType::BIGINT) : Value::BIGINT(row.document_index);
				break;
			case Col::Status:
				v = Value(row.status);
				break;
			case Col::Format:
				v = StrOrNull(d.format);
				break;
			case Col::Syntax:
				v = StrOrNull(d.syntax);
				break;
			case Col::Container:
				v = StrOrNull(d.container);
				break;
			case Col::Version:
				v = StrOrNull(d.version);
				break;
			case Col::Profile:
				v = StrOrNull(d.profile);
				break;
			case Col::Class:
				v = StrOrNull(d.document_class);
				break;
			case Col::SpecificationId:
				v = StrOrNull(d.specification_id);
				break;
			case Col::Warnings: {
				vector<Value> warnings;
				for (auto &w : row.warnings) {
					warnings.push_back(DiagnosticValue(w));
				}
				v = Value::LIST(DiagnosticType(), std::move(warnings));
				break;
			}
			case Col::Error:
				v = row.failed ? DiagnosticValue(row.error) : Value(DiagnosticType());
				break;
			case Col::Extraction:
				v = row.llm ? row.extraction : Value(ExtractionType());
				break;
			case Col::ClassField:
				v = row.failed || row.value.IsNull() ? Value(StructType::GetChildType(bind.class_type, col.second))
				                                     : StructValue::GetChildren(row.value)[col.second];
				break;
			default:
				break;
			}
			vec.SetValue(r, v);
		}
	}
	// 2.0: vectors carry their own size (IS NULL and friends read it), not only the chunk
	output.SetChildCardinality(count);
}

TableFunctionSet ReadSet(const char *name, table_function_bind_t bind, const ClassSpec *spec = nullptr) {
	TableFunctionSet set(name);
	for (auto &arg : vector<LogicalType> {LogicalType::VARCHAR, LogicalType::LIST(LogicalType::VARCHAR)}) {
		TableFunction f(Identifier(name), vector<LogicalType> {arg}, EDI_GUARD(ReadFunction), bind, ReadInitGlobal,
		                ReadInitLocal);
		f.projection_pushdown = true;
		if (spec) {
			f.function_info = make_shared_ptr<ClassFunctionInfo>(*spec);
		}
		// 2.0: optional named parameters are typed **kwargs on the signature (as read_csv).
		f.GetSignature().WithTypedKwargs(Identifier("options"), [](auto &kwargs) {
			kwargs.Add(Identifier("format"), LogicalType::VARCHAR);
			kwargs.Add(Identifier("ignore_errors"), LogicalType::BOOLEAN);
			kwargs.Add(Identifier("allow_empty"), LogicalType::BOOLEAN);
			kwargs.Add(Identifier("maximum_object_size"), LogicalType::BIGINT);
			kwargs.Add(Identifier("include_raw"), LogicalType::BOOLEAN);
			kwargs.Add(Identifier("include_segments"), LogicalType::BOOLEAN);
			// LLM extraction (ADR 0010): typed on every reader, so the readers other than read_invoice and
			// read_document refuse them with [read.option] in their bind instead of an unnamed parameter error.
			kwargs.Add(Identifier("llm"), LogicalType::VARCHAR);
			kwargs.Add(Identifier("llm_secret"), LogicalType::VARCHAR);
			kwargs.Add(Identifier("llm_model"), LogicalType::VARCHAR);
			kwargs.Add(Identifier("llm_input"), LogicalType::VARCHAR);
			kwargs.Add(Identifier("llm_concurrency"), LogicalType::BIGINT);
			kwargs.Add(Identifier("llm_timeout"), LogicalType::DOUBLE);
			kwargs.Add(Identifier("llm_max_pages"), LogicalType::BIGINT);
			kwargs.Add(Identifier("llm_min_confidence"), LogicalType::DOUBLE);
		});
		set.AddFunction(std::move(f));
	}
	return set;
}

} // namespace

void RegisterReadFunctions(ExtensionLoader &loader) {
	RegisterEdiTypes(loader);
	vector<string> params = {"files",       "format",           "ignore_errors", "allow_empty",
	                         "maximum_object_size", "include_raw", "include_segments"};
	RegisterDocTableFunctionSet(
	    loader, ReadSet("read_document", EDI_GUARD(ReadDocumentBind)),
	    "Read business documents (ZUGFeRD/Factur-X PDF or XML, XRechnung CII/UBL, Peppol BIS UBL, and the "
	    "formats detected but not mapped yet) from a path, a glob (with {a,b} alternatives) or a list of paths, "
	    "through DuckDB's file system (local, s3://, https://, ...). One row per business document: status "
	    "(ok, warning, unmapped, unrecognised, error), the detected format, syntax, container, version, profile "
	    "and class, the canonical document as VARIANT, the raw source tree as VARIANT (a column unless include_raw := false), "
	    "with include_segments := true the segments of an EDI message with their section, line and groups, "
	    "warnings, and with ignore_errors := true an error row instead of a failed query. The format is detected "
	    "from the content, never from the file name.",
	    {"SELECT filename, status, format, profile, document.number::VARCHAR FROM read_document('inbox/**', "
	     "ignore_errors := true)"},
	    params);
	for (auto &spec : ClassSpecs()) {
		RegisterDocTableFunctionSet(loader, ReadSet(spec.function, EDI_GUARD(ReadClassBind), &spec), spec.description,
		                            {spec.example}, params);
	}
}

} // namespace duckdb
