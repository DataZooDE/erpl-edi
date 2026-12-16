// The core class list and the (class, syntax) mapper table (ADR 0008). Red stub: the tests come first.
#include "edi_classes.hpp"

namespace edi {

const std::vector<ClassInfo> &Classes() {
	static const std::vector<ClassInfo> none;
	return none;
}
const ClassInfo *FindClass(const std::string &) {
	return nullptr;
}
std::string ClassWithArticle(const std::string &name) {
	return name;
}
std::string EdiClass(const std::string &) {
	return std::string();
}
std::string UblClass(const std::string &) {
	return std::string();
}
const std::vector<ClassMapper> &ClassMappers() {
	static const std::vector<ClassMapper> none;
	return none;
}
const ClassMapper *FindMapper(const std::string &, const std::string &) {
	return nullptr;
}
const void *ModelObject(const ClassModel &) {
	return nullptr;
}
std::string ClassToJson(const std::string &, const ClassModel &) {
	return std::string();
}

} // namespace edi
