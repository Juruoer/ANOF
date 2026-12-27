#include <anof/infrastructure/crypto/internal/InviteProtection.h>
#include <anof/infrastructure/crypto/internal/SodiumSupport.h>

namespace anof::infrastructure::crypto::detail {
InviteKeyId identify(InstanceId instance, const InviteKey& key) {
    const auto prefix = "ANOF:invite-key:v1:" + instance.toString();
    crypto_hash_sha256_state state;
    crypto_hash_sha256_init(&state);
    crypto_hash_sha256_update(&state, reinterpret_cast<const unsigned char*>(prefix.data()), prefix.size());
    crypto_hash_sha256_update(&state, key.bytes.data(), key.bytes.size());
    InviteKeyId id{};
    crypto_hash_sha256_final(&state, id.bytes.data());
    sodium_memzero(&state, sizeof(state));
    return id;
}

namespace {
/// 核对展示前缀和随机部分的摘要，拒绝不规范的等价表示。
bool matches(std::string_view token, const InviteDigest& digest) {
    constexpr std::string_view prefix = "anof_invite_";
    if (token.size() != SealedInvite::tokenSize || token.substr(0, prefix.size()) != prefix) return false;
    auto actual = digestBearerWith(token.substr(prefix.size()), crypto_hash_sha256);
    return actual && sodium_memcmp(actual.value().bytes().data(), digest.bytes().data(), digest.bytes().size()) == 0;
}

/// 使用实例邀请密钥封装和解封邀请凭据。对象保存实例身份和密钥副本，密文不能跨实例或邀请互换。
class Protection final : public InviteProtection {
    InstanceId instance_;
    InviteKey key_;
    InviteKeyId id_;

    /// 将二进制摘要按完整长度加入认证数据，保留其中的零字节。
    std::string associated(InviteId invite, const InviteDigest& digest) const {
        auto data = "ANOF:invite:v1:" + instance_.toString() + invite.toString();
        data.append(reinterpret_cast<const char*>(digest.bytes().data()), digest.bytes().size());
        return data;
    }

public:
    Protection(InstanceId instance, const InviteKey& key) : instance_(instance), id_(identify(instance, key)) {
        key_.bytes = key.bytes;
    }
    InstanceId instance() const noexcept override { return instance_; }
    InviteKeyId keyId() const noexcept override { return id_; }

    /// 先验证凭据和摘要相符，再使用新随机数封装。
    Result<SealedInvite> seal(InviteId invite, const SecretToken& token, const InviteDigest& digest) const override {
        if (!matches(token.view(), digest)) return ErrorCode::InvalidArgument;
        const auto aad = associated(invite, digest);
        SealedInvite::Bytes bytes{ SealedInvite::version };
        auto* nonce = bytes.data() + 1;
        randombytes_buf(nonce, SealedInvite::nonceSize);
        if (crypto_aead_xchacha20poly1305_ietf_encrypt(nonce + SealedInvite::nonceSize, nullptr,
                                                       reinterpret_cast<const unsigned char*>(token.view().data()), token.view().size(),
                                                       reinterpret_cast<const unsigned char*>(aad.data()), aad.size(), nullptr, nonce, key_.bytes.data()))
            return ErrorCode::InternalError;
        return SealedInvite::from(bytes);
    }

    /// 解封邀请凭据并返回自有令牌。认证及明文摘要复核均须成功。
    Result<SecretToken> open(InviteId invite, const SealedInvite& sealed, const InviteDigest& digest) const override {
        const auto aad = associated(invite, digest);
        const auto* nonce = sealed.bytes().data() + 1;
        SecretBuffer<unsigned char, SealedInvite::tokenSize> plain;
        if (crypto_aead_xchacha20poly1305_ietf_decrypt(plain.bytes.data(), nullptr, nullptr,
                                                       nonce + SealedInvite::nonceSize, SealedInvite::tokenSize + SealedInvite::tagSize,
                                                       reinterpret_cast<const unsigned char*>(aad.data()), aad.size(), nonce, key_.bytes.data()))
            return ErrorCode::IntegrityError;
        std::string_view token(reinterpret_cast<const char*>(plain.bytes.data()), plain.bytes.size());
        // 认证标签确认记录与附加数据匹配，仍要检查解出的凭据本身能否得到查询摘要。
        if (!matches(token, digest)) return ErrorCode::IntegrityError;
        return SecretToken::invite(token);
    }
};
}  // namespace

std::unique_ptr<InviteProtection> protect(InstanceId instance, const InviteKey& key) {
    return std::make_unique<Protection>(instance, key);
}
}  // namespace anof::infrastructure::crypto::detail
