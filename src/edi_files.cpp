#include "edi_files.hpp"

#include "edi_core.hpp"
#include "edi_xml.hpp"

#include "duckdb/common/file_system.hpp"
#include "utf8proc_wrapper.hpp"

#include <algorithm>

namespace duckdb {

namespace {
// --- file list ------------------------------------------------------------------

//! Expand {a,b} alternatives (nestable) before globbing: DuckDB's Glob has no braces.
void ExpandBraces(const string &pattern, vector<string> &out) {
	auto open = pattern.find('{');
	if (open == string::npos) {
		out.push_back(pattern);
		return;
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
		return;
	}
	auto head = pattern.substr(0, open);
	auto tail = pattern.substr(close + 1);
	size_t start = open + 1;
	commas.push_back(close);
	for (auto c : commas) {
		ExpandBraces(head + pattern.substr(start, c - start) + tail, out);
		start = c + 1;
	}
}

} // namespace

vector<string> ResolvePaths(ClientContext &context, const Value &arg, const string &caller) {
	vector<string> patterns;
	if (arg.IsNull()) {
		throw BinderException("%s: files must not be NULL", caller);
	}
	if (arg.type().id() == LogicalTypeId::LIST) {
		for (auto &e : ListValue::GetChildren(arg)) {
			if (!e.IsNull()) {
				patterns.push_back(e.ToString());
			}
		}
	} else {
		patterns.push_back(arg.ToString());
	}
	auto &fs = FileSystem::GetFileSystem(context);
	vector<string> out;
	for (auto &p : patterns) {
		vector<string> expanded;
		ExpandBraces(p, expanded);
		bool any = false;
		for (auto &e : expanded) {
			if (!FileSystem::HasGlob(e)) {
				out.push_back(e);
				any = true;
				continue;
			}
			for (auto &f : fs.Glob(e)) {
				out.push_back(f.path);
				any = true;
			}
		}
		if (!any) {
			throw BinderException("%s: no files match '%s' [read.no_files]", caller, p);
		}
	}
	std::sort(out.begin(), out.end());
	out.erase(std::unique(out.begin(), out.end()), out.end());
	return out;
}

string ReadWholeFile(ClientContext &context, const string &path, idx_t max_size, const string &caller) {
	auto &fs = FileSystem::GetFileSystem(context);
	unique_ptr<FileHandle> handle;
	idx_t size;
	try {
		handle = fs.OpenFile(path, FileFlags::FILE_FLAGS_READ);
		size = static_cast<idx_t>(handle->GetFileSize());
	} catch (IOException &e) {
		// name the rule: an unreadable file is about the input, not a bug in the extension
		throw IOException("%s [read.io]", ErrorData(e).RawMessage());
	}
	if (size > max_size) {
		edi::Diagnostic d;
		d.kind = edi::DiagKind::Limit;
		d.rule = "limit.input_bytes";
		d.message = "file is " + std::to_string(size) + " bytes, more than maximum_object_size (" +
		            std::to_string(max_size) + ")";
		throw edi::EdiError(std::move(d));
	}
	string buffer;
	buffer.resize(size);
	idx_t total = 0;
	while (total < size) {
		auto n = handle->Read(reinterpret_cast<void *>(&buffer[total]), size - total);
		if (n <= 0) {
			throw IOException("%s: short read on '%s' [read.io]", caller, path);
		}
		total += static_cast<idx_t>(n);
	}
	return buffer;
}

string ValidUtf8(string s) {
	if (Utf8Proc::Analyze(s.data(), s.size()) == UnicodeType::INVALID) {
		return edi::SanitizeUtf8(s.data(), s.size());
	}
	return s;
}

} // namespace duckdb
