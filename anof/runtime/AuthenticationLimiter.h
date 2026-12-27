// 为认证请求维护有界的限流记录与时间来源。

#pragma once
#include <anof/domain/identity/AuthenticationSource.h>
#include <anof/domain/identity/IdentityValues.h>

#include <chrono>
#include <optional>
#include <vector>

namespace anof::runtime {
/// 按全局、来源及来源与登录名的组合限制认证尝试频率，使用单调时间补充预算。
/// 仅在所属事件循环调用。表满时拒绝新增条目，避免通过逐出活跃条目重置预算。
class AuthenticationLimiter {
public:
    /// 用单调时间计算补充量，系统校时不会重置认证预算。
    using Time = std::chrono::steady_clock::time_point;

    /// 容量范围为 2 到 1024，按记录计数，同一来源及其每个登录名组合各占一条。
    explicit AuthenticationLimiter(std::size_t capacity = 1024);

    /// 同时检查全局、来源和来源与登录名组合的额度，全部满足才扣减。
    bool allow(AuthenticationSource source, const LoginName& login, Time now);

private:
    /// 登录名缺省表示整个来源共用的预算，另存最近使用时刻供回收。
    struct Entry {
        AuthenticationSource source;
        std::optional<std::string> login;
        double tokens;
        Time updated, used;
    };
    std::size_t capacity_;
    std::vector<Entry> entries_;
    double global_ = 16;
    std::optional<Time> updated_;
};
}  // namespace anof::runtime
