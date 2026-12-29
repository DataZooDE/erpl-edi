#pragma once
// The `segments` column of the readers (ADR 0012): the segments of one EDI message with their position, written from
// the kept message straight into the vectors. No Value is built per component: a large message has millions.

#include "duckdb.hpp"
#include "edi_scope.hpp"

namespace duckdb {

//! STRUCT(segment_index, tag, elements, section, line, within)[]
LogicalType SegmentsType();

//! What a row holds for its segments until the chunk is emitted: the kept message and the column it becomes.
idx_t SegmentsBytes(const edi::EdiSegments &segments);

//! Fills rows 0 .. rows.size()-1 of a flat vector of SegmentsType(); a nullptr row is NULL.
void WriteSegments(Vector &result, const vector<const edi::EdiSegments *> &rows);

} // namespace duckdb
