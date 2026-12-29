#include <anof/infrastructure/crypto/internal/RandomUuid.h>
#include <anof/infrastructure/crypto/internal/ShareProtection.h>

namespace anof::infrastructure::crypto::detail {
ShareKeyId identifyShare(InstanceId instance, const ShareKey& key) {
    const auto input = "ANOF:share-key:v1:" + instance.toString();
    ShareKeyId id{};
    crypto_generichash(id.bytes.data(), id.bytes.size(), reinterpret_cast<const unsigned char*>(input.data()), input.size(), key.bytes.data(), key.bytes.size());
    return id;
}
namespace {
constexpr size_t tokenSize = 43;
constexpr size_t nonceSize = crypto_aead_xchacha20poly1305_ietf_NPUBBYTES;
constexpr size_t sealedSize = 1 + nonceSize + tokenSize + crypto_aead_xchacha20poly1305_ietf_ABYTES;
/// 从独立随机字节生成规范文本，中间缓冲在移交后擦除。
template <class T>
Result<T> token() {
    SecretBuffer<unsigned char, 32> bytes;
    SecretBuffer<char, tokenSize + 1> encoded;
    randombytes_buf(bytes.bytes.data(), bytes.bytes.size());
    sodium_bin2base64(encoded.bytes.data(), encoded.bytes.size(), bytes.bytes.data(), bytes.bytes.size(), sodium_base64_VARIANT_URLSAFE_NO_PADDING);
    return T::parse({ encoded.bytes.data(), tokenSize });
}
/// 对两类令牌分域计算索引，避免同一文本跨用途查找。
template <class Digest>
Digest digest(unsigned char purpose, std::string_view text) {
    SecretBuffer<unsigned char, tokenSize + 1> input;
    input.bytes[0] = purpose;
    std::copy(text.begin(), text.end(), input.bytes.begin() + 1);
    Digest d{};
    crypto_hash_sha256(d.bytes.data(), input.bytes.data(), input.bytes.size());
    return d;
}
/// 持有已验证的实例密钥副本，签发、回看及会话摘要均不访问文件。
class Protection final : public ShareProtection {
    InstanceId instance_;
    ShareKey key_;
    ShareKeyId id_;
    std::string aad(ShareId id, const ShareDigest& d) const {
        auto data = "ANOF:share:v1:" + instance_.toString() + id.toString();
        data.append(reinterpret_cast<const char*>(id_.bytes.data()), id_.bytes.size());
        data.append(reinterpret_cast<const char*>(d.bytes.data()), d.bytes.size());
        return data;
    }

public:
    Protection(InstanceId i, const ShareKey& key) : instance_(i), id_(identifyShare(i, key)) { key_.bytes = key.bytes; }
    InstanceId instance() const noexcept override { return instance_; }
    ShareKeyId keyId() const noexcept override { return id_; }
    Result<IssuedShare> issue() const override {
        std::array<unsigned char, 16> random{};
        randombytes_buf(random.data(), random.size());
        auto id = uuidFromRandomBytes<ShareId>(random);
        auto secret = token<ShareToken>();
        if (!id || !secret) return ErrorCode::InternalError;
        auto text = secret.value().view();
        auto d = digest<ShareDigest>(1, text);
        auto data = aad(id.value(), d);
        SealedShare sealed;
        sealed.bytes.resize(sealedSize);
        sealed.bytes[0] = 1;
        auto* nonce = sealed.bytes.data() + 1;
        randombytes_buf(nonce, nonceSize);
        if (crypto_aead_xchacha20poly1305_ietf_encrypt(nonce + nonceSize, nullptr, reinterpret_cast<const unsigned char*>(text.data()), text.size(), reinterpret_cast<const unsigned char*>(data.data()), data.size(), nullptr, nonce, key_.bytes.data())) return ErrorCode::InternalError;
        return IssuedShare{ id.value(), std::move(secret).value(), d, std::move(sealed) };
    }
    Result<bool> matches(const ShareToken& t, const ShareDigest& d) const override {
        if (t.view().size() != tokenSize) return ErrorCode::InvalidArgument;
        auto actual = digest<ShareDigest>(1, t.view());
        return sodium_memcmp(actual.bytes.data(), d.bytes.data(), d.bytes.size()) == 0;
    }
    Result<ShareToken> reveal(ShareId id, const SealedShare& sealed, const ShareDigest& d) const override {
        if (sealed.bytes.size() != sealedSize || sealed.bytes[0] != 1) return ErrorCode::IntegrityError;
        auto data = aad(id, d);
        auto* nonce = sealed.bytes.data() + 1;
        SecretBuffer<unsigned char, tokenSize> plain;
        if (crypto_aead_xchacha20poly1305_ietf_decrypt(plain.bytes.data(), nullptr, nullptr, nonce + nonceSize, sealedSize - 1 - nonceSize, reinterpret_cast<const unsigned char*>(data.data()), data.size(), nonce, key_.bytes.data())) return ErrorCode::IntegrityError;
        auto value = ShareToken::parse({ reinterpret_cast<const char*>(plain.bytes.data()), tokenSize });
        if (!value || !matches(value.value(), d).value()) return ErrorCode::IntegrityError;
        return value;
    }
    Result<IssuedVisit> issueVisit() const override {
        auto t = token<VisitToken>();
        if (!t) return t.error();
        auto d = visitDigest(t.value());
        if (!d) return d.error();
        return IssuedVisit{ std::move(t).value(), d.value() };
    }
    Result<VisitDigest> visitDigest(const VisitToken& t) const override {
        if (t.view().size() != tokenSize) return ErrorCode::InvalidArgument;
        return digest<VisitDigest>(2, t.view());
    }
};
}  // namespace
std::unique_ptr<ShareProtection> protectShare(InstanceId id, const ShareKey& key) { return std::make_unique<Protection>(id, key); }
}  // namespace anof::infrastructure::crypto::detail
