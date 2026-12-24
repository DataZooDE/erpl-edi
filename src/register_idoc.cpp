// P6 slice (HLD §12, D15, BRD FR-I1): edi_invoice -> INVOIC02 as SQL macros composing erpl_idoc.
// Design and every qualifier decision: docs/adr/0003-invoic02-mapping-macros.md.
//
// - No code dependency on erpl_idoc: the macros are registered from C++ (DefaultTableMacro), which does not
//   bind the body at load. (A SQL CREATE MACRO binds its body on DuckDB 2.0.1 and would fail without it.)
// - The erpl_idoc macros start with __erpl_edi_require_extension, whose bind names what is missing; DuckDB binds
//   the FROM clause left to right, so that error comes before any "function does not exist".
// - Qualifiers and code conversions come from a mapping table (kind, source, target, note, direction), never from the
//   macro bodies. invoic02_default_mapping() is the shipped default.
// - Every CTE of a macro body is named __erpl_edi_*: DuckDB binds the query() that reads a caller's relation in the
//   body's scope, where a CTE wins over a table of the same name, so a user table named like a CTE (big, d, inv, ...)
//   would be read as the CTE. References keep the short name as alias (FROM __erpl_edi_big AS big).
//   scripts/check_macro_ctes.py (make check_docs) fails on a CTE without the prefix.

#include "erpl_edi_functions.hpp"
#include "edi_doc.hpp"

#include "edi_idoc_macros.hpp"

#include "duckdb/catalog/catalog.hpp"
#include "duckdb/catalog/default/default_functions.hpp"
#include "duckdb/catalog/default/default_table_functions.hpp"
#include "duckdb/catalog/entry_lookup_info.hpp"
#include "duckdb/common/file_system.hpp"
#include "duckdb/main/database.hpp"
#include "duckdb/main/extension_manager.hpp"

namespace duckdb {

namespace {

// --- __erpl_edi_require_extension(name, caller, min_version := NULL) ----------------------------------------
// One row when the extension is loaded, else an error naming the calling macro. With min_version (ADR 0011
// decision 2) a loaded release older than it is an error too. Only a release version (vYYYY.MM.DD) is compared: a
// local build reports a commit hash and passes.

bool IsReleaseVersion(const string &v) {
	if (v.size() != 11 || v[0] != 'v' || v[5] != '.' || v[8] != '.') {
		return false;
	}
	for (idx_t i = 1; i < v.size(); i++) {
		if (i != 5 && i != 8 && (v[i] < '0' || v[i] > '9')) {
			return false;
		}
	}
	return true;
}

struct RequireData : public TableFunctionData {
	bool done = false;
};

struct RequireState : public GlobalTableFunctionState {
	bool done = false;
};

unique_ptr<FunctionData> RequireBind(ClientContext &context, TableFunctionBindInput &input,
                                     vector<LogicalType> &return_types, vector<Identifier> &names) {
	auto name = input.inputs[0].IsNull() ? string() : input.inputs[0].ToString();
	auto caller = input.inputs.size() > 1 && !input.inputs[1].IsNull() ? input.inputs[1].ToString() : name;
	if (!DatabaseInstance::GetDatabase(context).ExtensionIsLoaded(name)) {
		throw BinderException("%s needs the %s extension: INSTALL %s FROM community; LOAD %s;", caller, name, name,
		                      name);
	}
	for (auto &kv : input.named_parameters) {
		if (!StringUtil::CIEquals(kv.first.GetIdentifierName(), "min_version") || kv.second.IsNull()) {
			continue;
		}
		auto info = ExtensionManager::Get(context).GetExtensionInfo(name);
		string loaded = info && info->install_info ? info->install_info->version : string();
		auto wanted = kv.second.ToString();
		// the dates compare as text: vYYYY.MM.DD
		if (IsReleaseVersion(loaded) && IsReleaseVersion(wanted) && loaded < wanted) {
			throw BinderException("%s needs %s >= %s (loaded: %s): FORCE INSTALL %s FROM 'https://get.erpl.io'; then restart DuckDB",
			                      caller, name, wanted, loaded, name);
		}
	}
	return_types.push_back(LogicalType::BOOLEAN);
	names.emplace_back(Identifier("__erpl_edi_guard"));
	return make_uniq<RequireData>();
}

unique_ptr<GlobalTableFunctionState> RequireInit(ClientContext &, TableFunctionInitInput &) {
	return make_uniq<RequireState>();
}

void RequireFunction(ClientContext &, TableFunctionInput &input, DataChunk &output) {
	auto &state = input.global_state->Cast<RequireState>();
	if (state.done) {
		output.SetCardinality(0);
		return;
	}
	state.done = true;
	output.SetValue(0, 0, Value::BOOLEAN(true));
	output.SetCardinality(1);
}

// --- __erpl_edi_relation_sql(arg, role) ---------------------------------------------------------------------
// The SQL that reads a relation argument, following erpl_idoc's rule: a file by its extension, a query in
// parentheses as trusted SQL, otherwise a table or view name that must be an identifier. Role 'invoices' also
// takes e-invoice paths and globs (read through read_invoice); role 'mapping' maps NULL to the shipped default;
// role 'structure' maps NULL to an empty tree (no ordering needed).

string SqlQuote(const string &s) {
	return "'" + StringUtil::Replace(s, "'", "''") + "'";
}

bool EndsWithCI(const string &s, const string &suffix) {
	return s.size() >= suffix.size() && StringUtil::CIEquals(s.substr(s.size() - suffix.size()), suffix);
}

// A table or view name, optionally qualified (inv, db.main.inv, "my map"), split into its parts. False when it is not
// one.
bool NameParts(const string &s, vector<string> &parts) {
	parts.clear();
	idx_t i = 0;
	while (true) {
		string part;
		if (i < s.size() && s[i] == '"') {
			for (i++;; i++) {
				if (i >= s.size()) {
					return false;
				}
				if (s[i] == '"') {
					if (i + 1 < s.size() && s[i + 1] == '"') {
						i++;
					} else {
						i++;
						break;
					}
				}
				part += s[i];
			}
		} else {
			for (; i < s.size() && s[i] != '.'; i++) {
				char c = s[i];
				bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (c & 0x80) ||
				          (!part.empty() && ((c >= '0' && c <= '9') || c == '$'));
				if (!ok) {
					return false;
				}
				part += c;
			}
		}
		if (part.empty()) {
			return false;
		}
		parts.push_back(part);
		if (i == s.size()) {
			return true;
		}
		if (s[i++] != '.') {
			return false;
		}
	}
}

// The same name as quoted identifiers: every part is quoted, so a name can never be anything but a name. Empty when
// it is not one.
string QuotedName(const string &s) {
	vector<string> parts;
	if (!NameParts(s, parts)) {
		return string();
	}
	string out;
	for (auto &part : parts) {
		out += (out.empty() ? "\"" : ".\"") + StringUtil::Replace(part, "\"", "\"\"") + "\"";
	}
	return out;
}

// Role 'idocs' (ADR 0011): IDoc files are read with sap_idoc_read_raw (a list, a path, a glob, or a name with an IDoc
// extension); a query in parentheses is used as is; a bare name is a file when one exists, else a table or view.
// With allow_empty a pattern that matches nothing gives no rows instead of erpl_idoc's error.
struct IdocReadOptions {
	string encoding = "utf-8";
	bool lenient = false;
	bool allow_empty = false;
};

string EmptyIdocRecords() {
	return "SELECT NULL::BIGINT AS document_key, NULL::BIGINT AS record_index, NULL::VARCHAR AS record_type, "
	       "NULL::BLOB AS raw_record, NULL::VARCHAR AS filename WHERE false";
}

string ReadRawSql(const string &files, const IdocReadOptions &o) {
	return "SELECT * FROM sap_idoc_read_raw(" + files + ", filename := true, encoding := " + SqlQuote(o.encoding) +
	       ", lenient := " + (o.lenient ? "true" : "false") + ")";
}

// A path or glob that names no file
bool MatchesNothing(ClientContext &context, const string &p) {
	auto &fs = FileSystem::GetFileSystem(context);
	return FileSystem::HasGlob(p) ? fs.GlobFiles(p, FileGlobOptions::ALLOW_EMPTY).empty() : !fs.FileExists(p);
}

// A table or view by its name, qualified or not (staging.recs, "s"."t", db.main.t)
bool TableExists(ClientContext &context, const string &name) {
	vector<string> parts;
	if (!NameParts(name, parts) || parts.size() > 3) {
		return false;
	}
	vector<Identifier> path;
	for (auto &p : parts) {
		path.emplace_back(p);
	}
	for (auto type : {CatalogType::TABLE_ENTRY, CatalogType::VIEW_ENTRY}) {
		try {
			EntryLookupInfo lookup(type, QualifiedName::FromPath(path));
			if (Catalog::GetEntry(context, lookup, OnEntryNotFound::RETURN_NULL)) {
				return true;
			}
		} catch (std::exception &e) { // not by its type: on macOS an error that DuckDB throws has another one than the extension's
			if (ErrorData(e).Type() != ExceptionType::CATALOG) {
				throw;
			}
			// a schema or catalog that does not exist
		}
	}
	return false;
}

string IdocRelationSql(ClientContext *context, const Value &arg, const IdocReadOptions &o) {
	if (arg.IsNull()) {
		throw InvalidInputException("erpl_edi: the idocs argument is NULL");
	}
	if (arg.type().id() == LogicalTypeId::LIST) {
		auto list = arg.DefaultCastAs(LogicalType::LIST(LogicalType::VARCHAR));
		if (!o.allow_empty || !context) {
			return ReadRawSql(list.ToSQLString(), o);
		}
		// with allow_empty a pattern that matches nothing is left out (erpl_idoc stops at bind on it), so one empty
		// inbox of several reads as nothing
		vector<Value> files;
		for (auto &v : ListValue::GetChildren(list)) {
			if (!v.IsNull() && !MatchesNothing(*context, v.ToString())) {
				files.push_back(v);
			}
		}
		if (files.empty()) {
			return EmptyIdocRecords();
		}
		return ReadRawSql(Value::LIST(LogicalType::VARCHAR, std::move(files)).ToSQLString(), o);
	}
	auto s = arg.ToString();
	auto trimmed = s;
	StringUtil::Trim(trimmed);
	if (trimmed.size() > 2 && trimmed.front() == '(' && trimmed.back() == ')') {
		return "SELECT * FROM " + trimmed; // a query the caller wrote: trusted SQL, as in erpl_idoc
	}
	auto name = QuotedName(s);
	bool file = s.find('/') != string::npos || s.find('\\') != string::npos || s.find('*') != string::npos ||
	            s.find('?') != string::npos || EndsWithCI(s, ".idoc") || EndsWithCI(s, ".txt") || EndsWithCI(s, ".dat") ||
	            EndsWithCI(s, ".edi");
	if (!file && context && !s.empty() && s.front() != '"') {
		// a bare name: a file in the working directory when one is there, else a table or view
		if (FileSystem::GetFileSystem(*context).FileExists(s)) {
			file = true;
		} else if (name.empty() || !TableExists(*context, s)) {
			throw InvalidInputException("erpl_edi: '%s' is neither a file nor a table or view: for a file in the "
			                            "working directory write './%s'",
			                            s, s);
		}
	}
	if (file || name.empty()) {
		if (o.allow_empty && context && MatchesNothing(*context, s)) {
			return EmptyIdocRecords();
		}
		return ReadRawSql(SqlQuote(s), o);
	}
	return "SELECT * FROM " + name;
}

string RelationSql(const Value &arg, const string &role) {
	if (role == "idocs") {
		return IdocRelationSql(nullptr, arg, IdocReadOptions());
	}
	if (arg.IsNull()) {
		if (role == "mapping") {
			return "SELECT * FROM invoic02_default_mapping()";
		}
		if (role == "structure") {
			return "SELECT NULL::VARCHAR AS segnam, NULL::BIGINT AS nr WHERE false";
		}
		throw InvalidInputException("erpl_edi: the %s argument is NULL", role);
	}
	// e-invoice files: a broken one is a row with its error (a rejection), never the end of the batch
	const string read_options = ", ignore_errors := true)";
	if (arg.type().id() == LogicalTypeId::LIST) {
		if (role != "invoices") {
			throw InvalidInputException("erpl_edi: the %s argument is a list; pass one file, table or view name, or "
			                            "query in parentheses",
			                            role);
		}
		return "SELECT * FROM read_invoice(" + arg.DefaultCastAs(LogicalType::LIST(LogicalType::VARCHAR)).ToSQLString() +
		       "::VARCHAR[], allow_empty := true" + read_options;
	}
	auto s = arg.ToString();
	auto trimmed = s;
	StringUtil::Trim(trimmed);
	if (trimmed.size() > 2 && trimmed.front() == '(' && trimmed.back() == ')') {
		return "SELECT * FROM " + trimmed; // a query the caller wrote: trusted SQL, as in erpl_idoc
	}
	auto q = SqlQuote(s);
	if (EndsWithCI(s, ".csv") || EndsWithCI(s, ".csv.gz") || EndsWithCI(s, ".tsv")) {
		// a mapping is text through and through: a code like 001 must keep its zeros, and an empty cell is an
		// empty target, not a missing one
		return role == "mapping" ? "SELECT * FROM read_csv(" + q + ", all_varchar := true, nullstr := '\\N')"
		                         : "SELECT * FROM read_csv(" + q + ")";
	}
	if (EndsWithCI(s, ".parquet")) {
		return "SELECT * FROM read_parquet(" + q + ")";
	}
	if (EndsWithCI(s, ".json")) {
		return "SELECT * FROM read_json(" + q + ")";
	}
	auto name = QuotedName(s);
	bool path = name.empty() && (s.find('/') != string::npos || s.find('\\') != string::npos);
	if (role == "invoices" && (path || EndsWithCI(s, ".xml") || EndsWithCI(s, ".pdf") ||
	                           (name.empty() && s.find('*') != string::npos))) {
		return "SELECT * FROM read_invoice(" + q + read_options;
	}
	if (path) {
		return "SELECT * FROM read_csv(" + q + (role == "mapping" ? ", all_varchar := true, nullstr := '\\N')" : ")");
	}
	if (name.empty()) {
		throw InvalidInputException("erpl_edi: the %s argument '%s' is not a file, a table or view name, or a "
		                            "query in parentheses (a name with other characters needs double quotes)",
		                            role, s);
	}
	return "SELECT * FROM " + name;
}

void RelationSqlFun(DataChunk &args, ExpressionState &state, Vector &result) {
	for (idx_t row = 0; row < args.size(); row++) {
		auto rv = args.data[1].GetValue(row);
		auto role = rv.IsNull() ? string() : rv.ToString();
		if (role == "idocs") {
			// (arg, 'idocs', encoding, lenient, allow_empty)
			if (args.ColumnCount() != 5) {
				throw InvalidInputException("erpl_edi: the idocs role takes (arg, 'idocs', encoding, lenient, allow_empty)");
			}
			IdocReadOptions o;
			auto enc = args.data[2].GetValue(row);
			o.encoding = enc.IsNull() ? "utf-8" : enc.ToString();
			auto len = args.data[3].GetValue(row);
			o.lenient = !len.IsNull() && BooleanValue::Get(len.DefaultCastAs(LogicalType::BOOLEAN));
			auto emp = args.data[4].GetValue(row);
			o.allow_empty = !emp.IsNull() && BooleanValue::Get(emp.DefaultCastAs(LogicalType::BOOLEAN));
			result.SetValue(row, Value(IdocRelationSql(&state.GetContext(), args.data[0].GetValue(row), o)));
			continue;
		}
		if (args.ColumnCount() != 2) {
			throw InvalidInputException("erpl_edi: only the idocs role takes read options, not the %s role", role);
		}
		result.SetValue(row, Value(RelationSql(args.data[0].GetValue(row), role)));
	}
	if (args.size() == 1) {
		result.SetVectorType(VectorType::CONSTANT_VECTOR);
	}
}

// --- __erpl_edi_literal(value) -----------------------------------------------------------------------------
// The SQL literal of an argument, spliced into the query text sap_idoc_number takes.

void LiteralFun(DataChunk &args, ExpressionState &, Vector &result) {
	for (idx_t row = 0; row < args.size(); row++) {
		result.SetValue(row, Value(args.data[0].GetValue(row).ToSQLString()));
	}
	if (args.size() == 1) {
		result.SetVectorType(VectorType::CONSTANT_VECTOR);
	}
}

// --- helper scalar macros -----------------------------------------------------------------------------------

const DefaultMacro HELPER_MACROS[] = {
    // the mapping lookup: exact (kind, source), else the (kind, '*') fallback ('*' target = pass through);
    // NULL when there is neither. A NULL source maps to NULL (nothing to convert).
    {DEFAULT_SCHEMA, "__erpl_edi_lookup",
     "(mp, kind, src) AS CASE WHEN src IS NULL THEN NULL "
     "WHEN map_contains(mp, kind || chr(31) || src) THEN "
     "  CASE WHEN mp[kind || chr(31) || src] = '*' THEN src ELSE mp[kind || chr(31) || src] END "
     "WHEN map_contains(mp, kind || chr(31) || '*') THEN "
     "  CASE WHEN mp[kind || chr(31) || '*'] = '*' THEN src ELSE mp[kind || chr(31) || '*'] END "
     "ELSE NULL END"},
    {DEFAULT_SCHEMA, "__erpl_edi_unmapped",
     "(mp, kind, src, mname) AS CASE WHEN src IS NOT NULL AND __erpl_edi_lookup(mp, kind, src) IS NULL "
     "THEN 'mapping ' || mname || ' has no ' || kind || ' for ''' || src || '''' END"},
    // one field of a segment: name, value as text. __erpl_edi_gap adds why it cannot be written (NULL = fine):
    // the reason, its stable code, and the mapping row (kind, source) that would settle it
    {DEFAULT_SCHEMA, "__erpl_edi_gap",
     "(name, val, reason, code, kind, src) AS struct_pack(f := name, v := CAST(val AS VARCHAR), "
     "r := CAST(reason AS VARCHAR), c := CAST(CASE WHEN reason IS NOT NULL THEN code END AS VARCHAR), "
     "k := CAST(CASE WHEN reason IS NOT NULL THEN kind END AS VARCHAR), "
     "s := CAST(CASE WHEN reason IS NOT NULL THEN src END AS VARCHAR))"},
    {DEFAULT_SCHEMA, "__erpl_edi_fld", "(name, val) AS __erpl_edi_gap(name, val, NULL, NULL, NULL, NULL)"},
    {DEFAULT_SCHEMA, "__erpl_edi_mfld",
     "(name, mp, kind, src, mname) AS __erpl_edi_gap(name, __erpl_edi_lookup(mp, kind, src), "
     "__erpl_edi_unmapped(mp, kind, src, mname), 'mapping.missing', kind, src)"},
    // the tax code of a VAT category and rate, source '<category>/<rate>' ('O/' without a rate). At 0% the rate
    // does not say which case it is (reverse charge, exempt, zero-rated, ...), so the shipped "leave it to SAP"
    // fallback does not count there: it needs a row of its own
    {DEFAULT_SCHEMA, "__erpl_edi_tax_key", "(v) AS v.category || '/' || coalesce(__erpl_edi_num(v.rate), '')"},
    {DEFAULT_SCHEMA, "__erpl_edi_tax_fld",
     "(mp, v, mname) AS __erpl_edi_gap('MWSKZ', __erpl_edi_lookup(mp, 'tax_code', __erpl_edi_tax_key(v)), "
     "CASE WHEN __erpl_edi_lookup(mp, 'tax_code', __erpl_edi_tax_key(v)) IS NULL "
     "THEN __erpl_edi_unmapped(mp, 'tax_code', __erpl_edi_tax_key(v), mname) "
     "WHEN coalesce(v.rate, 0) = 0 AND __erpl_edi_lookup(mp, 'tax_code', __erpl_edi_tax_key(v)) = '' "
     "AND NOT map_contains(mp, 'tax_code' || chr(31) || __erpl_edi_tax_key(v)) "
     "THEN 'mapping ' || mname || ' has no tax_code for ''' || __erpl_edi_tax_key(v) || '''; without VAT the rate does "
     "not tell SAP which case it is (an empty target leaves it to SAP)' END, "
     "'mapping.missing', 'tax_code', __erpl_edi_tax_key(v))"},
    // a decimal as text without trailing zeros: never rounded, 288.7900 -> 288.79, 1.000000 -> 1
    {DEFAULT_SCHEMA, "__erpl_edi_num",
     "(x) AS CASE WHEN x IS NULL THEN NULL WHEN contains(CAST(x AS VARCHAR), '.') "
     "THEN rtrim(rtrim(CAST(x AS VARCHAR), '0'), '.') ELSE CAST(x AS VARCHAR) END"},
    // a party's identifiers as mapping sources, in order: VAT:<vat id>, <scheme>:<legal id> (LEGAL without a
    // scheme), <scheme>:<id> for each further id (ID without a scheme), TAX:<tax number>
    {DEFAULT_SCHEMA, "__erpl_edi_party_keys",
     "(p) AS list_filter(["
     "CASE WHEN p['vat_id'] IS NOT NULL THEN 'VAT:' || p['vat_id'] END, "
     "CASE WHEN p['legal_id']['id'] IS NOT NULL THEN coalesce(p['legal_id']['scheme'], 'LEGAL') || ':' || p['legal_id']['id'] END] "
     "|| coalesce(list_transform(p['ids'], lambda x: coalesce(x['scheme'], 'ID') || ':' || x['id']), []) "
     "|| [CASE WHEN p['tax_number'] IS NOT NULL THEN 'TAX:' || p['tax_number'] END], lambda k: k IS NOT NULL)"},
    // the first identifier with a row of `kind`, else the (kind, '*') row. A target of '*' never passes the
    // raw identifier through, and an empty one is a row still to be filled in: both count as no mapping.
    {DEFAULT_SCHEMA, "__erpl_edi_party_lookup",
     "(mp, kind, keys) AS nullif(nullif(coalesce("
     "list_filter(list_transform(keys, lambda k: CASE WHEN map_contains(mp, kind || chr(31) || k) "
     "THEN mp[kind || chr(31) || k] END), lambda v: v IS NOT NULL)[1], "
     "CASE WHEN map_contains(mp, kind || chr(31) || '*') THEN mp[kind || chr(31) || '*'] END, ''), '*'), '')"},
    {DEFAULT_SCHEMA, "__erpl_edi_party_unmapped",
     "(mp, kind, keys, who, mname) AS CASE WHEN __erpl_edi_party_lookup(mp, kind, keys) IS NULL "
     "THEN 'mapping ' || mname || ' has no ' || kind || ' for the ' || who || ' (' || "
     "coalesce(nullif(array_to_string(keys, ', '), ''), 'it has no identifier') || ')' END"},
    // the PO item of an order line reference by the partner's rules, in order: as_is (1-6 digits),
    // po_dot_item (<PO>.<item>, item 1-6 digits), lookup (a po_item row for the reference). NULL when none
    // yields one.
    {DEFAULT_SCHEMA, "__erpl_edi_po_item",
     "(mp, rules, ref) AS list_filter(list_transform(rules, lambda r: CASE r "
     "WHEN 'as_is' THEN CASE WHEN regexp_full_match(ref, '[0-9]{1,6}') THEN ref END "
     "WHEN 'po_dot_item' THEN nullif(regexp_extract(ref, '^(.+)\\.([0-9]{1,6})$', 2), '') "
     "WHEN 'lookup' THEN CASE WHEN map_contains(mp, 'po_item' || chr(31) || ref) THEN mp['po_item' || chr(31) || ref] END "
     "END), lambda v: v IS NOT NULL AND v <> '')[1]"},
    // the SAP PO number for an order reference the sender quotes: rows po_number '<vendor>|<reference>', then
    // '*|<reference>', '<vendor>|*', '*|*'; a target of '*' keeps the reference (this vendor quotes our numbers).
    // NULL when no row matches: the quoted reference is never sent as the PO number by default.
    {DEFAULT_SCHEMA, "__erpl_edi_po_number",
     "(mp, vendor, ref) AS CASE WHEN ref IS NOT NULL THEN list_transform(list_transform(list_filter("
     "[coalesce(vendor, '') || '|' || ref, '*|' || ref, coalesce(vendor, '') || '|*', '*|*'], "
     "lambda k: map_contains(mp, 'po_number' || chr(31) || k)), lambda k: mp['po_number' || chr(31) || k]), "
     "lambda t: CASE WHEN t = '*' THEN ref ELSE t END)[1] END"},
    {DEFAULT_SCHEMA, "__erpl_edi_po_unmapped",
     "(mp, vendor, ref, mname) AS CASE WHEN ref IS NOT NULL AND __erpl_edi_po_number(mp, vendor, ref) IS NULL "
     "THEN 'mapping ' || mname || ' has no po_number for the order reference ''' || ref || ''' of vendor ' || "
     "coalesce(nullif(vendor, ''), '(unmapped)') || '; a quoted reference is never sent as the PO number' END"},
    // ISO date text -> the YYYYMMDD a CHAR date field of an IDoc holds
    {DEFAULT_SCHEMA, "__erpl_edi_d8", "(x) AS strftime(CAST(x AS DATE), '%Y%m%d')"},
    // a field value as the segment holds it: invoice_to_invoic02_fields shows a date as YYYY-MM-DD, the 8 characters
    // of the field (DATUM, a CHAR date) hold YYYYMMDD
    {DEFAULT_SCHEMA, "__erpl_edi_idoc_value",
     "(v, len) AS CASE WHEN len = 8 AND regexp_full_match(v, '[0-9]{4}-[0-9]{2}-[0-9]{2}') "
     "AND TRY_CAST(v AS DATE) IS NOT NULL THEN replace(v, '-', '') ELSE v END"},
    // where a field is (ADR 0011 decision 7's location), in both directions: segnum 7 E1EDKA1+RS NAME1, or without a
    // numbering E1EDKA1+RS NAME1; NULL for what concerns the whole invoice
    {DEFAULT_SCHEMA, "__erpl_edi_invoic02_loc",
     "(segnum, segnam, qual, field) AS CASE WHEN segnam IS NOT NULL THEN coalesce('segnum ' || segnum || ' ', '') "
     "|| segnam || coalesce('+' || nullif(qual, ''), '') || coalesce(' ' || field, '') END"},
    {nullptr, nullptr, nullptr}};

// --- table macros -------------------------------------------------------------------------------------------

// The shipped mapping. Every row says whether its code is documented (SAP Help, Logistics Invoice
// Verification inbound, SOURCE-4 in docs/dev/FIXTURE-SOURCES.md), only a domain fixed value, or a choice.
// direction (ADR 0011 decision 3): 'both' rows are written and read, 'out' rows only written (invoice ->
// INVOIC02), 'in' rows only read (INVOIC02 -> invoice: the concepts of SD billing output that the LIV inbound
// does not know).
const char *DEFAULT_MAPPING_SQL = R"SQL(
SELECT * FROM (VALUES
  ('document_type', '380', 'INVO', 'E1EDK01-BSART. Documented: LIV inbound, INVO = invoice', 'both'),
  ('document_type', '381', 'CRME', 'E1EDK01-BSART. Documented: LIV inbound, CRME = credit memo', 'both'),
  -- no vendor, buyer_partner and po_number rows: every customer maps its own partners and how each quotes PO
  -- numbers; a party or a quoted order reference without a row is a rejection
  ('partner_role', 'seller', 'RS', 'E1EDKA1-PARVW. Documented: LIV inbound uses LF/RS/RE; RS = invoicing party (domain EDIF3035). Assumption: RS rather than LF identifies the vendor', 'both'),
  ('partner_role', 'buyer', 'RE', 'E1EDKA1-PARVW. Documented: LIV inbound uses RE = invoice recipient (domain EDIF3035)', 'both'),
  ('partner_role', 'seller_alt', 'LF', 'E1EDKA1-PARVW. Domain fixed value only (EDIF3035 LF = vendor); the seller when there is no RS. Read only (in)', 'in'),
  ('partner_role', 'buyer_alt', 'AG', 'E1EDKA1-PARVW. Domain fixed value only (EDIF3035 AG = sold-to party); the buyer when there is no RE. Read only (in)', 'in'),
  ('partner_role', 'delivery', 'WE', 'E1EDKA1-PARVW. Domain fixed value only (EDIF3035 WE = goods recipient); the deliver-to party (BG-13). Read only (in)', 'in'),
  ('po_item_rule', '*', 'as_is', 'E1EDP02-ZEILE. Choice: an order line reference that is 1-6 digits is the PO item; add rules per vendor (as_is, po_dot_item, lookup)', 'both'),
  ('reference_qualifier', 'invoice_number', '009', 'E1EDK02-QUALF. Documented: LIV inbound, 009 = invoice number', 'both'),
  ('reference_qualifier', 'purchase_order_reference', '001', 'E1EDK02-QUALF. Domain fixed value only (EDI_QUALFR 001 = customer purchase order); LIV reads the PO per item (E1EDP02)', 'both'),
  ('reference_qualifier', 'sales_order_reference', '002', 'E1EDK02-QUALF. Domain fixed value only (EDI_QUALFR 002 = vendor order: the sales order of SD billing, BT-14). Read only (in)', 'in'),
  ('reference_qualifier', 'despatch_advice_reference', '012', 'E1EDK02-QUALF. Domain fixed value only (EDI_QUALFR 012 = delivery note number, BT-16). Read only (in)', 'in'),
  ('date_qualifier', 'issue_date', '012', 'E1EDK03-IDDAT. Documented: LIV inbound, 012 = document date', 'both'),
  ('date_qualifier', 'baseline_date', '024', 'E1EDK03-IDDAT. Documented: LIV inbound, 024 = baseline date for payment; the issue date is written, the terms count from it', 'both'),
  ('date_qualifier', 'billing_date', '026', 'E1EDK03-IDDAT. Domain fixed value only (IDDAT 026 = billing date); the issue date when there is no 012. Read only (in)', 'in'),
  ('date_qualifier', 'due_date', '028', 'E1EDK03-IDDAT. Domain fixed value only (IDDAT 028 = due date, BT-9). Read only (in)', 'in'),
  ('date_qualifier', 'delivery_date', '001', 'E1EDK03-IDDAT. Domain fixed value only (IDDAT 001 = delivery date (supplier), BT-72). Read only (in)', 'in'),
  ('payment_term_qualifier', 'discount_1', '001', 'E1EDK18-QUALF. Documented: LIV inbound, 001 = days and percentage of cash discount 1', 'both'),
  ('payment_term_qualifier', 'discount_2', '002', 'E1EDK18-QUALF. Documented: LIV inbound, 002 = days and percentage of cash discount 2', 'both'),
  ('payment_term_qualifier', 'net', '003', 'E1EDK18-QUALF. Documented: LIV inbound, 003 = net days; without values in E1EDK18 SAP takes the vendor''s terms', 'both'),
  ('item_reference_qualifier', 'purchase_order_reference', '001', 'E1EDP02-QUALF. Documented: LIV inbound, 001 = purchase order number and item', 'both'),
  ('item_reference_qualifier', 'despatch_advice_reference', '016', 'E1EDP02-QUALF. Documented: LIV inbound, 016 = delivery note number: finds the goods receipt and, without a PO item, the item by EAN or vendor material', 'both'),
  ('item_reference_qualifier', 'despatch_advice_alt', '012', 'E1EDP02-QUALF. Domain fixed value only (EDI_QUALFR 012 = delivery note number); the line''s delivery note when there is no 016. Read only (in)', 'in'),
  ('item_id_qualifier', 'seller_item_id', '002', 'E1EDP19-QUALF. Documented: LIV inbound, 002 = vendor material number', 'both'),
  ('item_id_qualifier', 'standard_item_id', '003', 'E1EDP19-QUALF. Documented: LIV inbound, 003 = EAN, used to find the item of a delivery note; written for GTINs (scheme 0160) only', 'both'),
  ('item_id_qualifier', 'buyer_item_id', '001', 'E1EDP19-QUALF. Domain fixed value only (EDI_QUALFI 001 = customer material number)', 'both'),
  ('line_amount_qualifier', 'net_amount', '003', 'E1EDP26-QUALF. Documented: LIV inbound, 003 = net value', 'both'),
  ('line_amount_qualifier', 'net_amount_alt', '005', 'E1EDP26-QUALF. Domain fixed value only (QUAL_BETRG 005 = absolute net value of item); the line net amount when there is no 003. Read only (in)', 'in'),
  ('summary_qualifier', 'tax', '005', 'E1EDS01-SUMID. Domain fixed value only (SUMID 005 = sales tax total)', 'both'),
  ('summary_qualifier', 'tax_exclusive', '010', 'E1EDS01-SUMID. Documented: LIV inbound, 010 = net invoice value', 'both'),
  ('summary_qualifier', 'tax_inclusive', '011', 'E1EDS01-SUMID. Documented: LIV inbound, 011 = invoiced (gross) value', 'both'),
  ('not_carried', 'allowance_charge', 'reject', 'Document-level allowances and charges. The documented LIV inbound reads no E1EDK05, so the lines would not add up to the net total. reject or accept', 'out'),
  ('not_carried', 'payee', 'reject', 'A payee other than the seller (factoring). The documented LIV inbound reads none: SAP would pay the vendor. reject or accept', 'out'),
  ('not_carried', 'prepaid', 'reject', 'A prepaid amount. SAP would post and pay the gross amount. reject or accept', 'out'),
  ('not_carried', 'rounding', 'reject', 'A rounding amount: payable differs from gross. reject or accept', 'out'),
  ('not_carried', 'payable', 'reject', 'An amount due that gross, prepaid and rounding do not explain (third-party payments). reject or accept', 'out'),
  ('not_carried', 'reader_warning', 'reject', 'A warning of read_invoice: a value it could not take over, or a doubtful file. reject or accept', 'out'),
  ('not_carried', 'negative_amount', 'reject', 'A negative gross or line amount. Undocumented for the LIV inbound; a credit belongs in a credit memo. reject or accept', 'out'),
  ('not_carried', 'payment_terms', 'reject', 'Payment terms as text without a due date. SAP would take the vendor''s terms. reject or accept', 'out'),
  ('not_carried', 'cash_discount', 'reject', 'A cash discount that is only text, has a basis amount of its own, is the third or ends after the due date. SAP would pay without it. reject or accept', 'out'),
  ('not_carried', 'due_date', 'reject', 'A due date on or before the issue date. SAP may read 0 net days as no terms and take the vendor''s. reject, or accept to write 0 days', 'out'),
  ('not_carried', 'seller_collects', 'reject', 'Direct debit or card payment (UNCL 4461 48, 49, 54, 55, 59): the seller collects the amount and SAP would pay it again. reject or accept', 'out'),
  ('tax_code', '*', '', 'E1EDK04/E1EDP04-MWSKZ, source <category>/<rate>. Choice: empty, SAP derives the tax code from the rate (assumption)', 'out'),
  ('unit', 'C62', 'PCE', 'E1EDP01-MENEE. UN/ECE Rec 20 C62 (one) -> PCE. Assumption: PCE is the ISO code of the SAP piece unit (check T006/T006I)', 'out'),
  ('unit', 'H87', 'PCE', 'E1EDP01-MENEE. UN/ECE Rec 20 H87 (piece) -> PCE. Assumption as for C62', 'both'),
  ('currency', '*', '*', 'E1EDK01-CURCY. Choice: ISO 4217 passes through', 'both'),
  ('country', '*', '*', 'E1EDKA1-LAND1. Choice: ISO 3166 alpha-2 passes through', 'both')
) t(kind, source, target, note, direction)
)SQL";

// The mapping of both directions (ADR 0011 decision 3), after the checks every row must pass: one row per side
// ('out' = invoice -> INVOIC02, 'in' = INVOIC02 -> invoice) with the caller's rows over the shipped ones. With an
// overlay a typo would silently mean "the default", so anything unknown stops the query, whichever side reads it.
// - direction: 'both', 'out' or 'in'. A row without one (no column, NULL, empty) takes the direction of the shipped
//   row with the same (kind, source), else 'out' ('in' for the read-only kinds condition, text_id, payment_means):
//   every mapping written before the column existed keeps its meaning.
// - Overlay per side, by that side's key: on the 'out' side (kind, source); on the 'in' side the SAP code
//   (kind, target), except for the kinds keyed by the code itself (condition, text_id, payment_means,
//   po_item_rule), where it is (kind, source). An 'in' row never removes an 'out' row, nor the other way round.
// - Uniqueness is each side's own business: the forward's in __erpl_edi_invoic02_content, the reverse's in
//   __erpl_edi_invoic02_reverse_mapping. Only two rows of one (kind, source) on the 'out' side stop here.
const char *MAPPING_SQL = R"SQL(
WITH
__erpl_edi_dm AS MATERIALIZED (SELECT kind, source, target, direction FROM invoic02_default_mapping()),
__erpl_edi_m0 AS (SELECT CAST(kind AS VARCHAR) AS kind, CAST(source AS VARCHAR) AS source, CAST(target AS VARCHAR) AS target,
              nullif(lower(trim(CAST(direction AS VARCHAR))), '') AS direction
       FROM (SELECT * FROM query(__erpl_edi_relation_sql(mapping, 'mapping'))
             UNION ALL BY NAME
             SELECT NULL::VARCHAR AS kind, NULL::VARCHAR AS source, NULL::VARCHAR AS target, NULL::VARCHAR AS direction
             WHERE false)),
__erpl_edi_m1 AS (SELECT m0.*, coalesce(m0.direction, dm.direction,
                             CASE WHEN m0.kind IN ('condition', 'text_id', 'payment_means') THEN 'in' ELSE 'out' END) AS dir
       FROM __erpl_edi_m0 AS m0 LEFT JOIN __erpl_edi_dm AS dm ON dm.kind = m0.kind AND dm.source = m0.source
       WHERE (m0.kind = '' AND m0.source = '' AND m0.target = '') IS NOT TRUE),
__erpl_edi_m1n AS (SELECT *, count(*) OVER (PARTITION BY kind, source, dir IN ('both', 'out')) AS n FROM __erpl_edi_m1 AS m1),
__erpl_edi_cls AS (SELECT kind AS ckind, list(source ORDER BY source) AS sources FROM __erpl_edi_dm AS dm
        WHERE ends_with(kind, '_qualifier') OR kind IN ('partner_role', 'not_carried') GROUP BY kind),
__erpl_edi_m2 AS MATERIALIZED (SELECT m1n.*, CASE
         WHEN coalesce(kind, '') = '' THEN 'a row has no kind; a mapping needs the columns kind, source and target'
         WHEN kind NOT IN (SELECT kind FROM __erpl_edi_dm AS dm)
              AND kind NOT IN ('vendor', 'buyer_partner', 'po_number', 'po_item', 'condition', 'text_id', 'payment_means')
           THEN 'unknown kind ''' || kind || ''' (kinds: ' || (SELECT string_agg(DISTINCT k, ', ' ORDER BY k) FROM
                (SELECT kind AS k FROM __erpl_edi_dm AS dm UNION ALL SELECT unnest(['vendor', 'buyer_partner', 'po_number', 'po_item',
                                                                   'condition', 'text_id', 'payment_means']))) || ')'
         WHEN coalesce(source, '') = '' THEN 'a ' || kind || ' row has no source'
         WHEN dir NOT IN ('both', 'out', 'in')
           THEN kind || ' ''' || source || ''' has the direction ''' || dir || ''' (directions: both, out, in; none '
                || 'takes the shipped row''s) [mapping.invalid]'
         WHEN n > 1 AND dir IN ('both', 'out') THEN kind || ' ''' || source || ''' has ' || n || ' targets'
         WHEN target IS NULL THEN kind || ' ''' || source || ''' has a NULL target; an empty one ('''') writes nothing'
         WHEN cls.sources IS NOT NULL AND NOT list_contains(cls.sources, source)
           THEN kind || ' has no source ''' || source || ''' (sources: ' || array_to_string(cls.sources, ', ') || ')'
         WHEN kind IN ('condition', 'text_id', 'payment_means') AND dir <> 'in'
           THEN kind || ' ''' || source || ''' has the direction ''' || dir || ''', but ' || kind
                || ' rows are only read: direction in [mapping.invalid]'
         WHEN kind = 'not_carried' AND dir <> 'out'
           THEN 'not_carried ''' || source || ''' has the direction ''' || dir || ''', but not_carried rows are only '
                || 'written: direction out [mapping.invalid]'
         WHEN kind = 'po_number' AND NOT contains(source, '|')
           THEN 'po_number ''' || source || ''' is not <vendor>|<order reference> (* for any)'
         WHEN target = '' AND kind IN ('document_type', 'currency', 'po_item_rule')
           THEN kind || ' ''' || source || ''' has an empty target, and SAP needs this value'
         WHEN kind = 'condition' AND NOT regexp_full_match(target, '(charge|allowance):[0-9A-Z]{1,3}|skip')
           THEN 'condition ''' || source || ''' has the target ''' || target || '''; use charge:<UNCL 7161 code>, '
                || 'allowance:<UNCL 5189 code> or skip (a subtotal) [mapping.invalid]'
         WHEN kind = 'text_id' AND NOT regexp_full_match(target, '[A-Z]{3}|\*')
           THEN 'text_id ''' || source || ''' has the target ''' || target || '''; use a UNCL 4451 subject code '
                || '(AAI, SUR, ...) or * for a note without one [mapping.invalid]'
         WHEN kind = 'payment_means' AND source <> '*'
           THEN 'payment_means has the one source * (the accounts of E1EDK28), not ''' || source || ''' [mapping.invalid]'
         WHEN kind = 'payment_means' AND NOT regexp_full_match(target, '[0-9]{1,2}|ZZZ')
           THEN 'payment_means ''*'' has the target ''' || target || '''; use a UNCL 4461 code (58 SEPA credit '
                || 'transfer, 30 credit transfer, ...) [mapping.invalid]'
         END AS why
       FROM __erpl_edi_m1n AS m1n LEFT JOIN __erpl_edi_cls AS cls ON cls.ckind = m1n.kind),
-- every row is checked, whichever side the caller reads: an aggregate over all rows, not a filter a side could skip
__erpl_edi_chk AS (SELECT max(CASE WHEN why IS NOT NULL
                        THEN CAST(error('mapping ' || coalesce(mapping, 'invoic02_default_mapping()') || ': ' || why) AS VARCHAR)
                   END) AS bad FROM __erpl_edi_m2 AS m2),
__erpl_edi_m3 AS MATERIALIZED (SELECT kind, source, target, dir FROM __erpl_edi_m2 AS m2 WHERE (SELECT bad FROM __erpl_edi_chk AS chk) IS NULL),
__erpl_edi_rk AS (SELECT kind, source, target, dir,
              CASE WHEN kind IN ('condition', 'text_id', 'payment_means', 'po_item_rule') THEN source ELSE target END AS rkey
       FROM __erpl_edi_m3 AS m3),
__erpl_edi_drk AS (SELECT kind, source, target, direction,
               CASE WHEN kind IN ('condition', 'text_id', 'payment_means', 'po_item_rule') THEN source ELSE target END AS rkey
        FROM __erpl_edi_dm AS dm)
SELECT 'out' AS side, kind, source, target, dir AS direction, false AS shipped FROM __erpl_edi_m3 AS m3 WHERE dir IN ('both', 'out')
UNION ALL
SELECT 'out', kind, source, target, direction, true FROM __erpl_edi_dm AS dm
WHERE direction IN ('both', 'out')
  AND NOT EXISTS (SELECT 1 FROM __erpl_edi_m3 AS m3 WHERE m3.dir IN ('both', 'out') AND m3.kind = dm.kind AND m3.source = dm.source)
UNION ALL
SELECT 'in', kind, source, target, dir, false FROM __erpl_edi_rk AS rk WHERE dir IN ('both', 'in')
UNION ALL
SELECT 'in', kind, source, target, direction, true FROM __erpl_edi_drk AS drk
WHERE direction IN ('both', 'in')
  AND NOT EXISTS (SELECT 1 FROM __erpl_edi_rk AS rk WHERE rk.dir IN ('both', 'in') AND rk.kind = drk.kind AND rk.rkey = drk.rkey)
)SQL";

// The reverse side of the mapping (INVOIC02 -> invoice), for the reverse to look codes up in: one row per row it
// can invert, oriented as ADR 0011 decision 3 says. Left out, because it cannot be inverted: an empty target
// (writes nothing) and a * source of a concept -> code kind (a fallback for any value).
// - Closed kinds (*_qualifier, partner_role, document_type) and the code-keyed kinds (condition, text_id,
//   payment_means, po_item_rule): two rows with one reverse key stop the query with mapping.ambiguous. A call that
//   only writes never reads this macro, so it never checks it.
// - Open kinds (unit, tax_code, po_number): a code that inverts to two rows gives those rows the code
//   mapping.ambiguous and the message; the reverse leaves that value NULL with a warning. A po_number target of *
//   (the identity) is no code.
// - Parties (vendor, buyer_partner): the rows of one PARTN merge, each gives an identifier; two that fill one
//   field (VAT: -> vat_id, TAX: -> tax_number, LEGAL: -> legal_id) are mapping.ambiguous on those rows.
const char *REVERSE_MAPPING_SQL = R"SQL(
WITH
__erpl_edi_r AS MATERIALIZED (
  SELECT kind, source, target, direction,
         CASE WHEN kind IN ('condition', 'text_id', 'payment_means', 'po_item_rule') THEN source ELSE target END AS rkey,
         CASE WHEN kind IN ('condition', 'text_id', 'payment_means', 'po_item_rule') THEN 'code'
              WHEN ends_with(kind, '_qualifier') OR kind IN ('partner_role', 'document_type') THEN 'closed'
              WHEN kind IN ('unit', 'tax_code', 'po_number') THEN 'open'
              WHEN kind IN ('vendor', 'buyer_partner') THEN 'party' ELSE 'identity' END AS orient,
         CASE WHEN kind IN ('vendor', 'buyer_partner')
              THEN CASE split_part(source, ':', 1) WHEN 'VAT' THEN 'vat_id' WHEN 'TAX' THEN 'tax_number'
                                                   WHEN 'LEGAL' THEN 'legal_id' END END AS pfield
  FROM __erpl_edi_invoic02_mapping(mapping)
  WHERE side = 'in'
    AND (kind IN ('condition', 'text_id', 'payment_means', 'po_item_rule') OR (target <> '' AND source <> '*'))),
-- the rows one reverse key (one SAP code; for a party one PARTN and field) inverts to, where that is more than one
__erpl_edi_grp AS (SELECT kind, rkey, pfield, any_value(orient) AS orient,
               list(CASE WHEN orient = 'code' THEN target ELSE source END
                    ORDER BY CASE WHEN orient = 'code' THEN target ELSE source END) AS l
        FROM __erpl_edi_r AS r
        WHERE orient <> 'identity' AND NOT (kind = 'po_number' AND rkey = '*') AND (orient <> 'party' OR pfield IS NOT NULL)
        GROUP BY kind, rkey, pfield HAVING count(*) > 1),
__erpl_edi_msg AS (SELECT *, 'mapping ' || coalesce(mapping, 'invoic02_default_mapping()') || ': ' || kind || ' ''' || rkey || ''' '
                  || CASE WHEN orient = 'code' THEN 'reads as ' ELSE 'inverts to ' END
                  || array_to_string(l[1:len(l) - 1], ', ') || ' and ' || l[len(l)]
                  || CASE WHEN orient = 'party' THEN ', each a ' || pfield ELSE '' END
                  || CASE WHEN orient = 'code' THEN '; keep one of them' ELSE '; mark one of them ''out''' END AS message
        FROM __erpl_edi_grp AS grp),
__erpl_edi_chk AS (SELECT max(CASE WHEN orient IN ('closed', 'code') THEN CAST(error(message || ' [mapping.ambiguous]') AS VARCHAR) END) AS bad
        FROM __erpl_edi_msg AS msg)
SELECT r.kind, r.source, r.target, r.direction,
       CASE WHEN msg.message IS NOT NULL THEN 'mapping.ambiguous' END AS code, msg.message
FROM __erpl_edi_r AS r LEFT JOIN __erpl_edi_msg AS msg ON msg.kind = r.kind AND msg.rkey = r.rkey AND msg.pfield IS NOT DISTINCT FROM r.pfield
WHERE (SELECT bad FROM __erpl_edi_chk AS chk) IS NULL
)SQL";

// The dictionary-free half: one row per segment field the mapping will write.
const std::string &FieldsSql() {
	static const std::string sql =
	    std::string(R"SQL(
WITH
-- the forward side of the mapping (direction both or out), checked and overlaid by __erpl_edi_invoic02_mapping
__erpl_edi_eff AS (SELECT kind, source, target FROM __erpl_edi_invoic02_mapping(mapping) WHERE side = 'out'),
-- one segment per qualifier: two sources must not share one
__erpl_edi_rows AS MATERIALIZED (SELECT kind, source, target FROM (SELECT *, count(*) OVER (PARTITION BY kind, target) AS same FROM __erpl_edi_eff AS eff)
       WHERE CASE WHEN same > 1 AND target <> ''
                       AND kind IN ('partner_role', 'reference_qualifier', 'date_qualifier', 'payment_term_qualifier', 'item_id_qualifier',
                                'item_reference_qualifier', 'line_amount_qualifier', 'summary_qualifier')
                  THEN CAST(error('mapping ' || coalesce(mapping, 'invoic02_default_mapping()') || ': ' || kind || ' maps ' || same
                                  || ' sources to ''' || target || '''; each needs a qualifier of its own') AS BOOLEAN)
                  ELSE true END),
-- the kinds that grow with the customer (partners, purchase orders) are joined per invoice: an invoice carries
-- the few rows it can need, never the whole table. The others are one small map.
__erpl_edi_mp AS (SELECT map_from_entries(list({'key': kind || chr(31) || source, 'value': target})) AS __small
       FROM __erpl_edi_rows AS rows WHERE kind NOT IN ('vendor', 'buyer_partner', 'po_number', 'po_item', 'po_item_rule')),
__erpl_edi_big AS (SELECT * FROM __erpl_edi_rows AS rows WHERE kind IN ('vendor', 'buyer_partner', 'po_number', 'po_item', 'po_item_rule')),
-- every column of read_invoice, also when the caller's relation lacks some (status, warnings, filename, ...)
__erpl_edi_i1 AS (SELECT * FROM query(__erpl_edi_relation_sql(invoices, 'invoices'))
       UNION ALL BY NAME
       SELECT * FROM read_invoice([]::VARCHAR[], allow_empty := true)),
-- hash(i1) makes the numbering the same in every call over the same rows, also without file names
__erpl_edi_d0 AS MATERIALIZED (SELECT row_number() OVER (ORDER BY i1.filename, i1.document_index, i1.number, hash(i1)) AS document_key, i1.*
                    FROM __erpl_edi_i1 AS i1),
__erpl_edi_ol AS (SELECT document_key, l.purchase_order_line_reference AS ref
       FROM (SELECT document_key, unnest(lines) AS l FROM __erpl_edi_d0 AS d0) WHERE l.purchase_order_line_reference IS NOT NULL),
__erpl_edi_lo AS (SELECT DISTINCT document_key, l.purchase_order_reference AS ref
       FROM (SELECT document_key, unnest(lines) AS l FROM __erpl_edi_d0 AS d0) WHERE l.purchase_order_reference IS NOT NULL),
__erpl_edi_h1 AS MATERIALIZED (
  SELECT DISTINCT k.document_key, big.kind, big.source, big.target
  FROM (SELECT document_key, 'vendor' AS kind, unnest(__erpl_edi_party_keys(seller) || ['*']) AS source FROM __erpl_edi_d0 AS d0
        UNION ALL
        SELECT document_key, 'buyer_partner', unnest(__erpl_edi_party_keys(buyer) || ['*']) FROM __erpl_edi_d0 AS d0
        UNION ALL
        SELECT document_key, 'po_item', ref FROM __erpl_edi_ol AS ol) k
  JOIN __erpl_edi_big AS big ON big.kind = k.kind AND big.source = k.source),
__erpl_edi_vc AS (SELECT document_key, '' AS vendor FROM __erpl_edi_d0 AS d0
       UNION SELECT document_key, '*' FROM __erpl_edi_d0 AS d0
       UNION SELECT document_key, target FROM __erpl_edi_h1 AS h1 WHERE kind = 'vendor'),
__erpl_edi_rf AS (SELECT document_key, '*' AS ref FROM __erpl_edi_d0 AS d0
       UNION SELECT document_key, purchase_order_reference FROM __erpl_edi_d0 AS d0 WHERE purchase_order_reference IS NOT NULL
       UNION SELECT document_key, ref FROM __erpl_edi_lo AS lo
       UNION SELECT document_key, regexp_extract(ref, '^(.+)\.[0-9]{1,6}$', 1) FROM __erpl_edi_ol AS ol),
__erpl_edi_h2 AS (SELECT DISTINCT k.document_key, big.kind, big.source, big.target
       FROM (SELECT document_key, 'po_item_rule' AS kind, vendor AS source FROM __erpl_edi_vc AS vc
             UNION ALL
             SELECT vc.document_key, 'po_number', vc.vendor || '|' || rf.ref FROM __erpl_edi_vc AS vc JOIN __erpl_edi_rf AS rf ON rf.document_key = vc.document_key) k
       JOIN __erpl_edi_big AS big ON big.kind = k.kind AND big.source = k.source),
__erpl_edi_own AS (SELECT document_key, map_from_entries(list({'key': kind || chr(31) || source, 'value': target})) AS __own
        FROM (SELECT * FROM __erpl_edi_h1 AS h1 UNION ALL SELECT * FROM __erpl_edi_h2 AS h2) GROUP BY document_key),
__erpl_edi_d AS MATERIALIZED (
  SELECT d0.*, CASE WHEN own.__own IS NULL THEN mp.__small ELSE map_concat(mp.__small, own.__own) END AS __mp,
         coalesce(mapping, 'invoic02_default_mapping()') AS __mname,
         CASE WHEN d0.error IS NOT NULL THEN 'invoice.unreadable'
              WHEN d0.status = 'unmapped' THEN 'invoice.unmapped'
              WHEN d0.status IN ('not_an_invoice', 'unrecognised') THEN 'invoice.not_an_invoice' END AS __not
  FROM __erpl_edi_d0 AS d0 CROSS JOIN __erpl_edi_mp AS mp LEFT JOIN __erpl_edi_own AS own ON own.document_key = d0.document_key),
__erpl_edi_inv AS MATERIALIZED (SELECT * FROM __erpl_edi_d AS d WHERE __not IS NULL),
__erpl_edi_ok AS (SELECT *,
             -- the PO item rules of this vendor, else of '*': a comma-separated list such as 'as_is,po_dot_item'
             string_split(replace(__rule_text, ' ', ''), ',') AS __rules
       FROM (SELECT *, coalesce(__erpl_edi_lookup(__mp, 'po_item_rule', __vendor), '') AS __rule_text
             FROM (SELECT *, coalesce(__erpl_edi_party_lookup(__mp, 'vendor', __erpl_edi_party_keys(seller)), '') AS __vendor
                   FROM __erpl_edi_inv AS inv WHERE number IS NOT NULL))),
-- payment terms: SAP counts days from the baseline date, so the IDoc carries the issue date (024) and the days up to
-- the due date (BT-9). Cash discounts come only from the structured text of XRechnung (BR-DE-18), one
-- #SKONTO#TAGE=n#PROZENT=p# per line, where 0.00 % means net days; a discount in free text is never guessed.
__erpl_edi_pt0 AS (SELECT document_key, __mp, __mname, issue_date, due_date, payment, trim(coalesce(payment.terms, ''), chr(10) || chr(13) || chr(9) || ' ') AS __text,
               coalesce(__erpl_edi_lookup(__mp, 'document_type', type_code), '') = 'CRME' AS __credit,
               regexp_extract_all(__text, '#SKONTO#TAGE=[0-9]{1,3}#PROZENT=[0-9]{1,2}\.[0-9]{2}#(?:BASISBETRAG=[-0-9.]+#)?') AS __sk
        FROM __erpl_edi_ok AS ok),
__erpl_edi_pt1 AS (SELECT *, list_transform(__sk, lambda s: {'days': regexp_extract(s, 'TAGE=([0-9]+)', 1)::INTEGER,
                                                  'pct': regexp_extract(s, 'PROZENT=([0-9.]+)', 1)::DECIMAL(5,2),
                                                  'basis': contains(s, 'BASISBETRAG')}) AS __all,
               trim(regexp_replace(__text, '#(SKONTO#TAGE=[0-9]{1,3}#PROZENT=[0-9]{1,2}\.[0-9]{2}|VERZUG#TAGE=[0-9]+#PROZENT=[0-9.]+)#(BASISBETRAG=[-0-9.]+#)?', '', 'g'),
                    chr(10) || chr(13) || chr(9) || ' ') AS __rest FROM __erpl_edi_pt0 AS pt0),
__erpl_edi_pt AS (SELECT *, coalesce(due_date - issue_date, list_max(list_transform(list_filter(__all, lambda s: s.pct = 0), lambda s: s.days))) AS __net,
              -- a discount needs its own days within the net days; one with its own basis amount cannot be written
              list_sort(list_filter(__all, lambda s: s.pct > 0 AND NOT s.basis
                                    AND s.days <= coalesce(due_date - issue_date, list_max(list_transform(list_filter(__all, lambda z: z.pct = 0), lambda z: z.days))))) AS __disc,
              regexp_matches(__rest, '(?i)%|skonto|prozent|percent|pour ?cent|escompte|discount')
                OR len(list_filter(__all, lambda s: s.pct > 0)) > 2
                OR len(list_filter(__all, lambda s: s.pct > 0 AND (s.basis OR s.days > __net))) > 0 AS __lost,
              replace(replace(__text, chr(13), ''), chr(10), ' ') AS __line FROM __erpl_edi_pt1 AS pt1),
-- what SAP's documented invoice inbound does not read from an INVOIC02: a rejection unless the mapping's
-- not_carried row for it says accept. Another target is a rejection too.
__erpl_edi_nc0 AS (SELECT document_key, __mp, __mname, totals,
               coalesce(list_sum(list_transform(list_filter(allowances_charges, lambda a: NOT a.is_charge), lambda a: a.amount)), 0) AS __allow,
               coalesce(list_sum(list_transform(list_filter(allowances_charges, lambda a: a.is_charge), lambda a: a.amount)), 0) AS __charge,
               len(coalesce(list_filter(allowances_charges, lambda a: a.amount <> 0), [])) > 0 AS __has_ac,
               seller.name AS __seller,
               CASE WHEN payee IS NOT NULL THEN coalesce(payee.name, nullif(array_to_string(__erpl_edi_party_keys(payee), ', '), ''), '?') END AS __payee,
               coalesce(list_filter(lines, lambda l: l.parent_line_id IS NULL), []) AS __top FROM __erpl_edi_ok AS ok),
__erpl_edi_nc1 AS (SELECT *, list_sum(list_transform(__top, lambda l: l.net_amount)) AS __sum,
               len(list_filter(__top, lambda l: l.net_amount < 0 OR l.quantity < 0)) AS __neg FROM __erpl_edi_nc0 AS nc0),
__erpl_edi_nc AS (SELECT document_key, __mp, __mname, x.k AS k, x.what || ': not taken over by SAP''s INVOIC02 invoice inbound' AS what, x.what AS content
       FROM __erpl_edi_nc1 AS nc1, UNNEST([
         {'k': 'allowance_charge', 'is': __has_ac,
          'what': 'document-level allowances ' || __erpl_edi_num(__allow) || ' and charges ' || __erpl_edi_num(__charge)},
         {'k': 'payee', 'is': __payee IS NOT NULL AND __payee IS DISTINCT FROM __seller,
          'what': 'payee ''' || __payee || ''' other than the seller ''' || coalesce(__seller, '') || ''''},
         {'k': 'prepaid', 'is': totals.prepaid <> 0,
          'what': 'prepaid amount ' || __erpl_edi_num(totals.prepaid) || ' (payable ' || coalesce(__erpl_edi_num(totals.payable), '?')
                  || ', gross ' || coalesce(__erpl_edi_num(totals.tax_inclusive), '?') || ')'},
         {'k': 'rounding', 'is': totals.rounding <> 0,
          'what': 'rounding amount ' || __erpl_edi_num(totals.rounding) || ' (payable ' || coalesce(__erpl_edi_num(totals.payable), '?')
                  || ', gross ' || coalesce(__erpl_edi_num(totals.tax_inclusive), '?') || ')'},
         {'k': 'payable', 'is': totals.payable <> totals.tax_inclusive - coalesce(totals.prepaid, 0) + coalesce(totals.rounding, 0),
          'what': 'amount due ' || __erpl_edi_num(totals.payable) || ' (gross ' || __erpl_edi_num(totals.tax_inclusive) || ', prepaid '
)SQL")
	    + R"SQL(                  || coalesce(__erpl_edi_num(totals.prepaid), '0') || ', rounding ' || coalesce(__erpl_edi_num(totals.rounding), '0') || ')'},
         {'k': 'negative_amount', 'is': totals.tax_inclusive < 0 OR __neg > 0,
          'what': 'negative amounts (gross ' || coalesce(__erpl_edi_num(totals.tax_inclusive), '?') || ', ' || __neg || ' of '
                  || len(__top) || ' lines)'}]) AS t(x)
       WHERE x."is"
       UNION ALL
       SELECT document_key, __mp, __mname, x.k, x.what || ': ' || x.why, x.what
       FROM __erpl_edi_pt AS pt, UNNEST([
         {'k': 'payment_terms', 'is': __text <> '' AND __net IS NULL,
          'what': 'payment terms ''' || __line || ''' without a due date', 'why': 'SAP would take the vendor''s terms'},
         {'k': 'cash_discount', 'is': __lost, 'what': 'cash discount in the payment terms ''' || __line || '''',
          'why': 'not in the form #SKONTO#TAGE=..#PROZENT=..# that can be written'},
         {'k': 'due_date', 'is': due_date <= issue_date,
          'what': 'due date ' || due_date || ' is not after the issue date ' || issue_date,
          'why': 'SAP may read 0 net days as no terms and take the vendor''s'},
         {'k': 'seller_collects', 'is': payment.means_code IN ('48', '49', '54', '55', '59'),
          'what': 'the seller collects the amount (payment means ' || payment.means_code || ')', 'why': 'SAP would pay it again'}]) AS t(x)
       WHERE x."is" AND NOT __credit
       UNION ALL
       -- map.missing is the invoice.incomplete below, with or without this row
       SELECT document_key, __mp, __mname, 'reader_warning', 'the reader warned' || coalesce(' at ' || w.location, '') || ': '
              || w.message || ' [' || w.rule || ']' AS what, what
       FROM (SELECT document_key, __mp, __mname, unnest(warnings) AS w FROM __erpl_edi_inv AS inv)
       WHERE w.rule <> 'map.missing' AND CAST(w.severity AS VARCHAR) <> 'info'),
__erpl_edi_whole AS (
  SELECT document_key, CASE WHEN t IN ('accept', 'reject') THEN 'invoice.not_carried' ELSE 'mapping.invalid' END AS code,
         'not_carried' AS kind, k AS source,
         what || '; mapping ' || __mname || ' has not_carried ''' || k || ''' = ''' || t || ''''
         || CASE WHEN t = 'reject' THEN '' ELSE ' (use reject or accept)' END AS rejection
  FROM (SELECT *, __erpl_edi_lookup(__mp, 'not_carried', k) AS t FROM __erpl_edi_nc AS nc) WHERE t IS DISTINCT FROM 'accept'
  UNION ALL
  SELECT document_key, 'invoice.incomplete', NULL, NULL, 'the invoice has no ' || m
  FROM (SELECT document_key, unnest([
          CASE WHEN number IS NULL THEN 'number (BT-1)' END, CASE WHEN issue_date IS NULL THEN 'issue date (BT-2)' END,
          CASE WHEN type_code IS NULL THEN 'document type (BT-3)' END, CASE WHEN currency IS NULL THEN 'currency (BT-5)' END,
          CASE WHEN seller IS NULL THEN 'seller (BG-4)' END, CASE WHEN buyer IS NULL THEN 'buyer (BG-7)' END,
          CASE WHEN totals.tax_exclusive IS NULL THEN 'net total (BT-109)' END,
          CASE WHEN totals.tax_inclusive IS NULL THEN 'gross total (BT-112)' END,
          CASE WHEN totals.payable IS NULL THEN 'amount due (BT-115)' END]) AS m FROM __erpl_edi_inv AS inv) WHERE m IS NOT NULL
  UNION ALL
  SELECT document_key, 'invoice.no_lines', NULL, NULL, 'the invoice has no lines; an invoice item of INVOIC02 needs one'
  FROM __erpl_edi_nc1 AS nc1 WHERE len(__top) = 0
  UNION ALL
  SELECT document_key, 'invoice.lines_total', NULL, NULL, 'the lines add up to ' || __erpl_edi_num(__sum)
         || ', the invoice''s line total is ' || __erpl_edi_num(totals.line_net)
  FROM __erpl_edi_nc1 AS nc1 WHERE len(__top) > 0 AND __sum <> totals.line_net
  UNION ALL
  SELECT document_key, __not, NULL, NULL, CASE __not
           WHEN 'invoice.unreadable' THEN 'read error: ' || error.message || ' [' || error.rule || ']'
           WHEN 'invoice.unmapped' THEN coalesce(warnings[1].message, 'this format is not mapped yet')
           ELSE 'not an invoice' || coalesce(': ' || list_filter(warnings, lambda w: w.rule = 'read.not_an_invoice')[1].message, '') END
  FROM __erpl_edi_d AS d WHERE __not IS NOT NULL),
-- what the IDoc leaves out: accepted not_carried content, and content that is no reason to reject
__erpl_edi_oml AS (SELECT document_key, unnest(lines) AS l, generate_subscripts(lines, 1) AS n FROM __erpl_edi_ok AS ok),
__erpl_edi_om AS (SELECT document_key, NULL::BIGINT AS line, k AS kind, content FROM __erpl_edi_nc AS nc WHERE __erpl_edi_lookup(__mp, 'not_carried', k) = 'accept'
       UNION ALL
       SELECT pt.document_key, NULL, 'payment_terms', __line FROM __erpl_edi_pt AS pt
       WHERE (__rest <> '' OR __credit AND __text <> '') AND NOT EXISTS (SELECT 1 FROM __erpl_edi_nc AS nc WHERE nc.document_key = pt.document_key AND nc.k IN ('payment_terms', 'cash_discount'))
       UNION ALL
       SELECT document_key, NULL, x.k, x.v
       FROM __erpl_edi_ok AS ok, UNNEST([
         {'k': 'payment_reference', 'v': payment.reference},
         {'k': 'payment_mandate', 'v': payment.mandate.reference},
         {'k': 'delivery', 'v': nullif(concat_ws(', ', delivery.date::VARCHAR, delivery.party.name), '')},
         {'k': 'period', 'v': nullif(concat_ws(' to ', period_start::VARCHAR, period_end::VARCHAR), '')},
         {'k': 'tax_point', 'v': coalesce(tax_point_date::VARCHAR, tax_point_code)},
         {'k': 'tax_in_tax_currency', 'v': __erpl_edi_num(totals.tax_in_tax_currency) || coalesce(' ' || tax_currency, '')},
         {'k': 'tax_representative', 'v': tax_representative.name},
         {'k': 'buyer_reference', 'v': buyer_reference}, {'k': 'sales_order_reference', 'v': sales_order_reference},
         {'k': 'contract_reference', 'v': contract_reference}, {'k': 'project_reference', 'v': project_reference},
         {'k': 'tender_reference', 'v': tender_reference},
         {'k': 'receiving_advice_reference', 'v': receiving_advice_reference},
         {'k': 'buyer_accounting_reference', 'v': buyer_accounting_reference}, {'k': 'invoiced_object', 'v': invoiced_object.id}]) AS t(x)
       WHERE x.v IS NOT NULL
       UNION ALL
       SELECT document_key, NULL, 'bank_account', concat_ws(' ', coalesce(a.iban, a.account_number), a.bic, a.name)
       FROM (SELECT document_key, unnest(payment.accounts) AS a FROM __erpl_edi_ok AS ok)
       UNION ALL
       SELECT document_key, NULL, 'note', coalesce('#' || a.subject_code || '# ', '') || a.text FROM (SELECT document_key, unnest(notes) AS a FROM __erpl_edi_ok AS ok)
       UNION ALL
       SELECT document_key, NULL, 'preceding_invoice', concat_ws(' of ', a.number, a.issue_date::VARCHAR)
       FROM (SELECT document_key, unnest(preceding_invoices) AS a FROM __erpl_edi_ok AS ok)
       UNION ALL
       SELECT document_key, NULL, 'attachment', coalesce(a.filename, a.uri, a.id, a.description, '?') FROM (SELECT document_key, unnest(attachments) AS a FROM __erpl_edi_ok AS ok)
       UNION ALL
       SELECT document_key, NULL, 'other_party', coalesce(a.party.name, '?') || coalesce(' (' || a.role || ')', '') FROM (SELECT document_key, unnest(other_parties) AS a FROM __erpl_edi_ok AS ok)
       UNION ALL
       SELECT document_key, n, 'sub_line', coalesce(l.id, '?') || coalesce(' ' || l.item.name, '') FROM __erpl_edi_oml AS oml WHERE l.parent_line_id IS NOT NULL
       UNION ALL
       SELECT document_key, n, 'note', coalesce('#' || a.subject_code || '# ', '') || a.text FROM (SELECT document_key, n, unnest(l.notes) AS a FROM __erpl_edi_oml AS oml)
       UNION ALL
       SELECT document_key, n, x.k, x.v
       FROM __erpl_edi_oml AS oml, UNNEST([
         {'k': 'standard_item_id', 'v': CASE WHEN l.item.standard_id.scheme IS DISTINCT FROM '0160'
                                             THEN coalesce(l.item.standard_id.scheme || ':', '') || l.item.standard_id.id END},
         {'k': 'buyer_accounting_reference', 'v': l.buyer_accounting_reference}, {'k': 'invoiced_object', 'v': l.invoiced_object.id},
         {'k': 'period', 'v': nullif(concat_ws(' to ', l.period_start::VARCHAR, l.period_end::VARCHAR), '')}]) AS t(x)
       WHERE x.v IS NOT NULL),
__erpl_edi_vats AS (SELECT document_key, __mp, __mname, unnest(vat_breakdown) AS v, generate_subscripts(vat_breakdown, 1) AS n
         FROM __erpl_edi_ok AS ok),
-- the PO number as the sender quotes it: the order the line names itself (a collective invoice), else the
-- header's order reference (BT-13), else the <PO> part of a
-- <PO>.<item> line reference when the vendor's rules include po_dot_item. It reaches BELNR only through po_number.
__erpl_edi_lns0 AS (SELECT document_key, __mp, __mname, __vendor, purchase_order_reference, despatch_advice_reference, __rules, __rule_text, l,
                row_number() OVER (PARTITION BY document_key ORDER BY idx) AS n,
                __erpl_edi_po_item(__mp, __rules, l.purchase_order_line_reference) AS po_item,
                CASE WHEN list_contains(__rules, 'po_dot_item')
                     THEN nullif(regexp_extract(l.purchase_order_line_reference, '^(.+)\.[0-9]{1,6}$', 1), '') END AS line_po,
                coalesce(l.purchase_order_reference, purchase_order_reference, line_po) AS quoted_po,
                -- the item belongs to another purchase order than the line itself, or else the header, names
                coalesce(l.purchase_order_reference, purchase_order_reference) AS named_po,
                named_po IS NOT NULL AND line_po IS NOT NULL AND line_po <> named_po
                  AND __erpl_edi_po_number(__mp, __vendor, line_po) IS DISTINCT FROM __erpl_edi_po_number(__mp, __vendor, named_po) AS po_conflict
         FROM (SELECT document_key, __mp, __mname, __vendor, purchase_order_reference, despatch_advice_reference, __rules, __rule_text, unnest(lines) AS l,
                      generate_subscripts(lines, 1) AS idx FROM __erpl_edi_ok AS ok)
         WHERE l.parent_line_id IS NULL),
__erpl_edi_lns AS (SELECT *, __erpl_edi_po_number(__mp, __vendor, quoted_po) AS po_number,
               __erpl_edi_po_unmapped(__mp, __vendor, quoted_po, __mname) AS po_reason FROM __erpl_edi_lns0 AS lns0),
__erpl_edi_seg AS (
  SELECT document_key, 'E1EDK01' AS segnam, '' AS qualifier, false AS qualified, 1::BIGINT AS seg_index,
         NULL::BIGINT AS parent_index,
         [__erpl_edi_mfld('CURCY', __mp, 'currency', currency, __mname),
          __erpl_edi_mfld('BSART', __mp, 'document_type', type_code, __mname),
          __erpl_edi_fld('BELNR', number)] AS fields
  FROM __erpl_edi_ok AS ok
  UNION ALL
)SQL"
	    + R"SQL(  SELECT document_key, 'E1EDKA1', __erpl_edi_lookup(__mp, 'partner_role', x.role), true, 1, NULL,
         [__erpl_edi_mfld('PARVW', __mp, 'partner_role', x.role, __mname),
          __erpl_edi_gap('PARTN', __erpl_edi_party_lookup(__mp, x.kind, __erpl_edi_party_keys(x.p)),
                         __erpl_edi_party_unmapped(__mp, x.kind, __erpl_edi_party_keys(x.p), x.role, __mname),
                         'mapping.missing', x.kind, __erpl_edi_party_keys(x.p)[1]),
          __erpl_edi_fld('NAME1', x.p.name),
          __erpl_edi_fld('STRAS', x.p.address.lines[1]),
          __erpl_edi_fld('ORT01', x.p.address.city),
          __erpl_edi_fld('PSTLZ', x.p.address.postcode),
          __erpl_edi_mfld('LAND1', __mp, 'country', x.p.address.country, __mname)]
  FROM __erpl_edi_ok AS ok, UNNEST([{'role': 'seller', 'kind': 'vendor', 'p': seller},
                   {'role': 'buyer', 'kind': 'buyer_partner', 'p': buyer}]) AS t(x)
  WHERE x.p IS NOT NULL
  UNION ALL
  SELECT document_key, 'E1EDK02', __erpl_edi_lookup(__mp, 'reference_qualifier', x.k), true, 1, NULL,
         [__erpl_edi_mfld('QUALF', __mp, 'reference_qualifier', x.k, __mname),
          __erpl_edi_gap('BELNR', x.v, x.r, 'mapping.missing', 'po_number', __vendor || '|' || x.q),
          __erpl_edi_fld('DATUM', x.dt)]
  FROM __erpl_edi_ok AS ok, UNNEST([{'k': 'invoice_number', 'q': number, 'v': number, 'r': NULL::VARCHAR, 'dt': issue_date},
                   {'k': 'purchase_order_reference', 'q': purchase_order_reference,
                    'v': __erpl_edi_po_number(__mp, __vendor, purchase_order_reference),
                    'r': __erpl_edi_po_unmapped(__mp, __vendor, purchase_order_reference, __mname), 'dt': NULL::DATE}]) AS t(x)
  WHERE x.q IS NOT NULL
  UNION ALL
  SELECT document_key, 'E1EDK03', __erpl_edi_lookup(__mp, 'date_qualifier', 'issue_date'), true, 1, NULL,
         [__erpl_edi_mfld('IDDAT', __mp, 'date_qualifier', 'issue_date', __mname),
          __erpl_edi_fld('DATUM', issue_date)]
  FROM __erpl_edi_ok AS ok WHERE issue_date IS NOT NULL
  UNION ALL
  SELECT document_key, 'E1EDK03', __erpl_edi_lookup(__mp, 'date_qualifier', 'baseline_date'), true, 1, NULL,
         [__erpl_edi_mfld('IDDAT', __mp, 'date_qualifier', 'baseline_date', __mname),
          __erpl_edi_fld('DATUM', least(issue_date, due_date))]
  FROM __erpl_edi_pt AS pt WHERE issue_date IS NOT NULL AND __net IS NOT NULL
  UNION ALL
  SELECT document_key, 'E1EDK18', __erpl_edi_lookup(__mp, 'payment_term_qualifier', x.k), true, 1, NULL,
         [__erpl_edi_mfld('QUALF', __mp, 'payment_term_qualifier', x.k, __mname),
          __erpl_edi_fld('TAGE', x.days), __erpl_edi_fld('PRZNT', __erpl_edi_num(x.pct))]
  FROM __erpl_edi_pt AS pt, UNNEST([{'k': 'discount_1', 'days': __disc[1].days, 'pct': __disc[1].pct},
                   {'k': 'discount_2', 'days': __disc[2].days, 'pct': __disc[2].pct},
                   {'k': 'net', 'days': greatest(__net, 0), 'pct': NULL}]) AS t(x)
  WHERE issue_date IS NOT NULL AND __net IS NOT NULL AND x.days IS NOT NULL
  UNION ALL
  SELECT document_key, 'E1EDK04', '', false, n, NULL,
         [__erpl_edi_tax_fld(__mp, v, __mname),
          __erpl_edi_fld('MSATZ', __erpl_edi_num(v.rate)), __erpl_edi_fld('MWSBT', __erpl_edi_num(v.tax))]
  FROM __erpl_edi_vats AS vats
  UNION ALL
  SELECT document_key, 'E1EDP01', '', false, n, NULL,
         [__erpl_edi_fld('POSEX', n), __erpl_edi_fld('MENGE', __erpl_edi_num(l.quantity)),
          __erpl_edi_mfld('MENEE', __mp, 'unit', l.unit, __mname),
          __erpl_edi_fld('NETWR', __erpl_edi_num(l.net_amount)),
          __erpl_edi_fld('VPREI', __erpl_edi_num(l.price.net)),
          -- the price is per PEINH units of PMENE (BT-149/BT-150), e.g. 386.52 per 366 days
          __erpl_edi_fld('PEINH', __erpl_edi_num(l.price.base_quantity)),
          __erpl_edi_mfld('PMENE', __mp, 'unit', CASE WHEN l.price.base_quantity IS NOT NULL
                                                      THEN coalesce(l.price.base_unit, l.unit) END, __mname)]
  FROM __erpl_edi_lns AS lns
  UNION ALL
  SELECT document_key, 'E1EDP02', __erpl_edi_lookup(__mp, 'item_reference_qualifier', 'purchase_order_reference'), true, n, n,
         [__erpl_edi_mfld('QUALF', __mp, 'item_reference_qualifier', 'purchase_order_reference', __mname),
          __erpl_edi_gap('BELNR', po_number, po_reason, 'mapping.missing', 'po_number', __vendor || '|' || quoted_po),
          CASE WHEN l.purchase_order_line_reference IS NOT NULL AND list_filter(__rules, lambda r: r NOT IN ('as_is', 'po_dot_item', 'lookup')) <> []
               THEN __erpl_edi_gap('ZEILE', NULL, 'mapping ' || __mname || ' has an unknown po_item_rule ''' || __rule_text
                                   || ''' (rules: as_is, po_dot_item, lookup)', 'mapping.invalid', 'po_item_rule', __vendor)
               WHEN l.purchase_order_line_reference IS NOT NULL AND po_item IS NULL
               THEN __erpl_edi_gap('ZEILE', NULL, 'order line reference ''' || l.purchase_order_line_reference || ''' gives no PO item by the po_item_rule '''
                        || __rule_text || ''' of mapping ' || __mname || '; it needs matching against the purchase '
                        || 'order''s items (material, quantity), which reads SAP and is not done by erpl_edi',
                        'mapping.missing', 'po_item', l.purchase_order_line_reference)
               WHEN po_conflict
               THEN __erpl_edi_gap('ZEILE', NULL, 'order line reference ''' || l.purchase_order_line_reference || ''' names PO ' || line_po
                        || ', the ' || CASE WHEN l.purchase_order_reference IS NULL THEN 'invoice' ELSE 'line' END || '''s order reference is ''' || named_po || ''': the item belongs to another purchase order',
                        'invoice.po_conflict', NULL, NULL)
               ELSE __erpl_edi_fld('ZEILE', po_item) END]
  FROM __erpl_edi_lns AS lns WHERE quoted_po IS NOT NULL OR l.purchase_order_line_reference IS NOT NULL
  UNION ALL
  -- the delivery note: the line's despatch advice reference, else the invoice's (BT-16)
  SELECT document_key, 'E1EDP02', __erpl_edi_lookup(__mp, 'item_reference_qualifier', 'despatch_advice_reference'), true, n, n,
         [__erpl_edi_mfld('QUALF', __mp, 'item_reference_qualifier', 'despatch_advice_reference', __mname),
          __erpl_edi_fld('BELNR', coalesce(l.despatch_advice_reference, despatch_advice_reference))]
  FROM __erpl_edi_lns AS lns WHERE coalesce(l.despatch_advice_reference, despatch_advice_reference) IS NOT NULL
  UNION ALL
  SELECT document_key, 'E1EDP04', '', false, n, n,
         [__erpl_edi_tax_fld(__mp, l.vat, __mname),
          __erpl_edi_fld('MSATZ', __erpl_edi_num(l.vat.rate))]
  FROM __erpl_edi_lns AS lns WHERE l.vat.rate IS NOT NULL OR l.vat.category IS NOT NULL
  UNION ALL
  SELECT document_key, 'E1EDP19', __erpl_edi_lookup(__mp, 'item_id_qualifier', x.k), true, n, n,
         [__erpl_edi_mfld('QUALF', __mp, 'item_id_qualifier', x.k, __mname),
          __erpl_edi_fld('IDTNR', x.id), __erpl_edi_fld('KTEXT', x.txt)]
  FROM __erpl_edi_lns AS lns, UNNEST([{'k': 'seller_item_id', 'id': l.item.seller_item_id, 'txt': l.item.name},
                    {'k': 'buyer_item_id', 'id': l.item.buyer_item_id, 'txt': NULL::VARCHAR},
                    {'k': 'standard_item_id', 'id': CASE WHEN l.item.standard_id.scheme = '0160' THEN l.item.standard_id.id END,
                     'txt': NULL::VARCHAR}]) AS t(x)
  WHERE x.id IS NOT NULL OR x.txt IS NOT NULL
  UNION ALL
  SELECT document_key, 'E1EDP26', __erpl_edi_lookup(__mp, 'line_amount_qualifier', 'net_amount'), true, n, n,
         [__erpl_edi_mfld('QUALF', __mp, 'line_amount_qualifier', 'net_amount', __mname),
          __erpl_edi_fld('BETRG', __erpl_edi_num(l.net_amount))]
  FROM __erpl_edi_lns AS lns WHERE l.net_amount IS NOT NULL
  UNION ALL
  SELECT document_key, 'E1EDS01', __erpl_edi_lookup(__mp, 'summary_qualifier', x.k), true, 1, NULL,
         [__erpl_edi_mfld('SUMID', __mp, 'summary_qualifier', x.k, __mname),
          __erpl_edi_fld('SUMME', __erpl_edi_num(x.v))]
  FROM __erpl_edi_ok AS ok, UNNEST([{'k': 'tax', 'v': totals.tax}, {'k': 'tax_exclusive', 'v': totals.tax_exclusive},
                   {'k': 'tax_inclusive', 'v': totals.tax_inclusive}]) AS t(x)
  WHERE x.v IS NOT NULL)
SELECT s.document_key, d.filename, d.document_index, d.number, s.segnam, s.qualifier, s.seg_index, s.parent_index,
       f.f AS field_name, f.v AS value, f.c AS code, f.k AS kind, f.s AS source, f.r AS rejection
FROM __erpl_edi_seg s JOIN __erpl_edi_d AS d ON d.document_key = s.document_key, UNNEST(s.fields) AS t(f)
-- an explicit empty qualifier leaves the segment out; a qualifier without a mapping (NULL) must stay visible
WHERE NOT (s.qualified AND s.qualifier IS NOT DISTINCT FROM '') AND (f.v IS NOT NULL OR f.r IS NOT NULL)
UNION ALL
SELECT w.document_key, d.filename, d.document_index, d.number, NULL, NULL, NULL, NULL, NULL, NULL, w.code, w.kind, w.source,
       w.rejection
FROM __erpl_edi_whole w JOIN __erpl_edi_d AS d ON d.document_key = w.document_key
UNION ALL
SELECT o.document_key, d.filename, d.document_index, d.number, NULL, NULL, o.line, NULL, NULL, o.content, 'invoice.omitted', o.kind,
       NULL, NULL
FROM __erpl_edi_om o JOIN __erpl_edi_d AS d ON d.document_key = o.document_key
)SQL";
	return sql;
}

// ADR 0011 decision 11, the segment-instance plan, shared by invoice_to_invoic02_fields and invoic02_fields_to_records.
// instances: a relation (fk, document_key, ik, segnam, qualifier, seg_index, parent_index), one row per segment
// instance, ik its key within the IDoc. The order comes from the structure's nr: a top-level instance sorts by its nr,
// its seg_index and the rank of its qualifier among the instances of one seg_index; a child (parent_index set) sorts
// under its parent instance by its own nr. One level of nesting: what invoice_to_invoic02 writes (E1EDP01 and its
// children). The key is a list, so no index can overflow into the next. segnum is the row number by that order per
// IDoc, psgnum its parent's segnum (0 at the top); both NULL for an instance the structure cannot place.
const char *PLAN_SQL = R"SQL(
WITH
__erpl_edi_st AS (SELECT CAST(segnam AS VARCHAR) AS __seg, CAST(nr AS BIGINT) AS __nr, nullif(CAST(parseg AS VARCHAR), '') AS __par
       FROM (SELECT * FROM query(__erpl_edi_relation_sql(structure, 'structure'))
             UNION ALL BY NAME
             SELECT NULL::VARCHAR AS segnam, NULL::BIGINT AS nr, NULL::VARCHAR AS parseg WHERE false)),
__erpl_edi_i AS (SELECT fk, document_key, ik, segnam, qualifier, CAST(seg_index AS BIGINT) AS seg_index,
             CAST(parent_index AS BIGINT) AS parent_index
      FROM query(__erpl_edi_relation_sql(instances, 'instances'))),
__erpl_edi_pl AS (SELECT i.*, s.__par,
              CASE WHEN s.__nr IS NOT NULL AND (i.parent_index IS NULL OR p.__nr IS NOT NULL) THEN
                CASE WHEN i.parent_index IS NULL THEN [s.__nr, i.seg_index, 0, dense_rank() OVER w]
                     ELSE [p.__nr, i.parent_index, s.__nr, dense_rank() OVER w] END END AS __ord
       FROM __erpl_edi_i AS i LEFT JOIN __erpl_edi_st s ON s.__seg = i.segnam LEFT JOIN __erpl_edi_st p ON p.__seg = s.__par
       WINDOW w AS (PARTITION BY i.fk, i.document_key, i.segnam, i.seg_index, i.parent_index ORDER BY i.qualifier)),
__erpl_edi_pn AS (SELECT *, CASE WHEN __ord IS NOT NULL
                      THEN row_number() OVER (PARTITION BY fk, document_key, __ord IS NULL ORDER BY __ord) END AS segnum
       FROM __erpl_edi_pl AS pl)
SELECT n.fk, n.document_key, n.ik, n.segnum,
       CASE WHEN n.segnum IS NULL THEN NULL WHEN n.parent_index IS NULL THEN 0 ELSE par.segnum END AS psgnum
FROM __erpl_edi_pn n LEFT JOIN __erpl_edi_pn par ON n.parent_index IS NOT NULL AND par.fk = n.fk AND par.document_key IS NOT DISTINCT FROM n.document_key
                          AND par.segnam = n.__par AND par.seg_index = n.parent_index
)SQL";

// ADR 0011 decision 11: the fields with the plan. With a structure every segment instance gets its segnum and psgnum,
// rejected ones included; without one both are NULL and nothing needs erpl_idoc. The plan is the order
// sap_idoc_number gave the records before (the frozen records hold it equal).
const char *PUBLIC_FIELDS_SQL = R"SQL(
WITH
__erpl_edi_c AS MATERIALIZED (SELECT *, concat_ws(chr(31), segnam, coalesce(qualifier, chr(1)), seg_index, coalesce(parent_index, -1)) AS __ik
                   FROM __erpl_edi_invoic02_content(invoices, mapping) WHERE code IS DISTINCT FROM 'invoice.omitted'),
__erpl_edi_fwd_inst AS (SELECT DISTINCT '' AS fk, document_key, __ik AS ik, segnam, qualifier, seg_index, parent_index
                        FROM __erpl_edi_c AS c WHERE segnam IS NOT NULL),
__erpl_edi_pp AS (SELECT * FROM __erpl_edi_invoic02_plan('(SELECT * FROM __erpl_edi_fwd_inst)', structure))
SELECT c.* EXCLUDE (__ik), CAST(pp.segnum AS INTEGER) AS segnum, CAST(pp.psgnum AS INTEGER) AS psgnum,
       CASE WHEN c.rejection IS NOT NULL THEN 'error' END AS severity
FROM __erpl_edi_c AS c LEFT JOIN __erpl_edi_pp AS pp ON c.segnam IS NOT NULL AND pp.document_key = c.document_key AND pp.ik = c.__ik
)SQL";

const char *OMITTED_SQL = R"SQL(
SELECT document_key, filename, document_index, number, seg_index AS line, kind, value AS content
FROM __erpl_edi_invoic02_content(invoices, mapping) WHERE code = 'invoice.omitted'
)SQL";

// Internal: the encoder's verdict on every segment instance of a fields relation of invoice_to_invoic02_fields (ADR
// 0011 decision 11). One row per rejection: the field rejections and, for invoices without one, what
// sap_idoc_encode_segment_error says about each instance (one call, the segment name from the column: erpl_idoc R2).
// Every row carries the instance's segnum and psgnum (NULL without a structure).
const char *SEGMENTS_SQL = R"SQL(
WITH
__erpl_edi_f AS (SELECT * FROM query(__erpl_edi_relation_sql(fields, 'fields'))),
__erpl_edi_dl AS (SELECT CAST(segnam AS VARCHAR) AS __s, CAST(field_name AS VARCHAR) AS __f, CAST(length AS BIGINT) AS __len
       FROM query(__erpl_edi_relation_sql(dict, 'dict'))),
__erpl_edi_inst AS (SELECT f.document_key, any_value(f.filename) AS filename, any_value(f.document_index) AS document_index,
                any_value(f.number) AS number, f.segnam, f.qualifier, f.seg_index, f.parent_index,
                any_value(f.segnum) AS segnum, any_value(f.psgnum) AS psgnum,
                map_from_entries(list({'key': f.field_name, 'value': __erpl_edi_idoc_value(f.value, dl.__len)})
                                 FILTER (WHERE f.value IS NOT NULL)) AS fv,
                string_agg(f.rejection, '; ') AS rej
         FROM __erpl_edi_f AS f LEFT JOIN __erpl_edi_dl AS dl ON dl.__s = f.segnam AND dl.__f = f.field_name
         WHERE f.segnam IS NOT NULL GROUP BY f.document_key, f.segnam, f.qualifier, f.seg_index, f.parent_index),
__erpl_edi_errs AS (SELECT *, sap_idoc_encode_segment_error(segnam, fv, dict) AS rejection FROM __erpl_edi_inst AS inst WHERE rej IS NULL)
SELECT document_key, filename, document_index, number, 'encode.value' AS code, segnam, qualifier, seg_index, parent_index,
       nullif(regexp_extract(rejection, '(E1[A-Z0-9_/]+)-([A-Z0-9_/]+):', 2), '') AS field_name, NULL::VARCHAR AS kind,
       NULL::VARCHAR AS source, rejection, segnum, psgnum
FROM __erpl_edi_errs AS errs WHERE rejection IS NOT NULL
UNION ALL
SELECT document_key, filename, document_index, number, code, segnam, qualifier, seg_index, parent_index, field_name, kind,
       source, rejection, segnum, psgnum
FROM __erpl_edi_f AS f WHERE rejection IS NOT NULL
)SQL";

// The forward's fields, computed once per call (ADR 0011 Tests 6): the macros below read them by this CTE's name.
#define ERPL_EDI_FWD_FIELDS(caller) \
	"__erpl_edi_fwd_fields AS MATERIALIZED (\n" \
	"  SELECT f.* FROM __erpl_edi_require_extension('erpl_idoc', '" caller "', min_version := '" ERPL_EDI_IDOC_MIN_VERSION "') AS __g,\n" \
	"       invoice_to_invoic02_fields(invoices, mapping := mapping, structure := structure) AS f)"

const char *REJECTIONS_SQL = "WITH " ERPL_EDI_FWD_FIELDS("invoice_to_invoic02_rejections") R"SQL(
SELECT r.document_key, r.filename, r.document_index, r.number, r.code, r.segnam, r.qualifier, r.seg_index, r.parent_index,
       r.field_name, r.kind, r.source, r.rejection, r.segnum, r.psgnum,
       __erpl_edi_invoic02_loc(r.segnum, r.segnam, r.qualifier, r.field_name) AS location
FROM __erpl_edi_invoic02_segments('(SELECT * FROM __erpl_edi_fwd_fields)', dict) AS r
)SQL";

// ADR 0011 decision 11 (F24): a fields relation back to records. One input contract:
// - required: document_key, segnam, field_name, value; optional: filename, number (ARCKEY), document_index;
// - numbering: segnum and psgnum as given, or, for an IDoc where a segnum is missing, the plan from qualifier,
//   seg_index and parent_index (as invoice_to_invoic02_fields numbers them);
// - a row without a segnam, or of the control record (EDI_DC40), is not a segment; a row with field_name NULL is a
//   segment the dictionary does not know, written back as its SDATA; a row with a rejection stops the query.
// Each segment is encoded with one sap_idoc_encode_segment call (the name from the column: erpl_idoc R2). Every error
// names its record: <file> IDoc <document_key> segnum N SEG+QUAL FIELD.
const std::string &FieldsToRecordsCoreSql() {
	static const std::string sql =
	    std::string(R"SQL(
SELECT q.document_key, q.filename, q.document_index, q.number, q.record_index, q.record_type,
       CASE WHEN q.record_type = 'C'
            THEN sap_idoc_encode_control(struct_update(__ctl.c, tabnam := coalesce(__ctl.c.tabnam, 'EDI_DC40'),
                     direct := coalesce(__ctl.c.direct, '2'), idoctyp := 'INVOIC02',
                     mestyp := coalesce(__ctl.c.mestyp, 'INVOIC'), arckey := q.number,
                     credat := replace(__ctl.c.credat, '-', ''), cretim := replace(__ctl.c.cretim, ':', '')))
            ELSE sap_idoc_encode_data_record(q.segnam, coalesce(__ctl.c.mandt, ''), 0, q.segnum, q.psgnum, q.hlevel,
                                             q.sdata) END AS raw_record
FROM -- field names as SAP writes them, in any case: MANDT is mandt. A date or timestamp fits credat and cretim,
     -- true is the X of a flag.
     (WITH __erpl_edi_kv AS (SELECT key, lower(key) AS k, json_extract_string(value, '$') AS v
                  FROM json_each(CAST(coalesce(CAST(to_json(control) AS VARCHAR), '{}') AS JSON)))
      SELECT json_transform(CAST(json_group_object(k, CASE
                 WHEN k = 'credat' AND TRY_CAST(v AS TIMESTAMP) IS NOT NULL THEN strftime(TRY_CAST(v AS TIMESTAMP), '%Y%m%d')
                 WHEN k = 'cretim' AND v LIKE '%-%' AND TRY_CAST(v AS TIMESTAMP) IS NOT NULL THEN strftime(TRY_CAST(v AS TIMESTAMP), '%H%M%S')
                 WHEN k = 'cretim' THEN split_part(v, '.', 1)
                 WHEN k IN ('test', 'exprss') AND lower(v) IN ('true', 'false') THEN CASE lower(v) WHEN 'true' THEN 'X' ELSE '' END
                 ELSE v END) AS VARCHAR),
               '{"tabnam": "VARCHAR", "mandt": "VARCHAR", "docnum": "VARCHAR", "docrel": "VARCHAR", "status": "VARCHAR", "direct": "VARCHAR", "outmod": "VARCHAR", "exprss": "VARCHAR", "test": "VARCHAR", "cimtyp": "VARCHAR", "mestyp": "VARCHAR", "mescod": "VARCHAR", "mesfct": "VARCHAR", "std": "VARCHAR", "stdvrs": "VARCHAR", "stdmes": "VARCHAR", "sndpor": "VARCHAR", "sndprt": "VARCHAR", "sndpfc": "VARCHAR", "sndprn": "VARCHAR", "sndsad": "VARCHAR", "sndlad": "VARCHAR", "rcvpor": "VARCHAR", "rcvprt": "VARCHAR", "rcvpfc": "VARCHAR", "rcvprn": "VARCHAR", "rcvsad": "VARCHAR", "rcvlad": "VARCHAR", "credat": "VARCHAR", "cretim": "VARCHAR", "refint": "VARCHAR", "refgrp": "VARCHAR", "refmes": "VARCHAR", "serial": "VARCHAR"}') AS c,
             CASE WHEN count(*) FILTER (WHERE NOT list_contains(['tabnam', 'mandt', 'docnum', 'docrel', 'status', 'direct', 'outmod', 'exprss', 'test', 'cimtyp', 'mestyp', 'mescod', 'mesfct', 'std', 'stdvrs', 'stdmes', 'sndpor', 'sndprt', 'sndpfc', 'sndprn', 'sndsad', 'sndlad', 'rcvpor', 'rcvprt', 'rcvpfc', 'rcvprn', 'rcvsad', 'rcvlad', 'credat', 'cretim', 'refint', 'refgrp', 'refmes', 'serial'], k)) > 0
                  THEN error('invoic02_fields_to_records: control has fields EDI_DC40 does not have or the macro sets (idoctyp, arckey): '
                             || string_agg(key, ', ') FILTER (WHERE NOT list_contains(['tabnam', 'mandt', 'docnum', 'docrel', 'status', 'direct', 'outmod', 'exprss', 'test', 'cimtyp', 'mestyp', 'mescod', 'mesfct', 'std', 'stdvrs', 'stdmes', 'sndpor', 'sndprt', 'sndpfc', 'sndprn', 'sndsad', 'sndlad', 'rcvpor', 'rcvprt', 'rcvpfc', 'rcvprn', 'rcvsad', 'rcvlad', 'credat', 'cretim', 'refint', 'refgrp', 'refmes', 'serial'], k)))
                  WHEN count(DISTINCT k) < count(*) THEN error('invoic02_fields_to_records: control names a field twice: ' || string_agg(key, ', '))
             END AS __cchk FROM __erpl_edi_kv AS kv) AS __ctl,
     (WITH
      __erpl_edi_i0 AS (SELECT * FROM query(__erpl_edi_relation_sql(fields, 'fields'))
             UNION ALL BY NAME
             SELECT NULL::BIGINT AS document_key, NULL::VARCHAR AS filename, NULL::BIGINT AS document_index,
                    NULL::VARCHAR AS number, NULL::BIGINT AS segnum, NULL::BIGINT AS psgnum, NULL::VARCHAR AS segnam,
                    NULL::VARCHAR AS qualifier, NULL::BIGINT AS seg_index, NULL::BIGINT AS parent_index,
                    NULL::VARCHAR AS field_name, NULL::VARCHAR AS value, NULL::VARCHAR AS rejection WHERE false),
      __erpl_edi_i1 AS MATERIALIZED (
        SELECT CAST(document_key AS BIGINT) AS document_key, coalesce(CAST(filename AS VARCHAR), '') AS fk,
               CAST(document_index AS BIGINT) AS document_index, CAST(number AS VARCHAR) AS number,
               CAST(segnum AS BIGINT) AS segnum, CAST(psgnum AS BIGINT) AS psgnum, CAST(segnam AS VARCHAR) AS segnam,
               CAST(qualifier AS VARCHAR) AS qualifier, CAST(seg_index AS BIGINT) AS seg_index,
               CAST(parent_index AS BIGINT) AS parent_index, CAST(field_name AS VARCHAR) AS field_name,
               CAST(value AS VARCHAR) AS value, CAST(rejection AS VARCHAR) AS rejection
        FROM __erpl_edi_i0 AS i0 WHERE segnam IS NOT NULL AND segnam <> 'EDI_DC40'),
      __erpl_edi_st AS (SELECT CAST(segnam AS VARCHAR) AS __seg, CAST(nr AS BIGINT) AS __nr, nullif(CAST(parseg AS VARCHAR), '') AS __par,
                    CAST(hlevel AS BIGINT) AS __hl
             FROM (SELECT * FROM query(__erpl_edi_relation_sql(structure, 'structure'))
                   UNION ALL BY NAME
                   SELECT NULL::VARCHAR AS segnam, NULL::BIGINT AS nr, NULL::VARCHAR AS parseg, NULL::BIGINT AS hlevel WHERE false)),
      __erpl_edi_dl AS (SELECT CAST(segnam AS VARCHAR) AS __s, CAST(field_name AS VARCHAR) AS __f, CAST(length AS BIGINT) AS __len
             FROM query(__erpl_edi_relation_sql(dict, 'dict'))),
      __erpl_edi_docs AS (SELECT fk, document_key, bool_and(segnum IS NOT NULL) AS given, bool_and(seg_index IS NOT NULL) AS indexed,
                      any_value(number) AS number, any_value(document_index) AS document_index
               FROM __erpl_edi_i1 AS i1 GROUP BY fk, document_key),
      __erpl_edi_i2 AS (SELECT i1.* EXCLUDE (number, document_index), docs.given,
                    CASE WHEN docs.given THEN segnam || chr(31) || segnum
                         ELSE concat_ws(chr(31), segnam, coalesce(qualifier, chr(1)), seg_index, coalesce(parent_index, -1)) END AS ik
             FROM __erpl_edi_i1 AS i1 JOIN __erpl_edi_docs AS docs ON docs.fk = i1.fk AND docs.document_key IS NOT DISTINCT FROM i1.document_key),
      -- one value per field of a segment instance; a field given twice is a problem (below), not a silent choice
      __erpl_edi_fvals AS (SELECT i2.fk, i2.document_key, i2.ik, i2.field_name, any_value(__erpl_edi_idoc_value(i2.value, dl.__len)) AS v,
                       count(*) AS n
                FROM __erpl_edi_i2 AS i2 LEFT JOIN __erpl_edi_dl AS dl ON dl.__s = i2.segnam AND dl.__f = i2.field_name
                WHERE i2.field_name IS NOT NULL AND i2.value IS NOT NULL AND i2.value <> ''
                GROUP BY i2.fk, i2.document_key, i2.ik, i2.field_name),
      __erpl_edi_fvm AS (SELECT fk, document_key, ik, map_from_entries(list({'key': field_name, 'value': v})) AS fv
              FROM __erpl_edi_fvals AS fvals GROUP BY fk, document_key, ik),
      __erpl_edi_f2r_inst AS MATERIALIZED (
        SELECT g.*, fvm.fv
        FROM (SELECT fk, document_key, ik, any_value(given) AS given, any_value(segnam) AS segnam,
                     any_value(qualifier) AS qualifier, any_value(segnum) AS segnum, any_value(psgnum) AS psgnum,
                     any_value(seg_index) AS seg_index, any_value(parent_index) AS parent_index,
                     bool_or(field_name IS NULL) AS raw, any_value(value) FILTER (WHERE field_name IS NULL) AS rawv
              FROM __erpl_edi_i2 AS i2 GROUP BY fk, document_key, ik) g
        LEFT JOIN __erpl_edi_fvm AS fvm ON fvm.fk = g.fk AND fvm.document_key IS NOT DISTINCT FROM g.document_key AND fvm.ik = g.ik),
      -- the plan, for the IDocs without a segnum on every row
      __erpl_edi_pp AS (SELECT * FROM __erpl_edi_invoic02_plan(
               '(SELECT fk, document_key, ik, segnam, qualifier, seg_index, parent_index FROM __erpl_edi_f2r_inst WHERE NOT given)',
               structure)),
      __erpl_edi_num AS (SELECT i.* REPLACE (CASE WHEN i.given THEN i.segnum ELSE pp.segnum END AS segnum,
                                  CASE WHEN i.given THEN coalesce(i.psgnum, 0) ELSE pp.psgnum END AS psgnum),
                     i.given OR pp.segnum IS NOT NULL AS planned
              FROM __erpl_edi_f2r_inst i
              LEFT JOIN __erpl_edi_pp AS pp ON NOT i.given AND pp.fk = i.fk AND pp.document_key IS NOT DISTINCT FROM i.document_key AND pp.ik = i.ik),
      -- HLEVEL from the structure; a segment it does not have (a Z segment) sits one below its parent, else on level 2
      __erpl_edi_hl AS (SELECT n.*, coalesce(s.__hl, ps.__hl + 1, 2) AS hlevel
             FROM __erpl_edi_num n LEFT JOIN __erpl_edi_st s ON s.__seg = n.segnam
                        LEFT JOIN __erpl_edi_num par ON n.psgnum > 0 AND par.fk = n.fk AND par.document_key IS NOT DISTINCT FROM n.document_key AND par.segnum = n.psgnum
                        LEFT JOIN __erpl_edi_st ps ON ps.__seg = par.segnam),
      __erpl_edi_enc AS MATERIALIZED (
        -- checked: invoice_to_invoic02 has had every instance through sap_idoc_encode_segment_error already
        SELECT *, CASE WHEN raw THEN CASE WHEN length(rawv) > 1000 THEN 'the SDATA has ' || length(rawv) || ' characters, a record holds 1000' END
                       WHEN checked THEN NULL
                       ELSE sap_idoc_encode_segment_error(segnam, coalesce(fv, MAP {}::MAP(VARCHAR, VARCHAR)), dict) END AS err
        FROM __erpl_edi_hl AS hl),
      -- every problem names its record
      __erpl_edi_prob AS (SELECT n.fk, n.document_key, n.segnum, n.segnam, n.qualifier, i2.field_name, i2.rejection AS why
               FROM __erpl_edi_i2 AS i2 JOIN __erpl_edi_num n ON n.fk = i2.fk AND n.document_key IS NOT DISTINCT FROM i2.document_key AND n.ik = i2.ik
               WHERE i2.rejection IS NOT NULL
               UNION ALL
               SELECT fk, document_key, segnum, segnam, qualifier, nullif(regexp_extract(err, '[A-Z0-9_/]+-([A-Z0-9_/]+):', 1), ''), err
               FROM __erpl_edi_enc AS enc WHERE err IS NOT NULL
               UNION ALL
               SELECT n.fk, n.document_key, n.segnum, n.segnam, n.qualifier, v.field_name, 'the field is given ' || v.n || ' times'
               FROM __erpl_edi_fvals v JOIN __erpl_edi_num n ON n.fk = v.fk AND n.document_key IS NOT DISTINCT FROM v.document_key AND n.ik = v.ik
               WHERE v.n > 1
               UNION ALL
)SQL")
	    + R"SQL(               SELECT n.fk, n.document_key, n.segnum, n.segnam, n.qualifier, NULL,
                      'the structure has no segment ' || n.segnam || ', so it cannot be ordered: give segnum and psgnum'
               FROM __erpl_edi_num n WHERE NOT n.given AND NOT n.planned AND n.seg_index IS NOT NULL
               UNION ALL
               -- a SEGNUM has six digits: no IDoc has an index outside 1 to 999999
               SELECT fk, document_key, segnum, segnam, qualifier, NULL, x || ' is out of range (1 to 999999)'
               FROM (SELECT *, unnest(list_filter([CASE WHEN seg_index NOT BETWEEN 1 AND 999999 THEN 'seg_index ' || seg_index END,
                                                   CASE WHEN parent_index NOT BETWEEN 1 AND 999999 THEN 'parent_index ' || parent_index END],
                                                  lambda x: x IS NOT NULL)) AS x
                     FROM __erpl_edi_num AS num WHERE NOT given)
               UNION ALL
               SELECT d.fk, d.document_key, NULL, NULL, NULL, NULL,
                      'neither segnum nor seg_index on every segment (number the fields with invoice_to_invoic02_fields(..., structure := ...))'
               FROM __erpl_edi_docs d WHERE NOT d.given AND NOT d.indexed),
      __erpl_edi_chk AS (SELECT CASE
                WHEN (SELECT count(*) FROM __erpl_edi_i1 AS i1) > 0
                     AND ((SELECT count(*) FROM __erpl_edi_i1 AS i1 WHERE document_key IS NULL) > 0 OR (SELECT count(value) FROM __erpl_edi_i1 AS i1) = 0
                          OR (SELECT count(field_name) FROM __erpl_edi_i1 AS i1) = 0)
                  THEN error('invoic02_fields_to_records: the fields need the columns document_key, segnam, field_name and value '
                             || '(optional: filename, number, document_index; segnum and psgnum, or qualifier, seg_index and parent_index)')
                WHEN (SELECT count(*) FROM __erpl_edi_prob AS prob) > 0
                  THEN error('invoic02_fields_to_records: ' || (SELECT count(*) FROM __erpl_edi_prob AS prob) || ' problem(s), e.g. '
                             || (SELECT arg_min(concat_ws(' ', nullif(fk, ''), 'IDoc ' || document_key,
                                                          __erpl_edi_invoic02_loc(segnum, segnam, qualifier, field_name)) || ': ' || why,
                                                (fk, document_key, coalesce(segnum, 0)))
                                 FROM __erpl_edi_prob AS prob))
              END AS bad),
      __erpl_edi_dat AS (SELECT fk, document_key, segnum, psgnum, hlevel, segnam,
                     CASE WHEN raw THEN rawv ELSE sap_idoc_encode_segment(segnam, coalesce(fv, MAP {}::MAP(VARCHAR, VARCHAR)), dict) END AS sdata
              FROM __erpl_edi_enc AS enc WHERE err IS NULL AND (SELECT bad FROM __erpl_edi_chk AS chk) IS NULL)
      SELECT d.document_key, nullif(d.fk, '') AS filename, docs.document_index, docs.number, 0::BIGINT AS record_index,
             'C' AS record_type, NULL::VARCHAR AS segnam, NULL::BIGINT AS segnum, NULL::BIGINT AS psgnum,
             NULL::BIGINT AS hlevel, NULL::VARCHAR AS sdata
      FROM (SELECT DISTINCT fk, document_key FROM __erpl_edi_dat AS dat) d
      JOIN __erpl_edi_docs AS docs ON docs.fk = d.fk AND docs.document_key IS NOT DISTINCT FROM d.document_key
      UNION ALL
      SELECT d.document_key, nullif(d.fk, ''), docs.document_index, docs.number,
             row_number() OVER (PARTITION BY d.fk, d.document_key ORDER BY d.segnum), 'D', d.segnam, d.segnum, d.psgnum,
             d.hlevel, d.sdata
      FROM __erpl_edi_dat d JOIN __erpl_edi_docs AS docs ON docs.fk = d.fk AND docs.document_key IS NOT DISTINCT FROM d.document_key) AS q
WHERE __ctl.__cchk IS NULL
)SQL";
	return sql;
}

const char *FIELDS_TO_RECORDS_SQL = R"SQL(
SELECT r.* FROM __erpl_edi_require_extension('erpl_idoc', 'invoic02_fields_to_records', min_version := ')SQL" ERPL_EDI_IDOC_MIN_VERSION R"SQL(') AS __g,
     __erpl_edi_invoic02_fields_to_records(fields, dict, structure, control, false) AS r
)SQL";

// invoice_to_invoic02 (ADR 0011 decision 11): the fields once, their rejections (the check), and the records of the
// invoices without a rejection, written by the fields-to-records core without checking them a second time.
const char *RECORDS_SQL = "WITH " ERPL_EDI_FWD_FIELDS("invoice_to_invoic02") R"SQL(,
__erpl_edi_fwd_rej AS MATERIALIZED (SELECT * FROM __erpl_edi_invoic02_segments('(SELECT * FROM __erpl_edi_fwd_fields)', dict)),
__erpl_edi_chk AS (SELECT CASE WHEN count(*) > 0 AND NOT coalesce(skip_rejected, false)
                    THEN error('invoice_to_invoic02: ' || count(DISTINCT document_key) || ' invoice(s) rejected, e.g. '
                               || arg_min(coalesce(number, filename, '?')
                                          || coalesce(' at ' || __erpl_edi_invoic02_loc(segnum, segnam, qualifier, field_name), '')
                                          || ': ' || rejection, (coalesce(number, filename, '?'), rejection))
                               || '. List them with invoice_to_invoic02_rejections, or pass skip_rejected := true')
               END AS __chk
        FROM __erpl_edi_fwd_rej)
SELECT r.document_key, r.filename, r.document_index, r.number, r.record_index, r.record_type, r.raw_record
FROM __erpl_edi_chk AS chk, __erpl_edi_invoic02_fields_to_records(
         '(SELECT * FROM __erpl_edi_fwd_fields WHERE document_key NOT IN (SELECT document_key FROM __erpl_edi_fwd_rej WHERE document_key IS NOT NULL))',
         dict, structure, control, true) AS r
WHERE chk.__chk IS NULL
)SQL";

FunctionDescription MacroDoc(string description, string example, vector<string> params) {
	FunctionDescription d;
	d.description = std::move(description);
	d.examples = {std::move(example)};
	if (d.description.rfind("Internal", 0) != 0) {
		d.categories = {"edi", "einvoice", "idoc"};
	}
	d.parameter_names = std::move(params);
	return d;
}

} // namespace

void RegisterIdocTableMacro(ExtensionLoader &loader, const char *name, std::initializer_list<const char *> params,
                            std::initializer_list<std::pair<const char *, const char *>> named, const char *sql,
                            const string &description, const string &example) {
	DefaultTableMacro def {};
	def.schema = DEFAULT_SCHEMA;
	def.name = name;
	idx_t i = 0;
	vector<string> pnames;
	for (auto p : params) {
		def.parameters[i++] = p;
		pnames.emplace_back(p);
	}
	def.parameters[i] = nullptr;
	idx_t j = 0;
	for (auto &n : named) {
		def.named_parameters[j++] = {n.first, n.second};
		pnames.emplace_back(n.first);
	}
	def.named_parameters[j] = {nullptr, nullptr};
	def.macro = sql;
	auto info = DefaultTableFunctionGenerator::CreateTableMacroInfo(def);
	info->descriptions.push_back(MacroDoc(description, example, pnames));
	loader.RegisterFunction(*info);
}

void RegisterIdocFunctions(ExtensionLoader &loader) {
	TableFunction require(Identifier("__erpl_edi_require_extension"), {LogicalType::VARCHAR, LogicalType::VARCHAR},
	                      RequireFunction, RequireBind, RequireInit);
	require.GetSignature().WithTypedKwargs(Identifier("options"), [](auto &kwargs) {
		kwargs.Add(Identifier("min_version"), LogicalType::VARCHAR);
	});
	RegisterDocTableFunction(loader, require,
	                         "Internal to the IDoc macros; may change without notice. One row when the named "
	                         "extension is loaded, otherwise an error naming the calling macro.",
	                         {"SELECT * FROM __erpl_edi_require_extension('erpl_idoc', 'invoice_to_invoic02')"},
	                         {"name", "caller"});
	// NULL is an argument here (the default mapping), not "no result": special NULL handling
	ScalarFunction relation_sql2("__erpl_edi_relation_sql", {LogicalType::ANY, LogicalType::VARCHAR},
	                             LogicalType::VARCHAR, RelationSqlFun);
	relation_sql2.SetNullHandling(FunctionNullHandling::SPECIAL_HANDLING);
	// role 'idocs': (arg, 'idocs', encoding, lenient, allow_empty); a bare name is looked up as a file and a table
	ScalarFunction relation_sql5("__erpl_edi_relation_sql",
	                             {LogicalType::ANY, LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::BOOLEAN,
	                              LogicalType::BOOLEAN},
	                             LogicalType::VARCHAR, RelationSqlFun);
	relation_sql5.SetNullHandling(FunctionNullHandling::SPECIAL_HANDLING);
	RegisterDocScalarFunctionSet(loader, "__erpl_edi_relation_sql", {relation_sql2, relation_sql5},
	                             "Internal to the IDoc macros; may change without notice. The SQL that reads a relation "
	                             "argument: a file by its extension, a query in parentheses, or a table or view name; "
	                             "role idocs also takes the read options (encoding, lenient, allow_empty).",
	                             {"SELECT __erpl_edi_relation_sql('my_map', 'mapping')"},
	                             {"arg", "role", "encoding", "lenient", "allow_empty"});
	ScalarFunction literal("__erpl_edi_literal", {LogicalType::ANY}, LogicalType::VARCHAR, LiteralFun);
	literal.SetNullHandling(FunctionNullHandling::SPECIAL_HANDLING);
	RegisterDocScalarFunction(loader, literal,
	                          "Internal to the IDoc macros; may change without notice. A value as an SQL literal.",
	                          {"SELECT __erpl_edi_literal('it''s')"}, {"value"});
	for (idx_t i = 0; HELPER_MACROS[i].name != nullptr; i++) {
		auto info = DefaultFunctionGenerator::CreateInternalMacroInfo(HELPER_MACROS[i]);
		loader.RegisterFunction(*info);
	}

	RegisterIdocTableMacro(loader, "invoic02_default_mapping", {}, {}, DEFAULT_MAPPING_SQL,
	                   "The mapping table invoice_to_invoic02 uses by default: one row per qualifier or code "
	                   "conversion (kind, source, target, note, direction). Your own table (mapping := 'name') needs only "
	                   "your rows: each replaces the shipped row of the same kind and source. A source of * is the "
	                   "fallback, a target of * passes the value through, an empty target leaves the field or segment out; "
	                   "a value without a row rejects the invoice. direction is both, out (only written) or in (only read "
	                   "back from an IDoc); a row without one takes the shipped row's, else out.",
	                   "SELECT kind, source, target, note, direction FROM invoic02_default_mapping()");
	RegisterIdocTableMacro(loader, "__erpl_edi_invoic02_mapping", {"mapping"}, {}, MAPPING_SQL,
	                   "Internal to the INVOIC02 macros; may change without notice. The checked mapping of both "
	                   "directions: one row per side (out, in) with the caller's rows over the shipped ones.",
	                   "SELECT * FROM __erpl_edi_invoic02_mapping(NULL)");
	RegisterIdocTableMacro(loader, "__erpl_edi_invoic02_reverse_mapping", {"mapping"}, {}, REVERSE_MAPPING_SQL,
	                   "Internal to the INVOIC02 macros; may change without notice. The reverse side of the mapping "
	                   "(INVOIC02 to invoice): the rows that can be inverted, mapping.ambiguous on open-kind codes that "
	                   "invert to two rows; two rows for one code of a closed kind stop the query.",
	                   "SELECT * FROM __erpl_edi_invoic02_reverse_mapping(NULL)");
	RegisterIdocTableMacro(loader, "__erpl_edi_invoic02_content", {"invoices", "mapping"}, {}, FieldsSql().c_str(),
	                   "Internal to invoice_to_invoic02; may change without notice. The segment fields, the rejections "
	                   "and the omitted content (code invoice.omitted) of invoices.",
	                   "SELECT * FROM __erpl_edi_invoic02_content('inv', NULL)");
	RegisterIdocTableMacro(loader, "invoice_to_invoic02_omitted", {"invoices"}, {{"mapping", "NULL"}}, OMITTED_SQL,
	                   "What an invoice says and its INVOIC02 does not: one row per piece of content the IDoc leaves out "
	                   "(bank accounts, notes, preceding invoices, attachments, delivery, references, and everything the "
	                   "mapping accepts as not_carried), with the line it belongs to. Needs no erpl_idoc.",
	                   "SELECT number, line, kind, content FROM invoice_to_invoic02_omitted('inv')");
	RegisterIdocTableMacro(loader, "invoice_to_invoic02_fields", {"invoices"}, {{"mapping", "NULL"}, {"structure", "NULL"}},
	                   PUBLIC_FIELDS_SQL,
	                   "What invoice_to_invoic02 will write, before encoding: one row per INVOIC02 segment field "
	                   "(segment, qualifier, field name, value) for every invoice of a table, view or file list of "
	                   "read_invoice rows. A row with a rejection says why the invoice cannot be sent: a stable code, the "
	                   "mapping row (kind, source) that would settle it, and the reason (severity error). With a segment "
	                   "tree (structure := ...) every row has the segnum and psgnum of its record, rejected ones too. "
	                   "Needs no erpl_idoc.",
	                   "SELECT segnum, segnam, qualifier, field_name, value FROM invoice_to_invoic02_fields('inv', "
	                   "structure := 'invoic02.structure.csv')");
	RegisterIdocTableMacro(loader, "__erpl_edi_invoic02_plan", {"instances", "structure"}, {}, PLAN_SQL,
	                   "Internal to the INVOIC02 macros; may change without notice. The segment-instance plan: segnum "
	                   "and psgnum of every segment instance (fk, document_key, ik, segnam, qualifier, seg_index, "
	                   "parent_index) from the segment tree.",
	                   "SELECT * FROM __erpl_edi_invoic02_plan('instances', 'invoic02.structure.csv')");
	RegisterIdocTableMacro(loader, "__erpl_edi_invoic02_segments", {"fields", "dict"}, {}, SEGMENTS_SQL,
	                   "Internal to invoice_to_invoic02; may change without notice. The rejections of a forward fields "
	                   "relation and of the encoder, per segment instance.",
	                   "SELECT * FROM __erpl_edi_invoic02_segments('fields', 'invoic02.dict.csv')");
	RegisterIdocTableMacro(loader, "invoice_to_invoic02_rejections", {"invoices", "dict"},
	                   {{"mapping", "NULL"}, {"structure", "NULL"}}, REJECTIONS_SQL,
	                   "Why invoices cannot become INVOIC02 IDocs: one row per problem (a missing mapping, an incomplete "
	                   "invoice, a value the segment field cannot hold, a file that is not an invoice), with a stable "
	                   "code, the reason and the record it is in (location: segnum N SEG+QUAL FIELD; the segnum needs "
	                   "structure := ...). No rows means every invoice encodes, not that it is approved for posting. "
	                   "Needs the erpl_idoc extension.",
	                   "SELECT * FROM invoice_to_invoic02_rejections('inv', 'invoic02.dict.csv')");
	RegisterIdocTableMacro(loader, "invoic02_fields_to_records", {"fields", "dict", "structure"}, {{"control", "NULL"}},
	                   FIELDS_TO_RECORDS_SQL,
	                   "A fields relation as INVOIC02 records (document_key, filename, document_index, number, "
	                   "record_index, record_type, raw_record): the rows of invoice_to_invoic02_fields or "
	                   "invoic02_to_invoice_fields, reviewed or edited. Needs document_key, segnam, field_name and value; "
	                   "segnum and psgnum are used as given, else the segments are ordered from qualifier, seg_index and "
	                   "parent_index. A field the segment cannot hold stops the query naming its record "
	                   "(segnum N SEG+QUAL FIELD). Needs the erpl_idoc extension.",
	                   "SELECT * FROM invoic02_fields_to_records('reviewed_fields', 'invoic02.dict.csv', "
	                   "'invoic02.structure.csv')");
	RegisterIdocTableMacro(loader, "__erpl_edi_invoic02_fields_to_records", {"fields", "dict", "structure", "control", "checked"},
	                   {}, FieldsToRecordsCoreSql().c_str(),
	                   "Internal to the INVOIC02 macros; may change without notice. invoic02_fields_to_records without "
	                   "the extension check; checked skips the encoder's check of fields invoice_to_invoic02 checked.",
	                   "SELECT * FROM __erpl_edi_invoic02_fields_to_records('fields', 'invoic02.dict.csv', "
	                   "'invoic02.structure.csv', NULL, false)");
	RegisterIdocTableMacro(loader, "invoice_to_invoic02", {"invoices", "dict", "structure"},
	                   {{"mapping", "NULL"}, {"control", "NULL"}, {"skip_rejected", "false"}}, RECORDS_SQL,
	                   "E-invoices as INVOIC02 IDoc records (document_key, filename, document_index, number, record_index, "
	                   "record_type, raw_record): "
	                   "one control record and the data records per invoice, numbered from the segment tree, for "
	                   "sap_idoc_validate and COPY ... (FORMAT sap_idoc). Fails when an invoice is rejected unless "
	                   "skip_rejected := true. Needs the erpl_idoc extension.",
	                   "SELECT * FROM invoice_to_invoic02('inv', 'invoic02.dict.csv', 'invoic02.structure.csv')");
	RegisterIdocReverseFunctions(loader);
}

} // namespace duckdb
