#include "edi_files.hpp"

#include "edi_core.hpp"
#include "edi_xml.hpp"

#include "duckdb/common/file_system.hpp"
#include "utf8proc_wrapper.hpp"

#include <algorithm>

namespace duckdb {

namespace {
// --- file list ------------------------------------------------------------------

//! A pattern may expand to at most this many alternatives: twenty {a,b} groups would otherwise
//! mean a million globs (and, on S3, a million listings) before the first file is read.
constexpr size_t kMaxExpansions = 4096;

//! Expand {a,b} alternatives (nestable) before globbing: DuckDB's Glob has no braces. Only braces
//! with a comma at their own level are alternatives; "rechnung{2024}.xml" stays literal.
//! Returns false when the expansion would exceed kMaxExpansions.
bool ExpandBraces(const string &pattern, size_t from, vector<string> &out) {
	auto open = pattern.find('{', from);
	if (open == string::npos) {
		out.push_back(pattern);
		return out.size() <= kMaxExpansions;
	}
	int depth = 0;
	size_t close = string::npos;
	vector<size_t> commas;
	for (size_t i = open; i < pattern.size(); i++) {
		if (pattern[i] == '{') {
			depth++;
		} else if (pattern[i] == '}') {
			if (--depth == 0) {
				close = i;
				break;
			}
		} else if (pattern[i] == ',' && depth == 1) {
			commas.push_back(i);
		}
	}
	if (close == string::npos) {
		out.push_back(pattern); // unbalanced: take literally
		return out.size() <= kMaxExpansions;
	}
	if (commas.empty()) {
		return ExpandBraces(pattern, open + 1, out); // "{x}": literal braces, look further on
	}
	auto head = pattern.substr(0, open);
	auto tail = pattern.substr(close + 1);
	size_t start = open + 1;
	commas.push_back(close);
	vector<string> seen;
	for (auto c : commas) {
		auto alt = pattern.substr(start, c - start);
		start = c + 1;
		if (std::find(seen.begin(), seen.end(), alt) != seen.end()) {
			continue; // {a,a}: the same alternative once
		}
		seen.push_back(alt);
		if (!ExpandBraces(head + alt + tail, open, out)) {
			return false;
		}
	}
	return true;
}

bool IsRemote(const string &path) {
	return path.find("://") != string::npos;
}

} // namespace

vector<string> ResolvePaths(ClientContext &context, const Value &arg, const string &caller, bool allow_empty) {
	vector<string> patterns;
	// allow_empty decides whether "nothing to read" is an error: an empty glob, an empty list, and a NULL
	// list (a job's "new files" list on a night without new files) alike.
	if (arg.IsNull()) {
		if (allow_empty && arg.type().id() == LogicalTypeId::LIST) {
			return {};
		}
		throw BinderException("%s: files is NULL; pass a path, a glob such as 'inbox/**' or a list of paths "
		                      "[read.files]%s",
		                      caller,
		                      arg.type().id() == LogicalTypeId::LIST
		                          ? " (a NULL list with allow_empty := true reads nothing)"
		                          : "");
	}
	if (arg.type().id() == LogicalTypeId::LIST && ListValue::GetChildren(arg).empty() && !allow_empty) {
		throw BinderException("%s: the list of files is empty [read.no_files] (pass allow_empty := true to get no "
		                      "rows instead)",
		                      caller);
	}
	if (arg.type().id() == LogicalTypeId::LIST) {
		for (auto &e : ListValue::GetChildren(arg)) {
			if (e.IsNull()) {
				throw BinderException("%s: the list of files contains a NULL [read.files]", caller);
			}
			patterns.push_back(e.ToString());
		}
	} else {
		patterns.push_back(arg.ToString());
	}
	auto &fs = FileSystem::GetFileSystem(context);
	vector<string> out;
	for (auto &p : patterns) {
		if (p.empty()) {
			throw BinderException("%s: empty file name [read.files]", caller);
		}
		// Bounds the recursion and rescans of the expansion: no file name needs more than this.
		if (p.size() > 4096 || std::count(p.begin(), p.end(), '{') > 64) {
			throw BinderException("%s: the pattern is longer than 4096 characters or has more than 64 '{' "
			                      "groups; pass a list of paths [read.pattern_limit]",
			                      caller);
		}
		vector<string> expanded;
		if (!ExpandBraces(p, 0, expanded)) {
			throw BinderException("%s: the pattern '%s' expands to more than %llu paths; simplify the {a,b} "
			                      "alternatives or pass a list of paths [read.pattern_limit]",
			                      caller, p, (unsigned long long)kMaxExpansions);
		}
		bool any = false;
		for (auto &e : expanded) {
			if (context.IsInterrupted()) {
				throw InterruptException();
			}
			if (!FileSystem::HasGlob(e)) {
				// A folder is a common first try: say how to read what is in it.
				bool is_dir = false;
				if (!IsRemote(e)) {
					try {
						is_dir = fs.DirectoryExists(e);
					} catch (std::exception &) {
						is_dir = false;
					}
				}
				if (is_dir) {
					auto base = StringUtil::EndsWith(e, "/") ? e.substr(0, e.size() - 1) : e;
					throw BinderException("%s: '%s' is a folder; to read the files in it use '%s/*', or "
					                      "'%s/**' to include subfolders [read.directory]",
					                      caller, e, base, base);
				}
				out.push_back(e);
				any = true;
				continue;
			}
			vector<OpenFileInfo> matches;
			try {
				matches = fs.Glob(e);
			} catch (std::exception &ex) {
				// not by its type: on macOS an error that DuckDB throws has another one than the extension's
				ErrorData error(ex);
				if (error.Type() == ExceptionType::INTERRUPT) {
					throw;
				}
				throw BinderException("%s: cannot list the files matching '%s': %s [read.glob]", caller, e,
				                      error.RawMessage());
			}
			for (auto &f : matches) {
				out.push_back(f.path);
				any = true;
			}
		}
		if (!any && !allow_empty) {
			throw BinderException("%s: no files match '%s' [read.no_files] (pass allow_empty := true to get no "
			                      "rows instead)",
			                      caller, p);
		}
	}
	std::sort(out.begin(), out.end());
	out.erase(std::unique(out.begin(), out.end()), out.end());
	return out;
}

namespace {
[[noreturn]] void ThrowIo(string message) {
	edi::Diagnostic d;
	d.kind = edi::DiagKind::Io;
	d.rule = "read.io";
	d.message = std::move(message);
	throw edi::EdiError(std::move(d));
}
//! An open/read failure that is about the input (missing, no permission, HTTP 404/403/5xx, a deleted
//! S3 key): an EdiError, so ignore_errors turns it into a row. Interrupts and out-of-memory propagate.
bool IsInputFailure(const Exception &e) {
	switch (ErrorData(e).Type()) {
	case ExceptionType::IO:
	case ExceptionType::HTTP:
	case ExceptionType::PERMISSION:
		return true;
	default:
		return false;
	}
}
} // namespace

string ReadWholeFile(ClientContext &context, const string &path, idx_t max_size) {
	auto &fs = FileSystem::GetFileSystem(context);
	unique_ptr<FileHandle> handle;
	idx_t size;
	try {
		handle = fs.OpenFile(path, FileFlags::FILE_FLAGS_READ);
		size = static_cast<idx_t>(handle->GetFileSize());
	} catch (Exception &e) {
		if (!IsInputFailure(e)) {
			throw;
		}
		ThrowIo(ErrorData(e).RawMessage());
	}
	if (size > max_size) {
		edi::Diagnostic d;
		d.kind = edi::DiagKind::Limit;
		d.rule = "limit.input_bytes";
		d.message = "the file is " + std::to_string(size) + " bytes, more than maximum_object_size (" +
		            std::to_string(max_size) + "); raise maximum_object_size to read it";
		throw edi::EdiError(std::move(d));
	}
	string buffer;
	buffer.resize(size);
	idx_t total = 0;
	try {
		while (total < size) {
			if (context.IsInterrupted()) {
				throw InterruptException();
			}
			auto n = handle->Read(reinterpret_cast<void *>(&buffer[total]), size - total);
			if (n <= 0) {
				ThrowIo("short read: got " + std::to_string(total) + " of " + std::to_string(size) +
				        " bytes (was the file changed or the connection lost?)");
			}
			total += static_cast<idx_t>(n);
		}
	} catch (Exception &e) {
		if (!IsInputFailure(e)) {
			throw;
		}
		ThrowIo("reading failed after " + std::to_string(total) + " of " + std::to_string(size) +
		        " bytes: " + ErrorData(e).RawMessage());
	}
	return buffer;
}

edi::Limits FileLimits(ClientContext &context, idx_t maximum_object_size, idx_t file_size) {
	edi::Limits limits;
	limits.max_input_bytes = maximum_object_size;
	uint64_t need = 4ull * file_size + maximum_object_size;
	Value setting;
	if (context.TryGetCurrentSetting(MAX_DECOMPRESSED_SETTING, setting) && !setting.IsNull() &&
	    setting.GetValue<uint64_t>() != 0) {
		limits.max_decoded_bytes = setting.GetValue<uint64_t>();
	} else {
		limits.max_decoded_bytes = MinValue<uint64_t>(limits.max_decoded_bytes, need);
	}
	limits.decoded_hint = string("for a file you trust, raise it with SET ") + MAX_DECOMPRESSED_SETTING + " = <bytes>";
	return limits;
}

string ValidUtf8(string s) {
	if (Utf8Proc::Analyze(s.data(), s.size()) == UnicodeType::INVALID) {
		return edi::SanitizeUtf8(s.data(), s.size());
	}
	return s;
}

LogicalType DiagnosticType() {
	child_list_t<LogicalType> w;
	w.emplace_back("kind", LogicalType::VARCHAR);
	w.emplace_back("severity", LogicalType::VARCHAR);
	w.emplace_back("rule", LogicalType::VARCHAR);
	w.emplace_back("location", LogicalType::VARCHAR);
	w.emplace_back("message", LogicalType::VARCHAR);
	return LogicalType::STRUCT(std::move(w));
}

Value DiagnosticValue(const edi::Diagnostic &d) {
	auto str = [](const string &s) { return s.empty() ? Value(LogicalType::VARCHAR) : Value(ValidUtf8(s)); };
	child_list_t<Value> s;
	s.emplace_back("kind", Value(edi::ToString(d.kind)));
	s.emplace_back("severity", Value(edi::ToString(d.severity)));
	s.emplace_back("rule", str(d.rule));
	s.emplace_back("location", str(d.location));
	s.emplace_back("message", str(d.message));
	return Value::STRUCT(std::move(s));
}

} // namespace duckdb
