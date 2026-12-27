// 定义上传记录容量、活动期限和后台扫描批量，供登记与清理共用。

#pragma once

#include <anof/core/Clock.h>
#include <anof/core/Page.h>

namespace anof {
/// 限制一个账户尚未结束的上传任务数。
using UserActiveLimit = Quantity<struct UserActiveLimitTag, 1, 100000>;

/// 限制整个实例的活动上传数，与正在写入的流数分开计算。
using InstanceActiveLimit = Quantity<struct InstanceActiveLimitTag, 0, 100000>;

/// 限制保留的上传记录总数，零表示不设上限。
using UploadRecordLimit = Quantity<struct UploadRecordLimitTag, 0, 2147483647>;

/// 上传期限使用的天数，转换为时刻时还要检查溢出。
using UploadDays = Quantity<struct UploadDaysTag, 1, 3650>;

/// 单用户活动上限必须为正。其他三个上限为零时跳过对应检查，仍执行其余限制。
struct UploadCapacityLimits {
    UserActiveLimit activeUser = UserActiveLimit::from(128).value();
    InstanceActiveLimit activeInstance;
    UploadRecordLimit recordsUser;
    UploadRecordLimit recordsInstance;
};

/// 区分无进展期限、最长活动期和终态记录保留期。
struct UploadLifetimePolicy {
    UploadDays idle = UploadDays::from(7).value();
    UploadDays lifetime = UploadDays::from(30).value();
    UploadDays retention = UploadDays::from(7).value();

    /// 空闲期不得超过任务总寿命。
    bool valid() const noexcept { return idle.value() <= lifetime.value(); }
};

/// 登记时使用的容量和期限规则，以及后台扫描和裁剪的单批大小。
struct UploadSettings {
    UploadCapacityLimits capacity;
    UploadLifetimePolicy time;
    PageSize scanBatch = PageSize::from(64).value();
    PageSize pruneBatch = PageSize::from(100).value();
};

/// 登记时固定空闲期和绝对截止时间。进度只能延长空闲期限，不能推迟绝对截止时间。
struct UploadDeadline {
    UploadDays idle;
    UtcTime absolute;
};

/// 以创建时间为基准固定任务的绝对截止时间。
Result<UploadDeadline> makeUploadDeadline(UtcTime created, const UploadLifetimePolicy&);

/// 取空闲超时与绝对截止时间中较早的一项。
Result<UtcTime> uploadExpiry(UtcTime created, UtcTime progress, const UploadDeadline&);

/// 计算终态记录最早可移除的时刻，实际移除还须确认清理完成。
Result<UtcTime> earliestForgetTime(UtcTime terminal, UploadDays retention);
}  // namespace anof
