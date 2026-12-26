#pragma once

#include <anof/application/RequestContext.h>
#include <anof/application/ports/TaskDispatcher.h>
#include <anof/domain/instance/QuotaDefaults.h>
#include <anof/domain/transfer/InstanceTransferLimits.h>

namespace anof {
struct GetQuotaDefaults {};
struct SetQuotaDefaults {
    QuotaDefaultsTag expected;
    QuotaDefaults value;
};
struct GetInstanceTransferLimits {};

// 三项操作均须验证当前管理员身份。拒绝投递不回调，接纳后在所属循环异步完成一次。
class AdminResourceDispatcher {
public:
    virtual ~AdminResourceDispatcher() = default;
    virtual TaskSubmission submit(RequestContext, GetQuotaDefaults, Completion<QuotaDefaultsView>) = 0;
    virtual TaskSubmission submit(RequestContext, SetQuotaDefaults, Completion<QuotaDefaultsView>) = 0;
    virtual TaskSubmission submit(RequestContext, GetInstanceTransferLimits, Completion<InstanceTransferLimits>) = 0;
};
}  // namespace anof
