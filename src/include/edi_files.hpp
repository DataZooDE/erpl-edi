#pragma once
// File handling shared by the table functions (read_document, read_invoice, validate_document):
// path lists and globs (with {a,b} braces) through DuckDB's VFS, bounded whole-file reads, and the
// last UTF-8 guard before a DuckDB Value.

#include "duckdb.hpp"

namespace duckdb {

//! Expand a path, glob or list of them into sorted, de-duplicated files. Throws BinderException
//! "<caller>: no files match '<pattern>' [read.no_files] (...)" when a pattern matches nothing and
//! allow_empty is false; a folder, a NULL, an empty name and an over-long {a,b} expansion are
//! binder errors with their own rules (read.directory, read.files, read.pattern_limit, read.glob).
vector<string> ResolvePaths(ClientContext &context, const Value &arg, const string &caller, bool allow_empty);

//! Read a whole file. Every failure is an edi::EdiError: read.io (cannot open, short or failed read)
//! or limit.input_bytes (larger than max_size), so the callers turn it into an error row.
string ReadWholeFile(ClientContext &context, const string &path, idx_t max_size);

//! Everything the core returns should be valid UTF-8; this is the last line of defence before
//! DuckDB's Value. Same repair as the core (one U+FFFD per maximal invalid subpart).
string ValidUtf8(string s);

} // namespace duckdb
