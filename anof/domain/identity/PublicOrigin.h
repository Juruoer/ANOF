// 将对外服务来源与受信回环代理地址分开校验。

#pragma once
#include <anof/core/Result.h>

#include <string>
#include <string_view>
#include <utility>

namespace anof {
/// 固定HTTPS origin；值不携带HTTP请求、JSON或代理库类型。
class PublicOrigin {
public:
    /// 解析对外服务使用的 HTTPS 来源，不接受任意请求地址。
    static Result<PublicOrigin> parse(std::string_view);
    const std::string& value() const noexcept { return value_; }

private:
    explicit PublicOrigin(std::string value) : value_(std::move(value)) {}
    std::string value_;
};

/// 检查代理地址是否满足受信回环地址约束。
bool isTrustedLoopbackProxy(std::string_view) noexcept;
}  // namespace anof
