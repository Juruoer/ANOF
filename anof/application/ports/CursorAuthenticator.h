#pragma once
#include <anof/core/Result.h>
#include <anof/domain/browse/Listing.h>

#include <array>
#include <string_view>

namespace anof {
using CursorTag = std::array<std::uint8_t, 32>;
inline constexpr std::size_t kCursorKeyBytes = 32;
// sizeof包含域分隔末尾的NUL；签名时先输入此串，再输入原始payload。
inline constexpr std::string_view kCursorAuthenticationDomain{ "ANOF/listing-cursor/v2", sizeof("ANOF/listing-cursor/v2") };
// 实例启动时生成独立随机密钥；同实例所有列表共享，重启即失效，不持久化或由用户配置。
// 适配器使用HMAC-SHA256、独立域分隔前缀和常量时间比较；无磁盘/网络/密码哈希工作。
// sign/verify拒绝空或超1472字节payload；wire编码/JSON严格解析属于transport。
// 签名正确不表示身份有效：应用仍校验实例、用户、查询绑定并在当前快照鉴权。
class CursorAuthenticator {
public:
    virtual ~CursorAuthenticator() = default;
    virtual Result<CursorTag> sign(std::string_view payload) const = 0;
    virtual Result<bool> verify(std::string_view payload, const CursorTag&) const = 0;
};
}  // namespace anof
