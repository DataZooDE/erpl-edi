#include "edi_segments_value.hpp"

#include "duckdb/common/vector/flat_vector.hpp"
#include "duckdb/common/vector/list_vector.hpp"
#include "duckdb/common/vector/string_vector.hpp"
#include "duckdb/common/vector/struct_vector.hpp"
#include "utf8proc_wrapper.hpp"

#include "edi_files.hpp"

namespace duckdb {

namespace {

//! One segment's values as element → repetition → component, the shape of edi_segments().elements (edi::Elements):
//! positions that hold nothing are "". One pass: the values are stored in (element, repetition, component) order.
template <class ELEMENT, class REPETITION, class COMPONENT>
void WalkElements(const edi::EdiMessage &m, size_t segment, ELEMENT &&element, REPETITION &&repetition,
                  COMPONENT &&component) {
	const auto &s = m.segments[segment];
	if (s.value_count == 0) {
		return;
	}
	const std::string_view text(m.text);
	uint32_t i = s.first_value;
	const uint32_t end = i + s.value_count;
	const size_t elements = static_cast<size_t>(m.values[end - 1].element) + 1;
	for (size_t e = 0; e < elements; e++) {
		uint32_t element_end = i;
		while (element_end < end && m.values[element_end].element == e) {
			element_end++;
		}
		const size_t repetitions = element_end > i ? m.values[element_end - 1].repetition + size_t(1) : 1;
		element(repetitions);
		for (size_t r = 0; r < repetitions; r++) {
			uint32_t repetition_end = i;
			while (repetition_end < element_end && m.values[repetition_end].repetition == r) {
				repetition_end++;
			}
			const size_t components = repetition_end > i ? m.values[repetition_end - 1].component + size_t(1) : 1;
			repetition(components);
			for (size_t c = 0; c < components; c++) {
				if (i < repetition_end && m.values[i].component == c) {
					component(text.substr(m.values[i].start, m.values[i].length));
					i++;
				} else {
					component(std::string_view());
				}
			}
			i = repetition_end;
		}
	}
}

//! The list entries of the column and of the three lists inside it.
struct Counts {
	idx_t segments = 0, elements = 0, repetitions = 0, components = 0;

	void Add(const edi::EdiSegments &s) {
		auto &m = s.message;
		segments += m.SegmentCount();
		for (size_t i = 0; i < m.SegmentCount(); i++) {
			WalkElements(
			    m, i, [&](size_t) { elements++; }, [&](size_t) { repetitions++; },
			    [&](std::string_view) { components++; });
		}
	}
};

string_t AddText(Vector &vector, std::string_view text) {
	if (Utf8Proc::Analyze(text.data(), text.size()) == UnicodeType::INVALID) {
		auto clean = ValidUtf8(string(text));
		return StringVector::AddString(vector, clean.data(), clean.size());
	}
	return StringVector::AddString(vector, text.data(), text.size());
}

} // namespace

LogicalType SegmentsType() {
	auto components = LogicalType::LIST(LogicalType::VARCHAR);
	child_list_t<LogicalType> s;
	s.emplace_back("segment_index", LogicalType::BIGINT);
	s.emplace_back("tag", LogicalType::VARCHAR);
	s.emplace_back("elements", LogicalType::LIST(LogicalType::LIST(components)));
	s.emplace_back("section", LogicalType::VARCHAR);
	s.emplace_back("line", LogicalType::BIGINT);
	s.emplace_back("within", LogicalType::VARCHAR);
	return LogicalType::LIST(LogicalType::STRUCT(std::move(s)));
}

idx_t SegmentsBytes(const edi::EdiSegments &s) {
	Counts counts;
	counts.Add(s);
	auto &m = s.message;
	idx_t kept = m.text.size() + m.values.size() * sizeof(edi::EdiMessage::Value) +
	             m.segments.size() * sizeof(edi::EdiMessage::Segment) +
	             s.scope.segments.size() * sizeof(edi::SegmentScope);
	for (auto &w : s.scope.within) {
		kept += w.size();
	}
	// the column: per segment two numbers, three strings and one list; per list entry 16 bytes
	idx_t column = counts.segments * (2 * sizeof(int64_t) + 3 * sizeof(string_t) + sizeof(list_entry_t)) +
	               (counts.elements + counts.repetitions) * sizeof(list_entry_t) +
	               counts.components * sizeof(string_t) + m.text.size();
	return kept + column;
}

void WriteSegments(Vector &result, const vector<const edi::EdiSegments *> &rows) {
	Counts total;
	for (auto s : rows) {
		if (s) {
			total.Add(*s);
		}
	}
	// every list is reserved before a pointer into it is taken: growing moves the data
	ListVector::Reserve(result, total.segments);
	auto &entry = ListVector::GetChildMutable(result);
	auto &fields = StructVector::GetEntries(entry);
	auto &index_vector = fields[0];
	auto &tag_vector = fields[1];
	// elements: per segment a list of elements, each a list of repetitions, each a list of component texts
	auto &segment_elements = fields[2];
	auto &section_vector = fields[3];
	auto &line_vector = fields[4];
	auto &within_vector = fields[5];
	ListVector::Reserve(segment_elements, total.elements);
	auto &element_repetitions = ListVector::GetChildMutable(segment_elements);
	ListVector::Reserve(element_repetitions, total.repetitions);
	auto &repetition_components = ListVector::GetChildMutable(element_repetitions);
	ListVector::Reserve(repetition_components, total.components);
	auto &component_vector = ListVector::GetChildMutable(repetition_components);

	auto row_entries = FlatVector::GetDataMutable<list_entry_t>(result);
	auto &row_validity = FlatVector::ValidityMutable(result);
	auto indexes = FlatVector::GetDataMutable<int64_t>(index_vector);
	auto tags = FlatVector::GetDataMutable<string_t>(tag_vector);
	auto segment_entries = FlatVector::GetDataMutable<list_entry_t>(segment_elements);
	auto sections = FlatVector::GetDataMutable<string_t>(section_vector);
	auto &section_validity = FlatVector::ValidityMutable(section_vector);
	auto lines = FlatVector::GetDataMutable<int64_t>(line_vector);
	auto &line_validity = FlatVector::ValidityMutable(line_vector);
	auto withins = FlatVector::GetDataMutable<string_t>(within_vector);
	auto &within_validity = FlatVector::ValidityMutable(within_vector);
	auto element_entries = FlatVector::GetDataMutable<list_entry_t>(element_repetitions);
	auto repetition_entries = FlatVector::GetDataMutable<list_entry_t>(repetition_components);
	auto values = FlatVector::GetDataMutable<string_t>(component_vector);

	Counts at;
	vector<string_t> group_texts;
	for (idx_t r = 0; r < rows.size(); r++) {
		auto row = rows[r];
		row_validity.Set(r, row != nullptr);
		row_entries[r] = list_entry_t(at.segments, row ? row->message.SegmentCount() : 0);
		if (!row) {
			continue;
		}
		auto &m = row->message;
		auto &scope = row->scope;
		// one copy of each group's path, which its segments share
		group_texts.clear();
		for (auto &w : scope.within) {
			group_texts.push_back(AddText(within_vector, w));
		}
		for (size_t i = 0; i < m.SegmentCount(); i++) {
			auto n = at.segments++;
			indexes[n] = static_cast<int64_t>(i);
			tags[n] = AddText(tag_vector, m.Seg(i).tag());
			auto &where = scope.segments[i];
			const bool placed = where.section != edi::SegmentSection::None;
			section_validity.Set(n, placed);
			if (placed) {
				sections[n] = StringVector::AddString(section_vector, edi::SegmentSectionName(where.section));
			}
			line_validity.Set(n, where.line != 0);
			lines[n] = where.line;
			within_validity.Set(n, where.within != edi::kNoWithin);
			if (where.within != edi::kNoWithin) {
				withins[n] = group_texts[where.within];
			}
			segment_entries[n] = list_entry_t(at.elements, m.Seg(i).ElementCount());
			WalkElements(
			    m, i, [&](size_t count) { element_entries[at.elements++] = list_entry_t(at.repetitions, count); },
			    [&](size_t count) { repetition_entries[at.repetitions++] = list_entry_t(at.components, count); },
			    [&](std::string_view text) { values[at.components++] = AddText(component_vector, text); });
		}
	}
	// outermost first: each level's size is set once all of it is written
	ListVector::SetListSize(result, at.segments);
	ListVector::SetListSize(segment_elements, at.elements);
	ListVector::SetListSize(element_repetitions, at.repetitions);
	ListVector::SetListSize(repetition_components, at.components);
}

} // namespace duckdb
