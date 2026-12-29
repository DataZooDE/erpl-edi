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

#include <algorithm>
#include <string_view>

namespace duckdb {

namespace {

//! The optional arguments, by position: element, component, line, within.
constexpr idx_t FIRST_OPTION = 3;
constexpr idx_t ARGUMENTS = 7;

//! The default of an omitted element, component or line: a number no call passes. It cannot be NULL, because DuckDB
//! fills an omitted argument with the default, and a NULL from a parameter, a variable or an expression would then look
//! the same as leaving the argument out. Any NULL argument gives NULL. The default of within is '', "in no group".
constexpr int64_t OMITTED = NumericLimits<int64_t>::Minimum();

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
	std::string_view tag, qualifier;
	std::string_view within; // "": in no group
	int64_t line = OMITTED, element = OMITTED, component = OMITTED;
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
		if (on_line != (q.line != OMITTED) || (on_line && UnifiedVectorFormat::GetData<int64_t>(line)[x] != q.line)) {
			return false;
		}
		const bool in_group = Find(within, s, x);
		return in_group == !q.within.empty() && (!in_group || Text(within, x) == q.within);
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
			const int64_t element = q.element != OMITTED ? q.element : (composite_first ? 1 : 2);
			const int64_t component = q.component != OMITTED ? q.component : (element == 1 ? 2 : 1);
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
void ForEachQuestion(DataChunk &args, ROW &&row, NONE &&null) {
	RecursiveUnifiedVectorFormat data;
	Vector::RecursiveToUnifiedFormat(args.data[0], data);
	const Segments segments(data);
	UnifiedVectorFormat formats[ARGUMENTS];
	for (idx_t a = 1; a < ARGUMENTS; a++) {
		args.data[a].ToUnifiedFormat(formats[a]);
	}

	for (idx_t r = 0; r < args.size(); r++) {
		idx_t list, at[ARGUMENTS];
		bool all = Find(segments.list, r, list);
		for (idx_t a = 1; all && a < ARGUMENTS; a++) {
			all = Find(formats[a], r, at[a]);
		}
		if (!all) {
			null(r);
			continue;
		}
		auto entry = ListAt(segments.list, r);
		if (!segments.Placed(entry)) {
			null(r);
			continue;
		}
		auto number = [&](idx_t o) {
			return UnifiedVectorFormat::GetData<int64_t>(formats[FIRST_OPTION + o])[at[FIRST_OPTION + o]];
		};
		Question q;
		q.tag = Text(formats[1], at[1]);
		q.qualifier = Text(formats[2], at[2]);
		q.element = number(0);
		q.component = number(1);
		q.line = number(2);
		q.within = Text(formats[FIRST_OPTION + 3], at[FIRST_OPTION + 3]);
		row(r, segments, entry, q);
	}
}

void Finish(DataChunk &args, Vector &result) {
	if (args.AllConstant()) {
		result.SetVectorType(VectorType::CONSTANT_VECTOR);
	}
}

void EdiValueFunction(DataChunk &args, ExpressionState &, Vector &result) {
	auto out = FlatVector::GetDataMutable<string_t>(result);
	auto &validity = FlatVector::ValidityMutable(result);
	ForEachQuestion(
	    args,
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

void EdiValuesFunction(DataChunk &args, ExpressionState &, Vector &result) {
	auto out = FlatVector::GetDataMutable<list_entry_t>(result);
	auto &validity = FlatVector::ValidityMutable(result);
	idx_t size = 0;
	vector<std::string_view> found;
	ForEachQuestion(
	    args,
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

void EdiDateFunction(DataChunk &args, ExpressionState &, Vector &result) {
	auto out = FlatVector::GetDataMutable<date_t>(result);
	auto &validity = FlatVector::ValidityMutable(result);
	ForEachQuestion(
	    args,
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
	auto omitted = Value::BIGINT(OMITTED);
	return ScalarFunction(Identifier(name),
	                      {FunctionParameter(Identifier("segments"), SegmentsType()),
	                       FunctionParameter(Identifier("tag"), LogicalType::VARCHAR),
	                       FunctionParameter(Identifier("qualifier"), LogicalType::VARCHAR),
	                       FunctionParameter(Identifier("element"), LogicalType::BIGINT, omitted),
	                       FunctionParameter(Identifier("component"), LogicalType::BIGINT, omitted),
	                       FunctionParameter(Identifier("line"), LogicalType::BIGINT, omitted),
	                       FunctionParameter(Identifier("within"), LogicalType::VARCHAR, Value(""))},
	                      result, function);
}

} // namespace

void RegisterEdiValueFunctions(ExtensionLoader &loader) {
	const vector<string> names = {"segments", "tag", "qualifier", "element", "component", "line", "within"};
	RegisterDocScalarFunction(
	    loader, Make("edi_value", LogicalType::VARCHAR, EdiValueFunction),
	    "The first value of an EDIFACT or X12 segment with this tag and qualifier, from the segments column "
	    "(include_segments := true). edi_value(segments, tag, qualifier [, element] [, component] [, line] [, within]). "
	    "Without line and within it looks at the segments in no line and no group (header, summary, HL and CPS "
	    "segments); line := n looks on line n, within := 'NAD+SU' in the groups with that label. element and component "
	    "(from 1) pick another position. NULL if nothing is found or if an argument is NULL.",
	    {"SELECT edi_value(segments, 'RFF', 'ON') FROM read_invoice('inbox/*.edi', include_segments := true)"}, names);
	RegisterDocScalarFunction(
	    loader, Make("edi_values", LogicalType::LIST(LogicalType::VARCHAR), EdiValuesFunction),
	    "Like edi_value, but every value found, in file order; [] if there is none, NULL if an argument is NULL.",
	    {"SELECT edi_values(segments, 'RFF', 'VA', within := 'NAD+SU') FROM read_invoice('inbox/*.edi', "
	     "include_segments := true)"},
	    names);
	RegisterDocScalarFunction(
	    loader, Make("edi_date", LogicalType::DATE, EdiDateFunction),
	    "The date in the value edi_value would give: EDIFACT format codes 101, 102, 203, 204, 303 and 304, or 8 or 6 "
	    "digits of X12. NULL for anything else.",
	    {"SELECT edi_date(segments, 'DTM', '137') FROM read_invoice('inbox/*.edi', include_segments := true)"}, names);
}

} // namespace duckdb
