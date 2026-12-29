#include <anof/domain/sharing/Share.h>

namespace anof {
namespace {
/// 配置的天数上限保证能安全转换为微秒，仍需检查加上数据库时间后的范围。
Result<UtcTime> afterDays(UtcTime start, ShareDays days) {
    auto delta = std::chrono::hours(24 * days.value());
    if (start > UtcTime::max() - delta) return ErrorCode::InvalidArgument;
    return start + delta;
}
}  // namespace
Result<UtcTime> shareExpiry(UtcTime now, std::optional<ShareDays> days, const SharingSettings& s) {
    auto duration = days.value_or(s.defaultExpirationDays);
    if (!s.valid() || duration.value() > s.maxExpirationDays.value()) return ErrorCode::InvalidArgument;
    return afterDays(now, duration);
}
bool ShareInfo::validLifecycle() const noexcept {
    if (expiresAt <= createdAt) return false;
    if (!invalidation) return true;
    const auto& event = *invalidation;
    if (event.reason == ShareState::Expired) return event.at == expiresAt;
    return (event.reason == ShareState::Revoked || event.reason == ShareState::Restored) &&
           event.at >= createdAt && event.at < expiresAt;
}
ShareState ShareInfo::state(UtcTime now) const noexcept {
    if (invalidation) return invalidation->reason;
    return now >= expiresAt ? ShareState::Expired : ShareState::Active;
}
Result<ShareInvalidation> ShareInfo::invalidate(ShareState reason, UtcTime now) const {
    if (reason == ShareState::Active) return ErrorCode::InvalidArgument;
    if (invalidation) return *invalidation;
    if (now >= expiresAt) return ShareInvalidation{ ShareState::Expired, expiresAt };
    if (reason != ShareState::Revoked && reason != ShareState::Restored) return ErrorCode::InvalidArgument;
    return ShareInvalidation{ reason, std::max(createdAt, now) };
}
Result<std::optional<UtcTime>> ShareInfo::forgetAfter(UtcTime now, ShareDays retention) const {
    if (state(now) == ShareState::Active) return std::optional<UtcTime>{};
    auto until = afterDays(invalidation ? invalidation->at : expiresAt, retention);
    if (!until) return until.error();
    return std::optional<UtcTime>{ until.value() };
}
Result<UtcTime> visitExpiry(const ShareInfo& share, UtcTime now, VisitMinutes minutes) {
    if (now < share.createdAt || share.state(now) != ShareState::Active) return ErrorCode::NotFound;
    auto delta = std::chrono::minutes(minutes.value());
    if (now > UtcTime::max() - delta) return share.expiresAt;
    return std::min(now + delta, share.expiresAt);
}
}  // namespace anof
