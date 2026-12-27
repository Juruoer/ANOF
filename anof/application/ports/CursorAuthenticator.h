// 为翻页位置及查询绑定签名，并在继续读取前验证游标。

#pragma once
#include <anof/core/Result.h>
#include <anof/domain/browse/Listing.h>

#include <array>
#include <string_view>

namespace anof {
/// 用于检查游标载荷是否被改变的认证标记。
using CursorTag = std::array<std::uint8_t, 32>;
inline constexpr std::size_t kCursorKeyBytes = 32;
// sizeof包含域分隔末尾的NUL；签名时先输入此串，再输入原始payload。
inline constexpr std::string_view kCursorAuthenticationDomain{ "ANOF/listing-cursor/v2", sizeof("ANOF/listing-cursor/v2") };

/// 实例启动时生成独立随机密钥；同实例所有列表共享，重启即失效，不持久化或由用户配置。
/// 适配器使用HMAC-SHA256、独立域分隔前缀和常量时间比较；无磁盘/网络/密码哈希工作。
/// sign/verify拒绝空或超1472字节payload；wire编码/JSON严格解析属于transport。
/// 签名正确不表示身份有效：应用仍校验实例、用户、查询绑定并在当前快照鉴权。
class CursorAuthenticator {
public:
    virtual ~CursorAuthenticator() = default;

    /// 为已经编码的游标载荷生成认证标记。
    virtual Result<CursorTag> sign(std::string_view payload) const = 0;

    /// 验证载荷与标记是否匹配，查询范围和当前权限仍须另行核对。
    virtual Result<bool> verify(std::string_view payload, const CursorTag&) const = 0;
};
}  // namespace anof
