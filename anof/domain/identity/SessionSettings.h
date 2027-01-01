// 启动配置只决定新登录的名额和到期时刻，重启不重算已有会话。
#pragma once

#include <anof/core/Clock.h>
#include <anof/core/Quantity.h>

#include <chrono>
#include <cstdint>

namespace anof {
/// 登录会话的固定寿命，按整天设置。
using SessionLifetimeDays = Quantity<struct SessionLifetimeDaysTag, 1, 365>;
/// 列表按硬上限分配，即使重启后调低了签发上限，也能列全已有会话。
inline constexpr std::int64_t kSessionListLimit = 128;
using ActiveSessionLimit = Quantity<struct ActiveSessionLimitTag, 1, kSessionListLimit>;

/// Cookie 和 Bearer 合用的账户登录策略，分享访问会话另计。
struct SessionSettings {
    SessionLifetimeDays lifetimeDays = SessionLifetimeDays::from(7).value();
    ActiveSessionLimit maxActivePerUser = ActiveSessionLimit::from(32).value();

    /// 从本次签发时刻计算到期时间，拒绝无法表示的 UTC 时刻。
    Result<UtcTime> expiresAt(UtcTime issued) const {
        const auto duration = std::chrono::hours(24 * lifetimeDays.value());
        if (issued > UtcTime::max() - duration) return ErrorCode::IntegrityError;
        return issued + duration;
    }
};
}  // namespace anof
