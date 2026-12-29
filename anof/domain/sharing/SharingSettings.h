// 分享配置的字段边界与默认值。运行中的名额计数独立于这些设置。
#pragma once
#include <anof/core/Quantity.h>
#include <anof/domain/transfer/TransferPolicySettings.h>
namespace anof {
/// 链接有效期和历史保留期均按整天配置，不支持永久链接。
using ShareDays = Quantity<struct ShareDaysTag, 1, 3650>;
/// 同一所有者可同时维持的活动链接数。
using UserShareLimit = Quantity<struct UserShareLimitTag, 1, 100000>;
/// 所有用户共用的活动链接上限。
using InstanceShareLimit = Quantity<struct InstanceShareLimitTag, 1, 1000000>;
/// 访问资格从签发起的最长寿命，实际还要受链接到期时间约束。
using VisitMinutes = Quantity<struct VisitMinutesTag, 1, 10080>;
/// 全部匿名下载共享的 KiB/s 上限，不允许用零关闭限速。
using AnonymousDownloadRate = Quantity<struct AnonymousDownloadRateTag, 1, 1048576>;

/// 启动时读取的分享策略。收紧额度只影响新准入，不改已签发链接的到期时刻。
struct SharingSettings {
    ShareDays defaultExpirationDays = ShareDays::from(7).value();
    ShareDays maxExpirationDays = ShareDays::from(365).value();
    UserShareLimit maxActiveSharesPerUser = UserShareLimit::from(1000).value();
    InstanceShareLimit maxActiveSharesTotal = InstanceShareLimit::from(10000).value();
    ShareDays shareHistoryRetentionDays = ShareDays::from(30).value();
    VisitMinutes accessSessionLifetimeMinutes = VisitMinutes::from(120).value();
    TransferCount maxConcurrentAnonymousDownloads = TransferCount::from(2).value();
    AnonymousDownloadRate maxAnonymousDownloadRateKibS = AnonymousDownloadRate::from(1024).value();

    /// 个人名额和匿名池可以高于实例上限，准入时取交集。
    bool valid() const noexcept { return defaultExpirationDays.value() <= maxExpirationDays.value(); }
};
}  // namespace anof
