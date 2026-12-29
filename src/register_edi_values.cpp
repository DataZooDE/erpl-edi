// edi_value, edi_values and edi_date (ADR 0012): one value of a message, read from the readers' `segments` column.
// One function walks a row's segments and yields every match; the three scalars differ only in what they keep.

#include "erpl_edi_functions.hpp"
#include "edi_doc.hpp"
#include "edi_segments_value.hpp"

#include "edi_map_common.hpp"

#include "duckdb/common/types/date.hpp"
#include "duckdb/common/vector/flat_vector.hpp"
#include "duckdb/common/vector/list_vector.hpp"
#include "duckdb/common/vector/string_vector.hpp"
#include "duckdb/planner/expression/bound_function_expression.hpp"

#include <algorithm>
#include <string_view>

namespace duckdb {

namespace {

//! The optional arguments, by position: element, component, line, within.
constexpr idx_t FIRST_OPTION = 3;
constexpr idx_t ARGUMENTS = 7;

//! Which optional arguments the call gives. Decided once, at bind: a constant NULL is "not given", while a NULL that a
//! column or an expression yields for a row finds nothing (it must not turn into a header value).
struct EdiValueBindData : public FunctionData {
	bool element = false, component = false, line = false, within = false;

	unique_ptr<FunctionData> Copy() const override {
		return make_uniq<EdiValueBindData>(*this);
	}
	bool Equals(const FunctionData &other) const override {
		auto &o = other.Cast<EdiValueBindData>();
		return element == o.element && component == o.component && line == o.line && within == o.within;
	}
};

unique_ptr<FunctionData> EdiValueBind(BindScalarFunctionInput &input) {
	auto result = make_uniq<EdiValueBindData>();
	auto &args = input.GetArguments();
	auto given = [&](idx_t i) {
		return i < args.size() && !(args[i]->IsFoldable() && input.GetConstant(i).IsNull());
	};
	result->element = given(FIRST_OPTION);
	result->component = given(FIRST_OPTION + 1);
	result->line = given(FIRST_OPTION + 2);
	result->within = given(FIRST_OPTION + 3);
	return std::move(result);
}

// ---- reading the argument vectors -----------------------------------------------------------------------------------

//! One entry of a unified vector: false for NULL, else its index into the data.
bool Find(const UnifiedVectorFormat &format, idx_t i, idx_t &index) {
	index = format.sel->get_index(i);
	return format.validity.RowIsValid(index);
}

std::string_view Text(const UnifiedVectorFormat &format, idx_t index) {
	auto &s = UnifiedVectorFormat::GetData<string_t>(format)[index];
	return std::string_view(s.GetData(), s.GetSize());
}

//! The entry of a list, empty for a NULL list.
list_entry_t ListAt(const UnifiedVectorFormat &format, idx_t i) {
	idx_t index;
	return Find(format, i, index) ? UnifiedVectorFormat::GetData<list_entry_t>(format)[index] : list_entry_t(0, 0);
}

//! What one row asks for.
struct Question {
	std::string_view tag, qualifier, within;
	bool has_line = false, has_within = false, has_element = false, has_component = false;
	int64_t line = 0, element = 0, component = 0;
};

//! The `segments` argument: LIST(STRUCT(segment_index, tag, elements VARCHAR[][][], section, line, within)).
struct Segments {
	const UnifiedVectorFormat &list, &entry, &tag, &elements, &repetitions, &components, &value, &section, &line,
	    &within;

	explicit Segments(const RecursiveUnifiedVectorFormat &data)
	    : list(data.unified), entry(data.children[0].unified), tag(data.children[0].children[1].unified),
	      elements(data.children[0].children[2].unified),
	      repetitions(data.children[0].children[2].children[0].unified),
	      components(data.children[0].children[2].children[0].children[0].unified),
	      value(data.children[0].children[2].children[0].children[0].children[0].unified),
	      section(data.children[0].children[3].unified), line(data.children[0].children[4].unified),
	      within(data.children[0].children[5].unified) {
	}

	//! Whether any segment has a section: without a group table nothing is known about where a segment stands.
	bool Placed(const list_entry_t &row) const {
		for (idx_t i = row.offset; i < row.offset + row.length; i++) {
			idx_t s, x;
			if (Find(entry, i, s) && Find(section, s, x)) {
				return true;
			}
		}
		return false;
	}

	//! A component's text; "" if it is NULL or the repetition is shorter.
	std::string_view Component(const list_entry_t &repetition, idx_t component) const {
		idx_t x;
		if (component >= repetition.length || !Find(value, repetition.offset + component, x)) {
			return std::string_view();
		}
		return Text(value, x);
	}

	//! Whether the segment stands where the question looks: a line or group that is not asked for must be NULL.
	bool Matches(idx_t s, const Question &q) const {
		idx_t x;
		if (!Find(tag, s, x)) {
			return false;
		}
		auto name = Text(tag, x);
		auto same = [](char a, char b) { return StringUtil::CharacterToLower(a) == StringUtil::CharacterToLower(b); };
		if (!std::equal(name.begin(), name.end(), q.tag.begin(), q.tag.end(), same)) {
			return false;
		}
		const bool on_line = Find(line, s, x);
		if (on_line != q.has_line || (on_line && UnifiedVectorFormat::GetData<int64_t>(line)[x] != q.line)) {
			return false;
		}
		const bool in_group = Find(within, s, x);
		return in_group == q.has_within && (!in_group || Text(within, x) == q.within);
	}

	//! Calls yield(value, format code, composite) for every non-empty value the question finds in a row, in file order,
	//! until it returns false. `composite`: the value's element has several components, so the next one is its format.
	template <class YIELD>
	void Match(const list_entry_t &row, const Question &q, YIELD &&yield) const {
		for (idx_t i = row.offset; i < row.offset + row.length; i++) {
			idx_t s;
			if (!Find(entry, i, s) || !Matches(s, q)) {
				continue;
			}
			auto segment = ListAt(elements, s);
			if (segment.length == 0) {
				continue;
			}
			auto first = ListAt(repetitions, segment.offset);
			// element 1 is composite if any of its repetitions has several components
			bool composite_first = false;
			for (idx_t r = 0; r < first.length; r++) {
				composite_first = composite_first || ListAt(components, first.offset + r).length > 1;
			}
			const int64_t element = q.has_element ? q.element : (composite_first ? 1 : 2);
			const int64_t component = q.has_component ? q.component : (element == 1 ? 2 : 1);
			if (element < 1 || component < 1 || static_cast<idx_t>(element) > segment.length) {
				continue;
			}
			// in element 1 every repetition carries its own qualifier; elsewhere the first one speaks for all
			const bool own_qualifier = element == 1;
			auto values = own_qualifier ? first : ListAt(repetitions, segment.offset + element - 1);
			for (idx_t r = 0; r < values.length; r++) {
				const idx_t q_at = own_qualifier ? r : 0;
				idx_t x;
				if (q_at >= first.length || !Find(components, first.offset + q_at, x)) {
					continue;
				}
				auto qualified = ListAt(components, first.offset + q_at);
				if (qualified.length == 0 || !Find(value, qualified.offset, x) || Text(value, x) != q.qualifier) {
					continue;
				}
				auto repetition = ListAt(components, values.offset + r);
				const idx_t c = static_cast<idx_t>(component) - 1;
				auto found = Component(repetition, c);
				if (!found.empty() &&
				    !yield(found, c < repetition.length ? Component(repetition, c + 1) : std::string_view(),
				           repetition.length > 1)) {
					return;
				}
			}
		}
	}
};

//! Reads the arguments of a chunk and calls row(r, segments, list entry, question) for every row that can be asked, and
//! null(r) for one whose answer is NULL.
template <class ROW, class NONE>
void ForEachQuestion(DataChunk &args, ExpressionState &state, ROW &&row, NONE &&null) {
	auto &bind = state.expr.Cast<BoundFunctionExpression>().BindInfo()->Cast<EdiValueBindData>();
	RecursiveUnifiedVectorFormat data;
	Vector::RecursiveToUnifiedFormat(args.data[0], data);
	const Segments segments(data);
	UnifiedVectorFormat formats[ARGUMENTS];
	for (idx_t a = 1; a < ARGUMENTS; a++) {
		args.data[a].ToUnifiedFormat(formats[a]);
	}
	const bool given[] = {bind.element, bind.component, bind.line, bind.within};

	for (idx_t r = 0; r < args.size(); r++) {
		idx_t list, tag, qualifier;
		if (!Find(segments.list, r, list) || !Find(formats[1], r, tag) || !Find(formats[2], r, qualifier)) {
			null(r);
			continue;
		}
		auto entry = ListAt(segments.list, r);
		if (!segments.Placed(entry)) {
			null(r);
			continue;
		}
		idx_t option[4] = {0, 0, 0, 0};
		for (idx_t o = 0; o < 4; o++) {
			// a NULL element, component, line or within that the call gives matches nothing
			if (given[o] && !Find(formats[FIRST_OPTION + o], r, option[o])) {
				entry.length = 0;
			}
		}
		Question q;
		q.tag = Text(formats[1], tag);
		q.qualifier = Text(formats[2], qualifier);
		q.has_element = bind.element;
		q.has_component = bind.component;
		q.has_line = bind.line;
		q.has_within = bind.within;
		if (entry.length > 0) {
			auto number = [&](idx_t o) {
				return given[o] ? UnifiedVectorFormat::GetData<int64_t>(formats[FIRST_OPTION + o])[option[o]] : 0;
			};
			q.element = number(0);
			q.component = number(1);
			q.line = number(2);
			if (bind.within) {
				q.within = Text(formats[FIRST_OPTION + 3], option[3]);
			}
		}
		row(r, segments, entry, q);
	}
}

void Finish(DataChunk &args, Vector &result) {
	if (args.AllConstant()) {
		result.SetVectorType(VectorType::CONSTANT_VECTOR);
	}
}

void EdiValueFunction(DataChunk &args, ExpressionState &state, Vector &result) {
	auto out = FlatVector::GetDataMutable<string_t>(result);
	auto &validity = FlatVector::ValidityMutable(result);
	ForEachQuestion(
	    args, state,
	    [&](idx_t r, const Segments &segments, const list_entry_t &entry, const Question &q) {
		    bool found = false;
		    segments.Match(entry, q, [&](std::string_view value, std::string_view, bool) {
			    out[r] = StringVector::AddString(result, value.data(), value.size());
			    found = true;
			    return false;
		    });
		    validity.Set(r, found);
	    },
	    [&](idx_t r) { validity.SetInvalid(r); });
	Finish(args, result);
}

void EdiValuesFunction(DataChunk &args, ExpressionState &state, Vector &result) {
	auto out = FlatVector::GetDataMutable<list_entry_t>(result);
	auto &validity = FlatVector::ValidityMutable(result);
	idx_t size = 0;
	vector<std::string_view> found;
	ForEachQuestion(
	    args, state,
	    [&](idx_t r, const Segments &segments, const list_entry_t &entry, const Question &q) {
		    found.clear();
		    segments.Match(entry, q, [&](std::string_view value, std::string_view, bool) {
			    found.push_back(value);
			    return true;
		    });
		    out[r] = list_entry_t(size, found.size());
		    // growing moves the child's data, so the pointer is taken afterwards
		    ListVector::Reserve(result, size + found.size());
		    auto &child = ListVector::GetChildMutable(result);
		    auto texts = FlatVector::GetDataMutable<string_t>(child);
		    for (auto &value : found) {
			    texts[size++] = StringVector::AddString(child, value.data(), value.size());
		    }
		    ListVector::SetListSize(result, size);
	    },
	    [&](idx_t r) {
		    out[r] = list_entry_t(size, 0);
		    validity.SetInvalid(r);
	    });
	Finish(args, result);
}

void EdiDateFunction(DataChunk &args, ExpressionState &state, Vector &result) {
	auto out = FlatVector::GetDataMutable<date_t>(result);
	auto &validity = FlatVector::ValidityMutable(result);
	ForEachQuestion(
	    args, state,
	    [&](idx_t r, const Segments &segments, const list_entry_t &entry, const Question &q) {
		    // the date of the first value; a later one that would be a date does not stand in for it
		    std::string iso;
		    segments.Match(entry, q, [&](std::string_view value, std::string_view format, bool composite) {
			    iso = edi::EdiStrictDate(value, format, composite);
			    return false;
		    });
		    validity.Set(r, !iso.empty());
		    if (!iso.empty()) {
			    out[r] = Date::FromDate(std::stoi(iso.substr(0, 4)), std::stoi(iso.substr(5, 2)),
			                            std::stoi(iso.substr(8, 2)));
		    }
	    },
	    [&](idx_t r) { validity.SetInvalid(r); });
	Finish(args, result);
}

ScalarFunction Make(const char *name, const LogicalType &result, scalar_function_t function) {
	ScalarFunction fun(
	    Identifier(name),
	    {FunctionParameter(Identifier("segments"), SegmentsType()),
	     FunctionParameter(Identifier("tag"), LogicalType::VARCHAR),
	     FunctionParameter(Identifier("qualifier"), LogicalType::VARCHAR),
	     FunctionParameter(Identifier("element"), LogicalType::BIGINT, Value(LogicalType::BIGINT)),
	     FunctionParameter(Identifier("component"), LogicalType::BIGINT, Value(LogicalType::BIGINT)),
	     FunctionParameter(Identifier("line"), LogicalType::BIGINT, Value(LogicalType::BIGINT)),
	     FunctionParameter(Identifier("within"), LogicalType::VARCHAR, Value(LogicalType::VARCHAR))},
	    result, function, EdiValueBind);
	// a NULL option means "not given", not a NULL answer
	fun.SetNullHandling(FunctionNullHandling::SPECIAL_HANDLING);
	return fun;
}

} // namespace

void RegisterEdiValueFunctions(ExtensionLoader &loader) {
	const vector<string> names = {"segments", "tag", "qualifier", "element", "component", "line", "within"};
	RegisterDocScalarFunction(
	    loader, Make("edi_value", LogicalType::VARCHAR, EdiValueFunction),
	    "The first value of an EDIFACT or X12 segment with this tag and qualifier, from the segments column "
	    "(include_segments := true). Looks in the header and summary; line := n looks on line n, within := 'NAD+SU' in "
	    "that group. element and component (from 1) pick another position. NULL if nothing is found.",
	    {"SELECT edi_value(segments, 'RFF', 'ON') FROM read_invoice('inbox/*.edi', include_segments := true)"}, names);
	RegisterDocScalarFunction(
	    loader, Make("edi_values", LogicalType::LIST(LogicalType::VARCHAR), EdiValuesFunction),
	    "Like edi_value, but every value found, in file order; [] if there is none.",
	    {"SELECT edi_values(segments, 'MOA', '124', within := 'TAX+7') FROM read_invoice('inbox/*.edi', "
	     "include_segments := true)"},
	    names);
	RegisterDocScalarFunction(
	    loader, Make("edi_date", LogicalType::DATE, EdiDateFunction),
	    "The date in the value edi_value would give: EDIFACT format codes 101, 102, 203, 204, 303 and 304, or 8 or 6 "
	    "digits of X12. NULL for anything else.",
	    {"SELECT edi_date(segments, 'DTM', '137') FROM read_invoice('inbox/*.edi', include_segments := true)"}, names);
}

} // namespace duckdb
