// 区分登录名、显示名、秘密输入和已编码凭据，限制其构造与传递方式。

#pragma once

#include <anof/core/Quantity.h>
#include <anof/domain/identity/SessionDigest.h>

#include <array>
#include <string>
#include <string_view>
#include <utility>

namespace anof {
/// 标识密码快照版本，防止用旧验密结果覆盖新密码。
using PasswordVersion = Quantity<struct PasswordVersionTag, 1>;

/// 实例可容纳的账户上限，取值 1 至 10000。
using UserLimit = Quantity<struct UserLimitTag, 1, 10000>;

/// 用于与实例账户上限比较的实际计数。
using UserCount = Quantity<struct UserCountTag>;

/// 会话计数，是否仅计有效会话由查询决定。
using SessionCount = Quantity<struct SessionCountTag>;

/// 邀请已被使用的次数，新邀请从零开始。
using InviteUseCount = Quantity<struct InviteUseCountTag, 0, 10000>;

/// 单个邀请可供成功注册的最大次数。
using InviteUseLimit = Quantity<struct InviteUseLimitTag, 1, 10000>;

/// 区分凭据的签发和使用方式，校验时须匹配。
enum class CredentialMode { Bearer = 0,
                            Cookie = 1 };

/// 将令牌摘要与提交方式绑定，供会话验证使用。
struct SessionCredential {
    SessionDigest digest;
    CredentialMode mode;
};

/// 用于查找邀请的摘要，不能作为邀请码使用。
class InviteDigest {
public:
    /// 邀请检索摘要的二进制形式，与受保护的邀请码记录分开保存。
    using Bytes = std::array<std::uint8_t, 32>;
    explicit InviteDigest(Bytes bytes) : bytes_(bytes) {}
    const Bytes& bytes() const noexcept { return bytes_; }
    friend bool operator==(const InviteDigest& a, const InviteDigest& b) noexcept { return a.bytes_ == b.bytes_; }
    friend bool operator!=(const InviteDigest& a, const InviteDigest& b) noexcept { return !(a == b); }

private:
    Bytes bytes_;
};

/// 校验后的登录标识，与可变的显示名称分开保存。
class LoginName {
public:
    /// 校验登录名并将 ASCII 大写字母统一转换为小写，查重使用规范化后的值。
    static Result<LoginName> parse(std::string_view text);
    const std::string& value() const noexcept { return value_; }
    friend bool operator==(const LoginName& a, const LoginName& b) { return a.value_ == b.value_; }

private:
    explicit LoginName(std::string text) : value_(std::move(text)) {}
    std::string value_;
};

/// 面向用户展示的名称，不作为账户的唯一标识。
class DisplayName {
public:
    /// 保留显示名称原文，拒绝空串、控制字符和超过 128 字节的输入。
    static Result<DisplayName> parse(std::string_view text);
    const std::string& value() const noexcept { return value_; }

private:
    explicit DisplayName(std::string text) : value_(std::move(text)) {}
    std::string value_;
};
}  // namespace anof
