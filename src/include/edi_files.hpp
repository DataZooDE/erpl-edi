#pragma once
// File handling shared by the table functions (read_document, read_invoice, validate_document):
// path lists and globs (with {a,b} braces) through DuckDB's VFS, bounded whole-file reads, and the
// last UTF-8 guard before a DuckDB Value.

#include "duckdb.hpp"
#include "edi_core.hpp"

namespace duckdb {

//! Expand a path, glob or list of them into sorted, de-duplicated files. Throws BinderException
//! "<caller>: no files match '<pattern>' [read.no_files] (...)" when a pattern matches nothing and
//! allow_empty is false; a folder, a NULL, an empty name and an over-long {a,b} expansion are
//! binder errors with their own rules (read.directory, read.files, read.pattern_limit, read.glob).
vector<string> ResolvePaths(ClientContext &context, const Value &arg, const string &caller, bool allow_empty);

//! Read a whole file. Every failure is an edi::EdiError: read.io (cannot open, short or failed read)
//! or limit.input_bytes (larger than max_size), so the callers turn it into an error row.
string ReadWholeFile(ClientContext &context, const string &path, idx_t max_size);

//! The core's budgets for one file of file_size bytes. Memory grows with threads x these budgets, so the
//! decompressed budget follows what an e-invoice can need: its streams (a few times the file) plus one
//! embedded invoice of at most maximum_object_size, never more than the core's 256 MiB. A value set by the
//! user in erpl_edi_max_decompressed_size is taken as it is.
edi::Limits FileLimits(ClientContext &context, idx_t maximum_object_size, idx_t file_size);

constexpr const char *MAX_DECOMPRESSED_SETTING = "erpl_edi_max_decompressed_size";

//! Everything the core returns should be valid UTF-8; this is the last line of defence before
//! DuckDB's Value. Same repair as the core (one U+FFFD per maximal invalid subpart).
string ValidUtf8(string s);

//! The STRUCT of one problem (kind, severity, rule, location, message): the warnings and error columns of the
//! readers, and the rows of check_invoice.
LogicalType DiagnosticType();
Value DiagnosticValue(const edi::Diagnostic &d);

} // namespace duckdb
