// Scalars over BLOB / VARCHAR content (compose with read_blob): document_detect, document_parse,
// pdf_attachments; and the erpl_edi_model() catalogue.

#include "edi_write_ksef.hpp"
#include "erpl_edi_functions.hpp"
#include "erpl_edi_banner.hpp"
#include "edi_doc.hpp"
#include "edi_files.hpp"
#include "edi_types.hpp"
#include "edi_classes_sql.hpp"

#include "edi_document.hpp"
#include "edi_xml.hpp"
#include "edi_pdf.hpp"

#include "duckdb/catalog/default/default_functions.hpp"
#include "duckdb/main/extension/extension_loader.hpp"
#include "utf8proc_wrapper.hpp"

namespace duckdb {

namespace {

//! Cancellation stops the query (DuckDB's InterruptException); it is never a value or an error text.
void RethrowIfCancelled(const edi::EdiError &e) {
	if (e.diag.rule == "limit.cancelled") {
		throw InterruptException();
	}
}

//! The scan's safety net, for the scalars: an allocation failure or a broken core invariant
//! becomes a named rule (bounded text), never a crash or an unnamed internal error.
string SafetyNetMessage(const std::exception &e) {
	if (dynamic_cast<const std::bad_alloc *>(&e)) {
		return "out of memory while parsing [limit.memory]";
	}
	string what = e.what();
	if (what.size() > 200) {
		what = what.substr(0, 200) + "...";
	}
	return "internal error while parsing: " + what + " [internal]";
}

string RuleMessage(const edi::EdiError &e) {
	return string(e.diag.message) + " [" + e.diag.rule + "]" + (e.diag.location.empty() ? "" : " at " + e.diag.location);
}

LogicalType DetectType() {
	child_list_t<LogicalType> c;
	for (auto name : {"format", "syntax", "container", "version", "profile", "class", "specification_id", "error"}) {
		c.emplace_back(name, LogicalType::VARCHAR);
	}
	return LogicalType::STRUCT(std::move(c));
}

LogicalType AttachmentsType() {
	child_list_t<LogicalType> c;
	c.emplace_back("name", LogicalType::VARCHAR);
	c.emplace_back("mime", LogicalType::VARCHAR);
	c.emplace_back("relationship", LogicalType::VARCHAR);
	c.emplace_back("description", LogicalType::VARCHAR);
	c.emplace_back("size", LogicalType::BIGINT);
	c.emplace_back("content", LogicalType::BLOB);
	return LogicalType::LIST(LogicalType::STRUCT(std::move(c)));
}

Value Str(string s) {
	if (s.empty()) {
		return Value(LogicalType::VARCHAR);
	}
	if (Utf8Proc::Analyze(s.data(), s.size()) == UnicodeType::INVALID) {
		return Value(edi::SanitizeUtf8(s.data(), s.size())); // the core's repair: U+FFFD
	}
	return Value(std::move(s));
}

//! The parse context of one scalar call: the core's input limit (64 MiB), a decode budget that follows the
//! input size (as for files), and the query's interrupt state.
edi::ParseContext ScalarContext(ExpressionState &state, idx_t size) {
	auto limits = FileLimits(state.GetContext(), edi::Limits().max_input_bytes, size);
	limits.input_hint = "the document_* and pdf_* functions take at most 64 MiB; read a larger file with "
	                    "read_document(path, maximum_object_size := ...)";
	edi::ParseContext ctx(limits);
	auto &context = state.GetContext();
	ctx.SetCancelCheck([&context] { return context.IsInterrupted(); });
	return ctx;
}

//! Row-wise helper: NULL in, NULL out; fn(bytes) -> Value otherwise.
template <class FN>
void ForEachRow(DataChunk &args, Vector &result, FN &&fn) {
	auto count = args.size();
	auto &input = args.data[0];
	for (idx_t i = 0; i < count; i++) {
		auto v = input.GetValue(i);
		if (v.IsNull()) {
			result.SetValue(i, Value(result.GetType()));
			continue;
		}
		auto bytes = v.type().id() == LogicalTypeId::BLOB ? StringValue::Get(v) : v.ToString();
		result.SetValue(i, fn(bytes));
	}
	if (args.AllConstant()) {
		result.SetVectorType(VectorType::CONSTANT_VECTOR);
	}
}

void DetectFun(DataChunk &args, ExpressionState &state, Vector &result) {
	ForEachRow(args, result, [&](const string &bytes) {
		child_list_t<Value> s;
		try {
			auto ctx = ScalarContext(state, bytes.size());
			edi::ParseOptions opt;
			opt.include_raw = false;
			opt.map = false; // detection only
			auto docs = edi::ParseDocuments(edi::ByteView(bytes), ctx, opt);
			auto &d = docs.at(0).detection;
			// Well-formed but not a business document we know: say so, as for non-XML input.
			auto error = d.format == "unknown"
			                 ? Value(edi::DescribeUnknownXml(d) + " [detect.unknown]")
			                 : Value(LogicalType::VARCHAR);
			s = {{"format", Str(d.format)},           {"syntax", Str(d.syntax)},
			     {"container", Str(d.container)},     {"version", Str(d.version)},
			     {"profile", Str(d.profile)},         {"class", Str(d.document_class)},
			     {"specification_id", Str(d.specification_id)}, {"error", error}};
		} catch (edi::EdiError &e) {
			RethrowIfCancelled(e);
			s = {{"format", Value("unknown")},          {"syntax", Value(LogicalType::VARCHAR)},
			     {"container", Value(LogicalType::VARCHAR)}, {"version", Value(LogicalType::VARCHAR)},
			     {"profile", Value(LogicalType::VARCHAR)},   {"class", Value(LogicalType::VARCHAR)},
			     {"specification_id", Value(LogicalType::VARCHAR)}, {"error", Value(RuleMessage(e))}};
		} catch (Exception &) {
			throw; // DuckDB's own (interrupt, ...)
		} catch (std::exception &e) {
			s = {{"format", Value("unknown")},          {"syntax", Value(LogicalType::VARCHAR)},
			     {"container", Value(LogicalType::VARCHAR)}, {"version", Value(LogicalType::VARCHAR)},
			     {"profile", Value(LogicalType::VARCHAR)},   {"class", Value(LogicalType::VARCHAR)},
			     {"specification_id", Value(LogicalType::VARCHAR)}, {"error", Value(SafetyNetMessage(e))}};
		}
		return Value::STRUCT(std::move(s));
	});
}

void ParseJsonFun(DataChunk &args, ExpressionState &state, Vector &result) {
	ForEachRow(args, result, [&](const string &bytes) {
		try {
			auto ctx = ScalarContext(state, bytes.size());
			edi::ParseOptions opt;
			opt.include_raw = false;
			auto docs = edi::ParseDocuments(edi::ByteView(bytes), ctx, opt);
			auto &doc = docs.at(0);
			if (doc.failed) { // the first message of an EDI file cannot be read
				throw edi::EdiError(doc.error);
			}
			if (doc.document_json.empty()) {
				auto &d = doc.detection;
				if (d.format == "none") {
					throw InvalidInputException("document_parse: the PDF has no embedded e-invoice [detect.unknown]");
				}
				if (d.document_class.empty()) {
					throw InvalidInputException("document_parse: %s [detect.unknown]", edi::DescribeUnknownXml(d));
				}
				auto cls = d.document_class;
				auto article = string("aeiou").find(cls[0]) != string::npos ? "an " : "a ";
				throw InvalidInputException("document_parse: no canonical model yet for %s%s (%s%s) [map.not_yet]; "
				                            "read_document returns its source tree in the raw column",
				                            article, cls, d.format, d.version.empty() ? "" : " " + d.version);
			}
			return Str(doc.document_json);
		} catch (edi::EdiError &e) {
			RethrowIfCancelled(e);
			throw InvalidInputException("document_parse: %s", RuleMessage(e));
		} catch (Exception &) {
			throw;
		} catch (std::exception &e) {
			throw InvalidInputException("document_parse: %s", SafetyNetMessage(e));
		}
	});
}

void AttachmentsFun(DataChunk &args, ExpressionState &state, Vector &result) {
	auto child = ListType::GetChildType(AttachmentsType());
	ForEachRow(args, result, [&](const string &bytes) {
		// A mixed BLOB column (mail attachments): anything that is not a PDF has no attachments.
		if (!edi::LooksLikePdf(edi::ByteView(bytes))) {
			return Value(LogicalType::LIST(child));
		}
		try {
			auto ctx = ScalarContext(state, bytes.size());
			auto info = edi::ReadPdf(edi::ByteView(bytes), ctx);
			vector<Value> out;
			for (auto &a : info.attachments) {
				child_list_t<Value> s;
				s.emplace_back("name", Str(a.name));
				s.emplace_back("mime", Str(a.mime));
				s.emplace_back("relationship", Str(a.relationship));
				s.emplace_back("description", Str(a.description));
				// An attachment that could not be decoded (too large, broken stream) has NULL size and content.
				s.emplace_back("size", a.decoded ? Value::BIGINT(static_cast<int64_t>(a.content.size()))
				                                 : Value(LogicalType::BIGINT));
				s.emplace_back("content", a.decoded ? Value::BLOB(const_data_ptr_cast(a.content.data()), a.content.size())
				                                    : Value(LogicalType::BLOB));
				out.push_back(Value::STRUCT(std::move(s)));
			}
			return Value::LIST(child, std::move(out));
		} catch (edi::EdiError &e) {
			RethrowIfCancelled(e);
			throw InvalidInputException("pdf_attachments: %s", RuleMessage(e));
		} catch (Exception &) {
			throw;
		} catch (std::exception &e) {
			throw InvalidInputException("pdf_attachments: %s", SafetyNetMessage(e));
		}
	});
}

// --- erpl_edi_model() ----------------------------------------------------------------

struct ModelRow {
	string cls, path, type;
	EdiModelEntry entry;
};

//! One row per group (STRUCT, STRUCT[]) and per field, in the order of the type.
void Flatten(const string &cls, const string &path, const LogicalType &t, vector<ModelRow> &out) {
	bool list = t.id() == LogicalTypeId::LIST && ListType::GetChildType(t).id() == LogicalTypeId::STRUCT;
	if (t.id() != LogicalTypeId::STRUCT && !list) {
		out.push_back({cls, path, t.ToString(), {}});
		return;
	}
	auto self = list ? path + "[]" : path;
	if (!path.empty()) {
		out.push_back({cls, self, list ? "STRUCT[]" : "STRUCT", {}});
	}
	for (auto &c : StructType::GetChildTypes(list ? ListType::GetChildType(t) : t)) {
		Flatten(cls, self.empty() ? string(c.first) : self + "." + string(c.first), c.second, out);
	}
}

struct ModelState : public GlobalTableFunctionState {
	vector<ModelRow> rows;
	idx_t pos = 0;
};

unique_ptr<FunctionData> ModelBind(ClientContext &, TableFunctionBindInput &, vector<LogicalType> &types,
                                   vector<Identifier> &names) {
	names = {Identifier("class"), Identifier("path"), Identifier("type"), Identifier("business_terms"), Identifier("cardinality"),
	         Identifier("description"), Identifier("ksef"), Identifier("ksef_drop")};
	types = {LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::LIST(LogicalType::VARCHAR),
	         LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::VARCHAR};
	return make_uniq<TableFunctionData>();
}

//! Join the rows of one class's type with its descriptions: every field described once, nothing extra.
void DescribeRows(const string &cls, vector<EdiModelEntry> described, vector<ModelRow> &rows, idx_t first) {
	unordered_map<string, EdiModelEntry> entries;
	for (auto &e : described) {
		auto path = e.path;
		if (!entries.emplace(path, std::move(e)).second) {
			throw InternalException("erpl_edi_model: '%s' of %s is described twice", path, cls);
		}
	}
	for (idx_t i = first; i < rows.size(); i++) {
		auto &r = rows[i];
		auto it = entries.find(r.path);
		if (it == entries.end()) {
			throw InternalException("erpl_edi_model: '%s' of %s has no description", r.path, cls);
		}
		r.entry = std::move(it->second);
		entries.erase(it);
	}
	if (!entries.empty()) {
		throw InternalException("erpl_edi_model: '%s' of %s is described but not a field", entries.begin()->first, cls);
	}
}

unique_ptr<GlobalTableFunctionState> ModelInit(ClientContext &, TableFunctionInitInput &) {
	auto s = make_uniq<ModelState>();
	Flatten("invoice", "", ParseEdiType(EdiInvoiceTypeSql()), s->rows);
	DescribeRows("invoice", EdiInvoiceModelEntries(), s->rows, 0);
	// the E2 classes: type and descriptions from one descriptor table (ADR 0008, decision 3); a preview until E2
	// writing freezes them (decision 18)
	for (auto &spec : ClassSpecs()) {
		if (!spec.info->fields) {
			continue;
		}
		auto first = s->rows.size();
		Flatten(spec.info->name, "", spec.type(), s->rows);
		vector<EdiModelEntry> described;
		for (auto &r : edi::FieldRows(spec.info->fields())) {
			auto top = r.path.find('.') == string::npos;
			described.push_back({r.path, {}, r.cardinality,
			                     top ? r.description + " (preview: fields may still be renamed)" : r.description});
		}
		DescribeRows(spec.info->name, std::move(described), s->rows, first);
	}
	return std::move(s);
}

void ModelFun(ClientContext &, TableFunctionInput &input, DataChunk &output) {
	auto &s = input.global_state->Cast<ModelState>();
	idx_t n = 0;
	for (; s.pos < s.rows.size() && n < STANDARD_VECTOR_SIZE; s.pos++, n++) {
		auto &r = s.rows[s.pos];
		vector<Value> terms;
		for (auto &t : r.entry.terms) {
			terms.emplace_back(t);
		}
		output.SetValue(0, n, Value(r.cls));
		output.SetValue(1, n, Value(r.path));
		output.SetValue(2, n, Value(r.type));
		output.SetValue(3, n, Value::LIST(LogicalType::VARCHAR, std::move(terms)));
		output.SetValue(4, n, Value(r.entry.cardinality));
		output.SetValue(5, n, Value(r.entry.description));
		// what KSeF FA(3) does with an invoice field (ADR 0009 decision 1), and the drop entry that leaves it out;
		// NULL for groups and for the other classes, whose paths are not invoice paths
		const bool skip = r.cls != "invoice" || r.type == "STRUCT" || r.type == "STRUCT[]";
		auto *rule = skip ? nullptr : edi::KsefRuleFor(r.path);
		auto *drop = skip ? nullptr : edi::KsefDropRuleFor(r.path);
		output.SetValue(6, n, rule ? Value(edi::ToString(rule->cls)) : Value());
		output.SetValue(7, n, drop ? Value(drop->pattern) : Value());
	}
	output.SetChildCardinality(n);
}

} // namespace

void RegisterScalarFunctions(ExtensionLoader &loader) {
	vector<ScalarFunction> detect, parse_json;
	for (auto &in : {LogicalType::BLOB, LogicalType::VARCHAR}) {
		detect.push_back(ScalarFunction({in}, DetectType(), EDI_GUARD(DetectFun)));
		parse_json.push_back(ScalarFunction({in}, LogicalType::VARCHAR, EDI_GUARD(ParseJsonFun)));
	}
	RegisterDocScalarFunctionSet(
	    loader, "document_detect", std::move(detect),
	    "Detect what a business document is from its content (BLOB, e.g. from read_blob, or XML text): "
	    "format, syntax, container, version, profile, class and specification_id. Never fails on content: "
	    "unknown or hostile input gives format 'unknown' and the reason in error.",
	    {"SELECT filename, unnest(document_detect(content)) FROM read_blob('inbox/*')"}, {"content"});
	RegisterDocScalarFunctionSet(loader, "__erpl_edi_parse_json", std::move(parse_json), "Internal to document_parse; may change without notice.",
	                             {"SELECT __erpl_edi_parse_json('<x/>')"}, {"content"});
	RegisterDocScalarFunction(
	    loader,
	    ScalarFunction("pdf_attachments", {LogicalType::BLOB}, AttachmentsType(),
	                   EDI_GUARD(AttachmentsFun)),
	    "The embedded files of a PDF (BLOB, e.g. from read_blob): name, mime type, AFRelationship, "
	    "description, size and content (NULL for an attachment that cannot be decoded). NULL for input that is "
	    "not a PDF; fails on an encrypted or broken PDF, naming the rule.",
	    {"SELECT unnest(pdf_attachments(content)) FROM read_blob('invoice.pdf')"}, {"content"});

	auto macro = DefaultFunctionGenerator::CreateInternalMacroInfo(
	    DefaultMacro {DEFAULT_SCHEMA, "document_parse", "(content) AS __erpl_edi_parse_json(content)::JSON::VARIANT"});
	FunctionDescription d;
	d.description = "Parse one business document (BLOB or XML text) into its canonical class as VARIANT, e.g. an "
	                "e-invoice into the EN 16931 invoice model. Fails with the rule on unreadable input.";
	d.examples = {"SELECT document_parse(content).number FROM read_blob('invoice.xml')"};
	d.categories = {"edi", "einvoice"};
	d.parameter_names = {"content"};
	macro->descriptions.push_back(std::move(d));
	loader.RegisterFunction(*macro);

	RegisterDocTableFunction(loader,
	                         TableFunction(Identifier("erpl_edi_model"), vector<LogicalType> {},
	                                       EDI_GUARD(ModelFun), ModelBind, ModelInit),
	                         "The canonical class models: one row per field and group with its class, dotted path ([] marks "
	                         "a list), SQL type, EN 16931 business terms (empty: not in EN 16931, or a group without a number of its own), cardinality and "
	                         "description.",
	                         {"SELECT path, description FROM erpl_edi_model() WHERE description ILIKE '%iban%'"}, {});
}

} // namespace duckdb
