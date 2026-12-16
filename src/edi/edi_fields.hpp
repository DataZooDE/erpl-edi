#pragma once

// Field descriptors (ADR 0008, decision 3): each field of a class is described once, with its name, SQL type,
// description and an accessor over the C++ struct. From one table the code generates the SQL type text
// (SqlType), the sparse JSON of document_json (FieldsToJson, edi_model_json.cpp), the rows of erpl_edi_model()
// (FieldRows) and, in the DuckDB layer, the Value of a row. The invoice keeps its hand-written code.

#include <functional>
#include <stdexcept>
#include <string>
#include <typeinfo>
#include <vector>

namespace edi {

enum class FieldType {
	Text,       // VARCHAR
	Decimal,    // DECIMAL(w,s), exact decimal text
	Date,       // DATE, "YYYY-MM-DD"
	Timestamp,  // TIMESTAMP
	Boolean,    // "true" / "false" / "" (NULL)
	Integer,    // BIGINT, decimal digits
	TextList,   // VARCHAR[]
	Struct,     // STRUCT(...) from a child table
	StructList  // STRUCT(...)[] from a child table
};

struct FieldTable;

struct Field {
	std::string name;
	FieldType type = FieldType::Text;
	std::string sql; // scalar and TextList types; empty for Struct and StructList (generated from the child table)
	std::string description;
	std::string cardinality; // within the parent; empty: 0..1, or 0..n for lists
	// Accessors over a `const void *` to the parent struct; the typed builder below keeps them type safe.
	std::function<std::string(const void *)> text;                       // scalar types
	std::function<const std::vector<std::string> &(const void *)> texts; // TextList
	std::function<const void *(const void *)> child;                     // Struct
	std::function<size_t(const void *)> size;                            // StructList
	std::function<const void *(const void *, size_t)> at;                // StructList
	const FieldTable *table = nullptr;                                   // Struct, StructList

	bool IsList() const {
		return type == FieldType::TextList || type == FieldType::StructList;
	}
};

struct FieldTable {
	std::vector<Field> fields;
	//! The C++ struct the table describes: a child table of another struct is refused when a table is built.
	const std::type_info *type = nullptr;
};

//! "STRUCT(name TYPE, ...)" in the grammar of the DuckDB layer's type parser (edi_types.cpp).
std::string SqlType(const FieldTable &table);
//! The SQL type of one field.
std::string FieldSqlType(const Field &field);

//! Sparse JSON of a struct, as InvoiceToJson: empty strings, empty lists and all-empty objects are left out.
std::string FieldsToJson(const FieldTable &table, const void *object);

//! One row of erpl_edi_model() per group and field: "lines[]", "lines[].quantity", in table order.
struct FieldRow {
	std::string path, cardinality, description;
};
std::vector<FieldRow> FieldRows(const FieldTable &table);

//! Typed construction of a table over struct S. Member pointers of a base class (Header) convert implicitly.
template <class S>
class FieldsOf {
public:
	FieldsOf() {
		table_.type = &typeid(S);
	}
	FieldsOf &Str(const char *name, std::string S::*m, const char *description, const char *cardinality = "") {
		return Scalar(name, FieldType::Text, "VARCHAR", m, description, cardinality);
	}
	FieldsOf &Dec(const char *name, std::string S::*m, const char *sql, const char *description,
	              const char *cardinality = "") {
		return Scalar(name, FieldType::Decimal, sql, m, description, cardinality);
	}
	FieldsOf &Date(const char *name, std::string S::*m, const char *description, const char *cardinality = "") {
		return Scalar(name, FieldType::Date, "DATE", m, description, cardinality);
	}
	FieldsOf &Timestamp(const char *name, std::string S::*m, const char *description) {
		return Scalar(name, FieldType::Timestamp, "TIMESTAMP", m, description, "");
	}
	FieldsOf &Int(const char *name, std::string S::*m, const char *description, const char *cardinality = "") {
		return Scalar(name, FieldType::Integer, "BIGINT", m, description, cardinality);
	}
	//! A BOOLEAN computed from the struct: "true", "false" or "" (NULL).
	FieldsOf &Bool(const char *name, std::function<std::string(const S &)> get, const char *description) {
		Field f = Make(name, FieldType::Boolean, "BOOLEAN", description, "");
		f.text = [get](const void *p) { return get(*static_cast<const S *>(p)); };
		table_.fields.push_back(std::move(f));
		return *this;
	}
	FieldsOf &Strs(const char *name, std::vector<std::string> S::*m, const char *description) {
		Field f = Make(name, FieldType::TextList, "VARCHAR[]", description, "");
		f.texts = [m](const void *p) -> const std::vector<std::string> & { return static_cast<const S *>(p)->*m; };
		table_.fields.push_back(std::move(f));
		return *this;
	}
	template <class C>
	FieldsOf &Obj(const char *name, C S::*m, const FieldTable &child, const char *description,
	              const char *cardinality = "") {
		Check<C>(name, child);
		Field f = Make(name, FieldType::Struct, "", description, cardinality);
		f.child = [m](const void *p) -> const void * { return &(static_cast<const S *>(p)->*m); };
		f.table = &child;
		table_.fields.push_back(std::move(f));
		return *this;
	}
	template <class C>
	FieldsOf &List(const char *name, std::vector<C> S::*m, const FieldTable &child, const char *description,
	               const char *cardinality = "") {
		Check<C>(name, child);
		Field f = Make(name, FieldType::StructList, "", description, cardinality);
		f.size = [m](const void *p) { return (static_cast<const S *>(p)->*m).size(); };
		f.at = [m](const void *p, size_t i) -> const void * { return &(static_cast<const S *>(p)->*m)[i]; };
		f.table = &child;
		table_.fields.push_back(std::move(f));
		return *this;
	}
	//! The fields of a base struct B of S (the shared Header), in its order.
	template <class B>
	FieldsOf &Base(const FieldTable &base) {
		Check<B>("the base", base);
		for (auto f : base.fields) {
			auto up = [](const void *p) -> const void * { return static_cast<const B *>(static_cast<const S *>(p)); };
			if (f.text) {
				auto g = f.text;
				f.text = [g, up](const void *p) { return g(up(p)); };
			}
			if (f.texts) {
				auto g = f.texts;
				f.texts = [g, up](const void *p) -> const std::vector<std::string> & { return g(up(p)); };
			}
			if (f.child) {
				auto g = f.child;
				f.child = [g, up](const void *p) { return g(up(p)); };
			}
			if (f.size) {
				auto g = f.size;
				f.size = [g, up](const void *p) { return g(up(p)); };
				auto h = f.at;
				f.at = [h, up](const void *p, size_t i) { return h(up(p), i); };
			}
			table_.fields.push_back(std::move(f));
		}
		return *this;
	}
	FieldTable Build() {
		return std::move(table_);
	}

private:
	template <class C>
	static void Check(const char *name, const FieldTable &child) {
		if (child.type == nullptr || *child.type != typeid(C)) {
			throw std::logic_error(std::string("field table: ") + name + " is described by a table of another struct");
		}
	}
	static Field Make(const char *name, FieldType type, const char *sql, const char *description,
	                  const char *cardinality) {
		Field f;
		f.name = name;
		f.type = type;
		f.sql = sql;
		f.description = description;
		f.cardinality = cardinality;
		return f;
	}
	FieldsOf &Scalar(const char *name, FieldType type, const char *sql, std::string S::*m, const char *description,
	                 const char *cardinality) {
		Field f = Make(name, type, sql, description, cardinality);
		f.text = [m](const void *p) { return static_cast<const S *>(p)->*m; };
		table_.fields.push_back(std::move(f));
		return *this;
	}
	FieldTable table_;
};

// ---- the tables -----------------------------------------------------------------------------------------------------
// Shared types reused from the invoice (decision 5) have the invoice's SQL type; test/sql/read_despatch_advice.test
// compares them with edi_invoice.

const FieldTable &SchemeIdFields();
const FieldTable &PartyFields();
const FieldTable &NoteFields();
const FieldTable &OtherPartyFields();
const FieldTable &ItemFields();
const FieldTable &EnvelopeFields();
const FieldTable &DespatchAdviceFields();
const FieldTable &OrderFields();       // read_order: no change-only fields
const FieldTable &OrderChangeFields(); // read_order_change: the same struct with sequence_number, order_reference, line status
const FieldTable &OrderResponseFields();
const FieldTable &DeliveryScheduleFields();

} // namespace edi
