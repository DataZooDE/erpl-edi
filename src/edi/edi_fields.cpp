// Field descriptors (ADR 0008, decision 3). Red stub: the tests come first.
#include "edi_fields.hpp"

namespace edi {

std::string SqlType(const FieldTable &) {
	return std::string();
}
std::string FieldSqlType(const Field &) {
	return std::string();
}
std::string FieldsToJson(const FieldTable &, const void *) {
	return std::string();
}
std::vector<FieldRow> FieldRows(const FieldTable &) {
	return {};
}
static const FieldTable &Empty() {
	static const FieldTable t;
	return t;
}
const FieldTable &SchemeIdFields() {
	return Empty();
}
const FieldTable &PartyFields() {
	return Empty();
}
const FieldTable &NoteFields() {
	return Empty();
}
const FieldTable &OtherPartyFields() {
	return Empty();
}
const FieldTable &ItemFields() {
	return Empty();
}
const FieldTable &EnvelopeFields() {
	return Empty();
}
const FieldTable &DespatchAdviceFields() {
	return Empty();
}

} // namespace edi
