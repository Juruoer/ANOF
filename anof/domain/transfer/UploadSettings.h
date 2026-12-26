#pragma once

#include <anof/core/Clock.h>
#include <anof/core/Page.h>

namespace anof {
using UserActiveLimit = Quantity<struct UserActiveLimitTag, 1, 100000>;
using InstanceActiveLimit = Quantity<struct InstanceActiveLimitTag, 0, 100000>;
using UploadRecordLimit = Quantity<struct UploadRecordLimitTag, 0, 2147483647>;
using UploadDays = Quantity<struct UploadDaysTag, 1, 3650>;

struct UploadCapacityLimits {
    UserActiveLimit activeUser = UserActiveLimit::from(128).value();
    InstanceActiveLimit activeInstance;
    UploadRecordLimit recordsUser;
    UploadRecordLimit recordsInstance;
};
struct UploadLifetimePolicy {
    UploadDays idle = UploadDays::from(7).value();
    UploadDays lifetime = UploadDays::from(30).value();
    UploadDays retention = UploadDays::from(7).value();
    bool valid() const noexcept { return idle.value() <= lifetime.value(); }
};
struct UploadSettings {
    UploadCapacityLimits capacity;
    UploadLifetimePolicy time;
    PageSize scanBatch = PageSize::from(64).value();
    PageSize pruneBatch = PageSize::from(100).value();
};
struct UploadDeadline {
    UploadDays idle;
    UtcTime absolute;
};
Result<UploadDeadline> makeUploadDeadline(UtcTime created, const UploadLifetimePolicy&);
Result<UtcTime> uploadExpiry(UtcTime created, UtcTime progress, const UploadDeadline&);
Result<UtcTime> earliestForgetTime(UtcTime terminal, UploadDays retention);
}  // namespace anof
