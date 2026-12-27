// 提交注册默认额度读写和实例传输限制查询。

#pragma once

#include <anof/application/RequestContext.h>
#include <anof/application/ports/TaskDispatcher.h>
#include <anof/domain/instance/QuotaDefaults.h>
#include <anof/domain/transfer/InstanceTransferLimits.h>

namespace anof {
/// 查询创建新账户时采用的默认额度。
struct GetQuotaDefaults {};

/// 按版本更新新账户默认额度，既有账户不随之调整。
struct SetQuotaDefaults {
    QuotaDefaultsTag expected;
    QuotaDefaults value;
};

/// 查询实例级传输保护和默认策略。
struct GetInstanceTransferLimits {};

/// 异步查询实例资源和管理注册默认额度。
/// 三项操作均须验证当前管理员身份。拒绝投递不回调，接纳后在所属循环异步完成一次。
class AdminResourceDispatcher {
public:
    virtual ~AdminResourceDispatcher() = default;

    /// 异步查询创建新账户时采用的默认额度。
    virtual TaskSubmission submit(RequestContext, GetQuotaDefaults, Completion<QuotaDefaultsView>) = 0;

    /// 按版本更新新账户默认额度，既有账户不随之调整。
    virtual TaskSubmission submit(RequestContext, SetQuotaDefaults, Completion<QuotaDefaultsView>) = 0;

    /// 异步查询实例级传输保护和默认策略。
    virtual TaskSubmission submit(RequestContext, GetInstanceTransferLimits, Completion<InstanceTransferLimits>) = 0;
};
}  // namespace anof
