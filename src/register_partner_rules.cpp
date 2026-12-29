// check_totals(invoice) and apply_partner_rules(messages, rules) (ADR 0012). A partner rule is a SELECT over the
// messages; the macro puts the corrected rows in the place of the ones read, or says why it cannot.

#include "erpl_edi_functions.hpp"
#include "edi_constant_args.hpp"
#include "edi_doc.hpp"
#include "edi_files.hpp"
#include "edi_invoice_row.hpp"

#include "edi_llm.hpp"
#include "edi_map_common.hpp"

#include "duckdb/common/vector/struct_vector.hpp"
#include "duckdb/planner/expression/bound_function_expression.hpp"

namespace duckdb {

namespace {

string Name(const std::pair<Identifier, LogicalType> &child) {
	return child.first.GetIdentifierName();
}

//! The position of a field of a STRUCT type, looked up without regard to case.
optional_idx FieldOf(const LogicalType &type, const string &name) {
	if (type.id() != LogicalTypeId::STRUCT) {
		return optional_idx();
	}
	auto &children = StructType::GetChildTypes(type);
	for (idx_t i = 0; i < children.size(); i++) {
		if (StringUtil::CIEquals(Name(children[i]), name)) {
			return i;
		}
	}
	return optional_idx();
}

LogicalType FieldType(const LogicalType &type, const string &name) {
	auto at = FieldOf(type, name);
	return at.IsValid() ? StructType::GetChildTypes(type)[at.GetIndex()].second : LogicalType(LogicalTypeId::INVALID);
}

// ---- check_totals -----------------------------------------------------------------------------------------------------

//! The rules of CheckTotals. A finding of the reader with one of them is about the totals as read.
bool IsTotalsRule(const string &rule) {
	return rule == "map.totals" || rule == "map.totals_unchecked";
}

string TextOf(const Value &diagnostic, const char *field) {
	auto at = diagnostic.IsNull() ? optional_idx() : FieldOf(diagnostic.type(), field);
	if (!at.IsValid()) {
		return string();
	}
	auto &value = StructValue::GetChildren(diagnostic)[at.GetIndex()];
	return value.IsNull() ? string() : value.ToString();
}

//! What the reader knew about taxes and the invoice columns do not have, from the `warnings` of the row: a tax other than
//! VAT is in the totals (map.other_tax), or an X12 tax amount could not be read.
edi::TaxForCheck TaxOf(const edi::Invoice &invoice, const Value &warnings) {
	bool other_taxes = false;
	string unknown;
	if (!warnings.IsNull() && warnings.type().id() == LogicalTypeId::LIST) {
		for (auto &w : ListValue::GetChildren(warnings)) {
			auto rule = TextOf(w, "rule");
			other_taxes = other_taxes || rule == "map.other_tax";
			if (rule == "map.value" && StringUtil::Contains(TextOf(w, "location"), " TXI")) {
				unknown = "a TXI has no readable amount, so the total with tax is not checked";
			} else if (rule == "edi.diagnostics_capped") {
				unknown = "the list of warnings is cut off, so a tax other than VAT may be missing; the total with tax is not "
				          "checked";
			}
		}
	}
	auto tax = edi::llm::TaxForTotals(invoice, other_taxes);
	if (tax.known && !unknown.empty()) {
		tax.known = false;
		tax.why_unknown = unknown;
	}
	return tax;
}

vector<Value> TotalsFindings(const edi::Invoice &invoice, const Value &warnings) {
	vector<Value> found;
	edi::CheckTotals(invoice, TaxOf(invoice, warnings),
	                 [&](const std::string &message, const char *rule, edi::Severity severity) {
		                 edi::Diagnostic d;
		                 d.kind = edi::DiagKind::Mapping;
		                 d.severity = severity;
		                 d.rule = rule;
		                 d.location = "totals";
		                 d.message = message;
		                 found.push_back(DiagnosticValue(d));
	                 });
	return found;
}

unique_ptr<FunctionData> CheckTotalsBind(BindScalarFunctionInput &input) {
	CheckInvoiceColumns("check_totals", input.GetArguments()[0]->GetReturnType());
	return nullptr;
}

void CheckTotalsFunction(DataChunk &args, ExpressionState &, Vector &result) {
	auto type = LogicalType::LIST(DiagnosticType());
	auto warnings_at = FieldOf(args.data[0].GetType(), "warnings");
	for (idx_t i = 0; i < args.size(); i++) {
		auto row = args.data[0].GetValue(i);
		if (row.IsNull()) {
			result.SetValue(i, Value(type));
			continue;
		}
		auto warnings = warnings_at.IsValid() ? StructValue::GetChildren(row)[warnings_at.GetIndex()] : Value();
		result.SetValue(i, Value::LIST(DiagnosticType(), TotalsFindings(InvoiceAmounts(row), warnings)));
	}
	if (args.AllConstant()) {
		result.SetVectorType(VectorType::CONSTANT_VECTOR);
	}
}

// ---- __erpl_edi_rule_columns: the columns of the rules are those of the messages ----------------------------------------

//! Collects what differs between a column of the messages and the same column of the rules. A rule may give NULL, an empty
//! list, and a number that fits into the column without changing its type.
void Compare(const LogicalType &message, const LogicalType &rule, const string &path, const string &messages,
             const string &rules, vector<string> &problems) {
	if (rule.id() == LogicalTypeId::SQLNULL || message == rule) {
		return;
	}
	if (message.id() == LogicalTypeId::STRUCT && rule.id() == LogicalTypeId::STRUCT) {
		const string prefix = path.empty() ? "" : path + ".";
		for (auto &c : StructType::GetChildTypes(message)) {
			auto type = FieldType(rule, Name(c));
			if (type.id() == LogicalTypeId::INVALID) {
				problems.push_back(prefix + Name(c) + " is in " + messages + " and not in " + rules);
			} else {
				Compare(c.second, type, prefix + Name(c), messages, rules, problems);
			}
		}
		for (auto &c : StructType::GetChildTypes(rule)) {
			const bool is_rule_name = path.empty() && StringUtil::CIEquals(Name(c), "rule");
			if (!is_rule_name && !FieldOf(message, Name(c)).IsValid()) {
				problems.push_back(prefix + Name(c) + " is in " + rules + " and not in " + messages);
			}
		}
		return;
	}
	if (message.id() == LogicalTypeId::LIST && rule.id() == LogicalTypeId::LIST) {
		Compare(ListType::GetChildType(message), ListType::GetChildType(rule), path + "[]", messages, rules, problems);
		return;
	}
	if (message.IsNumeric() && rule.IsNumeric() && LogicalType::DefaultForceMaxLogicalType(message, rule) == message) {
		return;
	}
	problems.push_back(path + " is " + message.ToString() + " in " + messages + " and " + rule.ToString() + " in " + rules);
}

//! (row of the messages, row of the rules, name of the messages, name of the rules): fails when the query is bound.
unique_ptr<FunctionData> RuleColumnsBind(BindScalarFunctionInput &input) {
	const string caller = "apply_partner_rules";
	auto &args = input.GetArguments();
	auto &message = args[0]->GetReturnType();
	auto &rule = args[1]->GetReturnType();
	const auto messages = "'" + ConstantArgument(input, 2, caller, "messages").ToString() + "'";
	const auto rules = "'" + ConstantArgument(input, 3, caller, "rules").ToString() + "'";

	if (FieldOf(message, "rule").IsValid()) {
		throw BinderException("%s: %s already has a column rule. Give the messages as they were read, or leave the column "
		                      "out: SELECT * EXCLUDE (rule) [rules.messages]",
		                      caller, messages);
	}
	vector<string> missing;
	for (auto name : {"filename", "document_index", "status", "warnings"}) {
		if (!FieldOf(message, name).IsValid()) {
			missing.emplace_back(name);
		}
	}
	if (!missing.empty()) {
		throw BinderException("%s: %s has no column %s. The messages are rows of read_invoice, read_order or another reader "
		                      "[rules.messages]",
		                      caller, messages, StringUtil::Join(missing, ", "));
	}
	auto name = FieldType(rule, "rule");
	if (name.id() == LogicalTypeId::INVALID) {
		throw BinderException("%s: %s has no column rule. Each rule says its name: SELECT * REPLACE (...), 'partner: what is "
		                      "different' AS rule FROM ... [rules.name]",
		                      caller, rules);
	}
	if (name.id() != LogicalTypeId::VARCHAR && name.id() != LogicalTypeId::SQLNULL) {
		throw BinderException("%s: the column rule of %s is %s; it is the name of the rule, a VARCHAR [rules.name]", caller,
		                      rules, name.ToString());
	}
	vector<string> problems;
	Compare(message, rule, "", messages, rules, problems);
	if (!problems.empty()) {
		string text;
		for (idx_t i = 0; i < problems.size() && i < 10; i++) {
			text += "\n  " + problems[i];
		}
		if (problems.size() > 10) {
			text += "\n  ... and " + std::to_string(problems.size() - 10) + " more";
		}
		throw BinderException("%s: a rule keeps the columns of the messages and their types (cast a value to the type of its "
		                      "column) [rules.columns]:%s",
		                      caller, text);
	}
	return nullptr;
}

void RuleColumnsFunction(DataChunk &args, ExpressionState &, Vector &result) {
	result.Reference(Value::BOOLEAN(true), count_t(args.size()));
}

// ---- __erpl_edi_rule_result: status and warnings after a rule -------------------------------------------------------------

//! The columns the totals check reads; a row without one of them (an order) keeps its findings.
const char *const AMOUNT_COLUMNS[] = {"totals", "lines", "vat_breakdown", "allowances_charges"};

LogicalType RuleResultType() {
	return LogicalType::STRUCT({{"status", LogicalType::VARCHAR}, {"warnings", LogicalType::LIST(DiagnosticType())}});
}

//! One row of the messages or of the rules, by column. Only the columns asked for are read: a row can carry the whole
//! message in raw and segments.
class RowColumns {
public:
	explicit RowColumns(Vector &rows) : type_(rows.GetType()) {
		if (type_.id() == LogicalTypeId::STRUCT) {
			columns_ = StructVector::GetEntries(rows);
		}
	}
	Value Get(const char *name, idx_t row) const {
		auto at = FieldOf(type_, name);
		return at.IsValid() ? columns_->at(at.GetIndex()).GetValue(row) : Value();
	}
	edi::Invoice Amounts(idx_t row) const {
		child_list_t<Value> values;
		for (auto name : AMOUNT_COLUMNS) {
			values.emplace_back(name, Get(name, row));
		}
		return InvoiceAmounts(Value::STRUCT(std::move(values)));
	}

private:
	const LogicalType &type_;
	optional_ptr<const vector<Vector>> columns_;
};

//! Whether the rows are invoices with the totals the readers check, and warnings as the readers write them.
bool HasCheckedTotals(const LogicalType &rule, const LogicalType &message) {
	for (auto name : AMOUNT_COLUMNS) {
		if (!FieldOf(rule, name).IsValid() || !FieldOf(message, name).IsValid()) {
			return false;
		}
	}
	auto warnings = LogicalType::LIST(DiagnosticType());
	auto status = FieldType(rule, "status").id();
	auto rule_warnings = FieldType(rule, "warnings");
	return FieldOf(message, "format").IsValid() && FieldType(message, "warnings") == warnings &&
	       (rule_warnings == warnings || rule_warnings.id() == LogicalTypeId::SQLNULL) &&
	       (status == LogicalTypeId::VARCHAR || status == LogicalTypeId::SQLNULL);
}

//! (row of the rules, row of the messages): NULL when the rule changed no amount the totals check reads, or when the
//! reader does not check the totals of this format. Otherwise the rule's status and warnings with new findings.
void RuleResultFunction(DataChunk &args, ExpressionState &, Vector &result) {
	const auto type = RuleResultType();
	const bool checked = HasCheckedTotals(args.data[0].GetType(), args.data[1].GetType());
	const RowColumns rules(args.data[0]), messages(args.data[1]);
	for (idx_t i = 0; i < args.size(); i++) {
		auto format = checked ? messages.Get("format", i) : Value();
		if (format.IsNull() || (format.ToString() != "edifact" && format.ToString() != "x12")) {
			result.SetValue(i, Value(type));
			continue;
		}
		auto after = rules.Amounts(i);
		if (edi::SameTotals(messages.Amounts(i), after)) {
			result.SetValue(i, Value(type));
			continue;
		}
		vector<Value> warnings;
		auto before = rules.Get("warnings", i);
		if (!before.IsNull()) {
			for (auto &w : ListValue::GetChildren(before)) {
				if (!IsTotalsRule(TextOf(w, "rule"))) {
					warnings.push_back(w);
				}
			}
		}
		for (auto &w : TotalsFindings(after, messages.Get("warnings", i))) {
			warnings.push_back(w);
		}
		auto status = rules.Get("status", i);
		if (!status.IsNull() && (status.ToString() == "ok" || status.ToString() == "warning")) {
			bool warned = false;
			for (auto &w : warnings) {
				warned = warned || TextOf(w, "severity") != "info";
			}
			status = Value(warned ? "warning" : "ok");
		}
		result.SetValue(i, Value::STRUCT({{"status", status.IsNull() ? Value(LogicalType::VARCHAR) : status},
		                                  {"warnings", Value::LIST(DiagnosticType(), std::move(warnings))}}));
	}
	if (args.AllConstant()) {
		result.SetVectorType(VectorType::CONSTANT_VECTOR);
	}
}

// ---- the macro --------------------------------------------------------------------------------------------------------

// Both halves read __erpl_edi_ok, so its errors come whatever the query asks for. It is read inside the subqueries, and
// reads __erpl_edi_columns first, because DuckDB binds in that order: a missing column is then our error, not one about
// the first alias that lacks it. document_index is NULL for a file that could not be read: every comparison of messages
// is IS NOT DISTINCT FROM.
const char *const APPLY_PARTNER_RULES_SQL = R"SQL(
WITH __erpl_edi_rule AS MATERIALIZED (
  FROM query_table(rules)
), __erpl_edi_columns AS (
  -- no row is read: the function compares the columns when it is bound
  SELECT count(__erpl_edi_rule_columns(__erpl_edi_m, __erpl_edi_r, messages, rules)) AS n
  FROM (FROM query_table(messages) LIMIT 0) AS __erpl_edi_m, (FROM __erpl_edi_rule LIMIT 0) AS __erpl_edi_r
), __erpl_edi_hit AS (
  SELECT __erpl_edi_r.filename, __erpl_edi_r.document_index, count(*) AS n, count(__erpl_edi_r.rule) AS named,
         string_agg('''' || __erpl_edi_r.rule || '''', ', ' ORDER BY __erpl_edi_r.rule) AS names,
         __erpl_edi_r.filename || coalesce(', document ' || __erpl_edi_r.document_index, '') AS document
  FROM __erpl_edi_rule AS __erpl_edi_r GROUP BY ALL
), __erpl_edi_known AS (
  SELECT __erpl_edi_m.filename, __erpl_edi_m.document_index, count(*) AS n
  FROM query_table(messages) AS __erpl_edi_m SEMI JOIN __erpl_edi_hit AS __erpl_edi_h
    ON __erpl_edi_h.filename IS NOT DISTINCT FROM __erpl_edi_m.filename
   AND __erpl_edi_h.document_index IS NOT DISTINCT FROM __erpl_edi_m.document_index
  GROUP BY ALL
), __erpl_edi_problem AS (
  SELECT CASE
           WHEN __erpl_edi_k.n IS NULL THEN
             'the rule ' || coalesce(__erpl_edi_h.names, 'without a name') || ' of ''' || rules || ''' gives '
             || coalesce(__erpl_edi_h.document, 'a row without filename') || ', which is not in ''' || messages
             || ''': a rule must not change filename or document_index [rules.message]'
           WHEN __erpl_edi_k.n > 1 THEN
             '''' || messages || ''' has ' || __erpl_edi_h.document || ', ' || __erpl_edi_k.n
             || ' times. A rule needs each message once [rules.messages]'
           WHEN __erpl_edi_h.named < __erpl_edi_h.n THEN
             'a rule of ''' || rules || ''' matches ' || __erpl_edi_h.document
             || ', and has no name: its column rule is NULL [rules.name]'
           ELSE __erpl_edi_h.n || ' rules of ''' || rules || ''' match ' || __erpl_edi_h.document || ': '
             || __erpl_edi_h.names || '. One rule per message: narrow a WHERE, or make one rule of them [rules.overlap]'
         END AS text
  FROM __erpl_edi_hit AS __erpl_edi_h LEFT JOIN __erpl_edi_known AS __erpl_edi_k
    ON __erpl_edi_h.filename IS NOT DISTINCT FROM __erpl_edi_k.filename
   AND __erpl_edi_h.document_index IS NOT DISTINCT FROM __erpl_edi_k.document_index
  WHERE __erpl_edi_h.n > 1 OR __erpl_edi_h.named < __erpl_edi_h.n OR __erpl_edi_k.n IS DISTINCT FROM 1
  ORDER BY __erpl_edi_h.filename, __erpl_edi_h.document_index LIMIT 1
), __erpl_edi_ok AS (
  SELECT CASE WHEN count(__erpl_edi_p.text) = 0 THEN true
              ELSE error('apply_partner_rules: ' || any_value(__erpl_edi_p.text)) END AS ok
  FROM __erpl_edi_columns AS __erpl_edi_c LEFT JOIN __erpl_edi_problem AS __erpl_edi_p ON __erpl_edi_c.n = 0
)
SELECT __erpl_edi_m.*, NULL::VARCHAR AS rule
FROM (FROM query_table(messages) WHERE (SELECT ok FROM __erpl_edi_ok)) AS __erpl_edi_m
ANTI JOIN __erpl_edi_rule AS __erpl_edi_r
  ON __erpl_edi_r.filename IS NOT DISTINCT FROM __erpl_edi_m.filename
 AND __erpl_edi_r.document_index IS NOT DISTINCT FROM __erpl_edi_m.document_index
UNION ALL BY NAME
SELECT * EXCLUDE (__erpl_edi_new)
         REPLACE (CASE WHEN __erpl_edi_new IS NULL THEN status ELSE __erpl_edi_new.status END AS status,
                  CASE WHEN __erpl_edi_new IS NULL THEN warnings ELSE __erpl_edi_new.warnings END AS warnings)
FROM (
  SELECT __erpl_edi_r.*, __erpl_edi_rule_result(__erpl_edi_r, __erpl_edi_m) AS __erpl_edi_new
  FROM (FROM __erpl_edi_rule WHERE (SELECT ok FROM __erpl_edi_ok)) AS __erpl_edi_r
  JOIN (SELECT COLUMNS(lambda c: list_contains(['filename', 'document_index', 'format', 'warnings', 'totals', 'lines',
                                                'vat_breakdown', 'allowances_charges'], lower(c)))
        FROM query_table(messages)) AS __erpl_edi_m
    ON __erpl_edi_r.filename IS NOT DISTINCT FROM __erpl_edi_m.filename
   AND __erpl_edi_r.document_index IS NOT DISTINCT FROM __erpl_edi_m.document_index)
)SQL";

} // namespace

void RegisterPartnerRuleFunctions(ExtensionLoader &loader) {
	ScalarFunction check(Identifier("check_totals"), {LogicalType::ANY}, LogicalType::LIST(DiagnosticType()),
	                     CheckTotalsFunction, CheckTotalsBind);
	check.SetNullHandling(FunctionNullHandling::SPECIAL_HANDLING);
	RegisterDocScalarFunction(
	    loader, check,
	    "Checks the totals of an invoice row, as read_invoice does for EDIFACT and X12: the lines against the line total, "
	    "the line total with allowances, charges and tax against the total with tax, and that against the amount due. A "
	    "list like the column warnings: map.totals (warning) for a difference, map.totals_unchecked (info) for what "
	    "cannot be checked, [] if all is right. Use it after changing amounts.",
	    {"SELECT number, check_totals(i) FROM read_invoice('inbox/*.edi') AS i"}, {"invoice"});

	ScalarFunction columns(Identifier("__erpl_edi_rule_columns"),
	                       {LogicalType::ANY, LogicalType::ANY, LogicalType::VARCHAR, LogicalType::VARCHAR},
	                       LogicalType::BOOLEAN, RuleColumnsFunction, RuleColumnsBind);
	columns.SetNullHandling(FunctionNullHandling::SPECIAL_HANDLING);
	RegisterDocScalarFunction(loader, columns,
	                          "Internal to apply_partner_rules; may change without notice. Fails when it is bound, if a row "
	                          "of the rules has other columns or types than a row of the messages.",
	                          {"SELECT __erpl_edi_rule_columns(m, r, 'msg', 'my_rules') FROM msg AS m, my_rules AS r"},
	                          {"message", "rule", "messages", "rules"});

	ScalarFunction result(Identifier("__erpl_edi_rule_result"), {LogicalType::ANY, LogicalType::ANY}, RuleResultType(),
	                      RuleResultFunction);
	result.SetNullHandling(FunctionNullHandling::SPECIAL_HANDLING);
	RegisterDocScalarFunction(loader, result,
	                          "Internal to apply_partner_rules; may change without notice. Status and warnings of a row "
	                          "whose amounts a rule changed; NULL if it changed none.",
	                          {"SELECT __erpl_edi_rule_result(r, m) FROM my_rules AS r JOIN msg AS m USING (filename, "
	                           "document_index)"},
	                          {"rule", "message"});

	RegisterDocTableMacro(
	    loader, "apply_partner_rules", {"messages", "rules"}, {}, APPLY_PARTNER_RULES_SQL,
	    "The messages with their partner rules applied: every row once, the row of the rule where one matches, and the "
	    "column rule with its name (NULL without a rule). messages and rules are names of a table, a view or a CTE; the "
	    "rules are SELECT * REPLACE (...), 'name' AS rule over the messages. An error if two rules match one message, or "
	    "if a rule changes the type of a column, loses one or changes filename or document_index. After a rule that "
	    "changes amounts, the totals of an EDIFACT or X12 invoice are checked again (check_totals).",
	    "FROM apply_partner_rules('msg', 'partner_rules')");
}

} // namespace duckdb
