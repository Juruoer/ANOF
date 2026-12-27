// 为管理员提供注册默认额度的条件替换和实例传输限制查询。

#pragma once

#include <anof/application/ports/AdminResourceDispatcher.h>
#include <anof/application/ports/MetadataStore.h>

namespace anof {
/// 为管理员查询实例资源和调整新成员的默认额度。
/// 实例传输限制来自启动时的配置快照。注册默认额度在请求事务内读取，修改不会重写已有成员的额度。
class AdminResourceService {
public:
    AdminResourceService(MetadataStore& store, Clock& clock, InstanceTransferLimits limits)
        : store_(store), clock_(clock), limits_(limits) {}

    /// 查询创建新账户时采用的默认额度。
    Result<QuotaDefaultsView> execute(const RequestContext&, GetQuotaDefaults);

    /// 按版本更新新账户默认额度，既有账户不随之调整。
    Result<QuotaDefaultsView> execute(const RequestContext&, const SetQuotaDefaults&);

    /// 查询实例级传输保护和默认策略。
    Result<InstanceTransferLimits> execute(const RequestContext&, GetInstanceTransferLimits);

private:
    MetadataStore& store_;
    Clock& clock_;
    InstanceTransferLimits limits_;
};
}  // namespace anof
