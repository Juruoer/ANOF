#include <anof/infrastructure/crypto/SodiumCursorAuthenticator.h>
#include <anof/infrastructure/crypto/internal/CursorAuthentication.h>
#include <anof/infrastructure/crypto/internal/SecretBuffer.h>
#include <anof/infrastructure/crypto/internal/SodiumSupport.h>

#include <new>

namespace anof::infrastructure::crypto {
Result<CursorTag> detail::authenticateCursor(const std::array<unsigned char, kCursorKeyBytes>& key, std::string_view payload) {
    if (payload.empty() || payload.size() > kListingCursorPayloadBytes) return ErrorCode::InvalidArgument;
    detail::SecretBuffer<crypto_auth_hmacsha256_state, 1> state;
    CursorTag tag{};
    // 认证域包含约定的末尾零字节，不能改用按空字符截断的字符串长度。
    const auto& domain = kCursorAuthenticationDomain;
    if (crypto_auth_hmacsha256_init(state.bytes.data(), key.data(), key.size()) != 0 ||
        crypto_auth_hmacsha256_update(state.bytes.data(),
                                      reinterpret_cast<const unsigned char*>(domain.data()), domain.size()) != 0 ||
        crypto_auth_hmacsha256_update(state.bytes.data(),
                                      reinterpret_cast<const unsigned char*>(payload.data()), payload.size()) != 0 ||
        crypto_auth_hmacsha256_final(state.bytes.data(), tag.data()) != 0)
        return ErrorCode::InternalError;
    return tag;
}
namespace {
/// 为同一次启动内的分页游标生成并验证认证标签。创建时生成密钥，签名和验证须使用同一认证器。
class SodiumCursorAuthenticator final : public CursorAuthenticator {
public:
    SodiumCursorAuthenticator() { randombytes_buf(key_.bytes.data(), key_.bytes.size()); }
    Result<CursorTag> sign(std::string_view payload) const override {
        return detail::authenticateCursor(key_.bytes, payload);
    }
    Result<bool> verify(std::string_view payload, const CursorTag& tag) const override {
        auto expected = sign(payload);
        if (!expected) return expected.error();
        return sodium_memcmp(expected.value().data(), tag.data(), tag.size()) == 0;
    }

private:
    detail::SecretBuffer<unsigned char, kCursorKeyBytes> key_;
};
static_assert(kCursorKeyBytes == crypto_auth_hmacsha256_KEYBYTES);
static_assert(std::tuple_size<CursorTag>::value == crypto_auth_hmacsha256_BYTES);
}  // namespace
Result<std::unique_ptr<CursorAuthenticator>> makeSodiumCursorAuthenticator() {
    auto initialized = detail::initializeSodium();
    if (!initialized) return initialized.error();
    try {
        return std::unique_ptr<CursorAuthenticator>(new SodiumCursorAuthenticator);
    } catch (const std::bad_alloc&) {
        return ErrorCode::InternalError;
    }
}
}  // namespace anof::infrastructure::crypto
