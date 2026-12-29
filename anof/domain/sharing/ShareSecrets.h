// 用不同的类型隔离链接秘密、短期访问令牌和持久化材料。
#pragma once
#include <anof/domain/identity/Secrets.h>

#include <array>
#include <vector>
namespace anof {
/// 两类令牌都用 32 个随机字节的规范 Base64URL 文本，但不能互换用途。
/// 底层缓冲随对象擦除，view 仅在持有者未移动且存活期间有效。
template <class Purpose>
class ShareSecret {
public:
    /// 只校验规范编码。通过检查不表示已经授权。
    static Result<ShareSecret> parse(std::string_view text) {
        auto checked = SecretToken::session(text);
        if (!checked) return checked.error();
        return ShareSecret(std::move(checked).value());
    }
    std::string_view view() const noexcept { return text_.view(); }

private:
    explicit ShareSecret(SecretToken text) : text_(std::move(text)) {}
    SecretToken text_;
};
/// 长期链接秘密，仅在创建、回看及兑换时传输。
using ShareToken = ShareSecret<struct ShareLinkPurpose>;
/// 仅用于访问指定分享，重启后必须重新兑换。
using VisitToken = ShareSecret<struct ShareVisitPurpose>;
/// 标识用于回看链接的实例密钥，不含密钥本身。
struct ShareKeyId {
    std::array<std::uint8_t, 32> bytes;
};
/// 在持久化记录中核对链接的摘要，不能当作链接令牌。
struct ShareDigest {
    std::array<std::uint8_t, 32> bytes;
};
/// 仅由进程内访问会话表使用。
struct VisitDigest {
    std::array<std::uint8_t, 32> bytes;
};
/// 已绑定实例与分享标识的封装字节，由适配器检查格式和真实性。
struct SealedShare {
    std::vector<std::uint8_t> bytes;
};
}  // namespace anof
