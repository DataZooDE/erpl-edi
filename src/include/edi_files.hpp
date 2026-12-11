#pragma once
// File handling shared by the table functions (read_document, read_invoice, validate_document):
// path lists and globs (with {a,b} braces) through DuckDB's VFS, bounded whole-file reads, and the
// last UTF-8 guard before a DuckDB Value.

#include "duckdb.hpp"

namespace duckdb {

//! Expand a path, glob or list of them into sorted, de-duplicated files. Throws BinderException
//! "<caller>: no files match '<pattern>' [read.no_files]" when a pattern matches nothing.
vector<string> ResolvePaths(ClientContext &context, const Value &arg, const string &caller);

//! Read a whole file; a file larger than max_size throws EdiError limit.input_bytes.
string ReadWholeFile(ClientContext &context, const string &path, idx_t max_size, const string &caller);

//! Everything the core returns should be valid UTF-8; this is the last line of defence before
//! DuckDB's Value. Same repair as the core (one U+FFFD per maximal invalid subpart).
string ValidUtf8(string s);

} // namespace duckdb
