#pragma once

#include "datazoo_banner_duckdb.hpp"

#include <cctype>
#include <string>

// Shared identity for the load banner and the issue-link error footer.
// Defined in erpl_edi_extension.cpp (external linkage: the guard takes its address).
extern const datazoo::BannerInfo ERPL_EDI_BANNER;

namespace duckdb {
namespace edi_guard {

//! An error that names a rule like "[xml.doctype]" or "[limit.nodes]" describes the input, not a bug:
//! no "please report it" footer. Errors without a rule, "[internal]" and "[*.internal]" keep it.
inline bool IsExpectedInputError(const std::string &msg) {
	size_t pos = 0;
	while ((pos = msg.find('[', pos)) != std::string::npos) {
		size_t close = msg.find(']', pos);
		if (close == std::string::npos) {
			return false;
		}
		std::string rule = msg.substr(pos + 1, close - pos - 1);
		bool dotted = rule.find('.') != std::string::npos && !rule.empty() && rule.size() < 64;
		for (char c : rule) {
			dotted = dotted && (std::islower(static_cast<unsigned char>(c)) || c == '.' || c == '_');
		}
		bool internal = rule.size() >= 8 && rule.compare(rule.size() - 8, 8, "internal") == 0;
		if (dotted && !internal) {
			return true;
		}
		pos = close + 1;
	}
	return false;
}

//! Errors about the query or the input (a wrong argument, an unreadable file, a cancelled query, a
//! memory limit) are never bugs of the extension: no issue link, whatever their text.
inline bool IsUserErrorType(ExceptionType type) {
	switch (type) {
	case ExceptionType::BINDER:
	case ExceptionType::INVALID_INPUT:
	case ExceptionType::CONVERSION:
	case ExceptionType::OUT_OF_RANGE:
	case ExceptionType::IO:
	case ExceptionType::HTTP:
	case ExceptionType::INTERRUPT:
	case ExceptionType::OUT_OF_MEMORY:
	case ExceptionType::PERMISSION:
	case ExceptionType::PARAMETER_NOT_RESOLVED:
	case ExceptionType::CATALOG:
		return true;
	default:
		return false;
	}
}

template <class SIGNATURE, SIGNATURE *FN>
struct Guarded;

template <class RETURN, class... ARGS, RETURN (*FN)(ARGS...)>
struct Guarded<RETURN(ARGS...), FN> {
	static RETURN Call(ARGS... args) {
		try {
			return FN(std::forward<ARGS>(args)...);
		} catch (const std::exception &caught) {
			ErrorData error(caught);
			if (error.HasError() && (IsUserErrorType(error.Type()) || IsExpectedInputError(error.RawMessage()))) {
				throw;
			}
			::datazoo::banner_detail::RethrowWithHint(caught, ERPL_EDI_BANNER);
		}
	}
};

} // namespace edi_guard
} // namespace duckdb

//! DATAZOO_GUARD for erpl_edi: the issue link only on errors that are not about the input.
#define EDI_GUARD(FN) (&::duckdb::edi_guard::Guarded<::std::remove_pointer<decltype(&FN)>::type, &FN>::Call)
