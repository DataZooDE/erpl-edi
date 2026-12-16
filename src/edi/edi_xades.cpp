#include "edi_xades.hpp"

namespace edi {
namespace xades {

const char *ToString(Reason) { return "malformed"; }
bool ReasonFromString(const std::string &, Reason &) { return false; }
VerifyResult Verify(ByteView, const VerifyOptions &, const ParseContext *) { return VerifyResult(); }

struct SigningKeyImpl {};
SigningKey::SigningKey(std::unique_ptr<SigningKeyImpl> p) : impl_(std::move(p)) {}
SigningKey::~SigningKey() = default;
SigningKey::SigningKey(SigningKey &&) noexcept = default;
SigningKey &SigningKey::operator=(SigningKey &&) noexcept = default;
SigningKey SigningKey::FromPem(const std::string &, const std::string &, const std::string &) {
	throw XadesError("key_invalid", "not implemented");
}
SigningKey SigningKey::FromPkcs12(ByteView, const std::string &) { throw XadesError("key_invalid", "not implemented"); }
std::string SigningKey::subject() const { return std::string(); }
std::string SigningKey::not_after() const { return std::string(); }
std::vector<std::string> DefaultSignRoots() { return {}; }
std::string Sign(ByteView, const SigningKey &, const SignOptions &, const ParseContext *) {
	throw XadesError("malformed", "not implemented");
}

} // namespace xades
} // namespace edi
