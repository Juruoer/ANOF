// 封装会话令牌摘要，供持久化查询与身份匹配使用。

#pragma once

#include <array>
#include <cstdint>

namespace anof {

/// 用于持久化和查找会话的摘要，不是可提交的访问令牌。
class SessionDigest {
public:
    /// 持久化会话摘要的 32 字节表示，不能作为令牌提交。
    using Bytes = std::array<std::uint8_t, 32>;
    explicit SessionDigest(Bytes bytes) : bytes_(bytes) {}
    const Bytes& bytes() const noexcept { return bytes_; }
    friend bool operator==(const SessionDigest& a, const SessionDigest& b) noexcept { return a.bytes_ == b.bytes_; }
    friend bool operator!=(const SessionDigest& a, const SessionDigest& b) noexcept { return !(a == b); }

private:
    Bytes bytes_;
};

}  // namespace anof
