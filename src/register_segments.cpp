// edi_segments (table): the segments of EDIFACT and X12 files as the tokeniser sees them (ADR 0006, surface). For
// looking at what a partner sent and for what the invoice columns leave out (map.not_carried points here).

#include "erpl_edi_functions.hpp"
#include "erpl_edi_banner.hpp"
#include "edi_doc.hpp"
#include "edi_files.hpp"

#include "edi_segments.hpp"
#include "edi_tokenise.hpp"

#include "duckdb/function/table_function.hpp"
#include "duckdb/main/extension/extension_loader.hpp"

#include <algorithm>
#include <atomic>

namespace duckdb {

namespace {

const char *const CALLER = "edi_segments";

struct SegmentsBindData : public TableFunctionData {
	vector<string> files;
	bool allow_empty = false;
	idx_t maximum_object_size = 16 * 1024 * 1024;
};

struct SegmentsGlobalState : public GlobalTableFunctionState {
	std::atomic<idx_t> next_file {0};
	idx_t max_threads = 1;
	idx_t MaxThreads() const override {
		return max_threads;
	}
};

struct SegmentRow {
	int64_t document_index; // -1: an envelope segment (NULL)
	int64_t segment_index;
	uint64_t offset;
	string tag;
	edi::EdiElements elements;
};

struct SegmentsLocalState : public LocalTableFunctionState {
	string filename;
	vector<SegmentRow> rows;
	idx_t pos = 0;
};

LogicalType ElementsType() {
	return LogicalType::LIST(LogicalType::LIST(LogicalType::LIST(LogicalType::VARCHAR)));
}

unique_ptr<FunctionData> SegmentsBind(ClientContext &context, TableFunctionBindInput &input,
                                      vector<LogicalType> &return_types, vector<Identifier> &names) {
	auto bind = make_uniq<SegmentsBindData>();
	for (auto &kv : input.named_parameters) {
		auto key = StringUtil::Lower(kv.first.GetIdentifierName());
		if (kv.second.IsNull()) {
			throw BinderException("%s: %s must not be NULL [read.option]", CALLER, key);
		}
		if (key == "allow_empty") {
			bind->allow_empty = BooleanValue::Get(kv.second);
		} else if (key == "maximum_object_size") {
			auto v = kv.second.GetValue<int64_t>();
			if (v <= 0) {
				throw BinderException("%s: %s must be a positive number, got %lld [read.option]", CALLER, key,
				                      (long long)v);
			}
			bind->maximum_object_size = static_cast<idx_t>(v);
		}
	}
	bind->files = ResolvePaths(context, input.inputs[0], CALLER, bind->allow_empty);
	for (auto n : {"filename", "document_index", "segment_index", "byte_offset", "tag", "elements"}) {
		names.emplace_back(Identifier(n));
	}
	return_types = {LogicalType::VARCHAR, LogicalType::BIGINT,  LogicalType::BIGINT,
	                LogicalType::UBIGINT, LogicalType::VARCHAR, ElementsType()};
	return std::move(bind);
}

unique_ptr<GlobalTableFunctionState> SegmentsInitGlobal(ClientContext &, TableFunctionInitInput &input) {
	auto &bind = input.bind_data->Cast<SegmentsBindData>();
	auto state = make_uniq<SegmentsGlobalState>();
	state->max_threads = MaxValue<idx_t>(1, bind.files.size());
	return std::move(state);
}

unique_ptr<LocalTableFunctionState> SegmentsInitLocal(ExecutionContext &, TableFunctionInitInput &,
                                                      GlobalTableFunctionState *) {
	return make_uniq<SegmentsLocalState>();
}

void AddSegments(const edi::EdiMessage &m, int64_t document_index, vector<SegmentRow> &rows) {
	for (size_t i = 0; i < m.SegmentCount(); i++) {
		auto s = m.Seg(i);
		rows.push_back({document_index, static_cast<int64_t>(i), s.offset(), string(s.tag()), edi::Elements(s)});
	}
}

//! A file's segments in file order: envelope segments (document_index NULL) between the messages they frame.
void ReadSegments(ClientContext &context, const SegmentsBindData &bind, const string &path, SegmentsLocalState &out) {
	out.filename = path;
	out.rows.clear();
	out.pos = 0;
	if (context.IsInterrupted()) {
		throw InterruptException();
	}
	try {
		auto bytes = ReadWholeFile(context, path, bind.maximum_object_size);
		edi::ByteView view(bytes);
		edi::ParseContext ctx(FileLimits(context, bind.maximum_object_size, bytes.size()));
		ctx.SetCancelCheck([&context] { return context.IsInterrupted(); });
		if (!edi::LooksLikeEdifact(view) && !edi::LooksLikeX12(view)) {
			throw InvalidInputException("%s: %s: not an EDIFACT or X12 file (it does not start with UNA, UNB, UNH or "
			                            "ISA) [edi.syntax.not_edi]; read_document reads XML and PDF",
			                            CALLER, path);
		}
		auto interchanges = edi::ParseEdiInterchanges(view, ctx); // EDIFACT and X12 may share a file
		int64_t document_index = 0;
		for (auto &ic : interchanges) {
			auto first = out.rows.size();
			AddSegments(ic.envelope_segments, -1, out.rows);
			for (auto &m : ic.messages) {
				AddSegments(m, document_index++, out.rows);
			}
			std::stable_sort(out.rows.begin() + first, out.rows.end(),
			                 [](const SegmentRow &a, const SegmentRow &b) { return a.offset < b.offset; });
		}
	} catch (const edi::EdiError &e) {
		if (e.diag.rule == "limit.cancelled") {
			throw InterruptException();
		}
		auto where = e.diag.location.empty() ? "" : " at " + e.diag.location;
		throw InvalidInputException("%s: %s: %s [%s]%s", CALLER, path, e.diag.message, e.diag.rule, where);
	} catch (std::bad_alloc &) {
		throw OutOfMemoryException("%s: %s: out of memory while reading segments [limit.memory]", CALLER, path);
	}
}

Value ElementsValue(const edi::EdiElements &elements) {
	auto component_list = LogicalType::LIST(LogicalType::VARCHAR);
	auto repetition_list = LogicalType::LIST(component_list);
	vector<Value> es;
	for (auto &e : elements) {
		vector<Value> rs;
		for (auto &r : e) {
			vector<Value> cs;
			for (auto &c : r) {
				cs.emplace_back(ValidUtf8(c));
			}
			rs.push_back(Value::LIST(LogicalType::VARCHAR, std::move(cs)));
		}
		es.push_back(Value::LIST(component_list, std::move(rs)));
	}
	return Value::LIST(repetition_list, std::move(es));
}

void SegmentsFunction(ClientContext &context, TableFunctionInput &input, DataChunk &output) {
	auto &bind = input.bind_data->Cast<SegmentsBindData>();
	auto &global = input.global_state->Cast<SegmentsGlobalState>();
	auto &local = input.local_state->Cast<SegmentsLocalState>();
	idx_t count = 0;
	while (count < STANDARD_VECTOR_SIZE) {
		if (local.pos >= local.rows.size()) {
			auto i = global.next_file.fetch_add(1);
			if (i >= bind.files.size()) {
				break;
			}
			ReadSegments(context, bind, bind.files[i], local);
			continue;
		}
		auto &r = local.rows[local.pos++];
		output.SetValue(0, count, Value(ValidUtf8(local.filename)));
		output.SetValue(1, count, r.document_index < 0 ? Value(LogicalType::BIGINT) : Value::BIGINT(r.document_index));
		output.SetValue(2, count, Value::BIGINT(r.segment_index));
		output.SetValue(3, count, Value::UBIGINT(r.offset));
		output.SetValue(4, count, Value(ValidUtf8(r.tag)));
		output.SetValue(5, count, ElementsValue(r.elements));
		count++;
	}
	output.SetChildCardinality(count);
}

TableFunctionSet SegmentsSet() {
	TableFunctionSet set(CALLER);
	vector<LogicalType> arg_types = {LogicalType::VARCHAR, LogicalType::LIST(LogicalType::VARCHAR)};
	for (auto &arg : arg_types) {
		TableFunction f(Identifier(CALLER), vector<LogicalType> {arg}, EDI_GUARD(SegmentsFunction),
		                EDI_GUARD(SegmentsBind), SegmentsInitGlobal, SegmentsInitLocal);
		f.GetSignature().WithTypedKwargs(Identifier("options"), [](auto &kwargs) {
			kwargs.Add(Identifier("maximum_object_size"), LogicalType::BIGINT);
			kwargs.Add(Identifier("allow_empty"), LogicalType::BOOLEAN);
		});
		set.AddFunction(std::move(f));
	}
	return set;
}

} // namespace

void RegisterSegmentFunctions(ExtensionLoader &loader) {
	RegisterDocTableFunctionSet(
	    loader, SegmentsSet(),
	    "The segments of EDIFACT and X12 files, one row each, in file order: document_index (NULL for envelope "
	    "segments such as UNB or ISA), segment_index within its message, byte_offset (from the start of the file), tag, and elements as element "
	    "→ repetition → component with empty positions kept as ''. Values are decoded text, release characters "
	    "removed; numbers are as written.",
	    {"SELECT tag, elements FROM edi_segments('inbox/edi/invoice.edi') WHERE document_index = 0",
	     "SELECT tag, elements[1][1][2] AS code FROM edi_segments('inbox/edi/*.edi') WHERE tag = 'MOA'"},
	    {"files", "maximum_object_size", "allow_empty"});
}

} // namespace duckdb
