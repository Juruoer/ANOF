// 在停机且持有实例锁时查询或调整在册账户上限。

#pragma once

#include <anof/application/ports/OfflineInstanceAccess.h>
#include <anof/domain/identity/IdentityValues.h>

namespace anof {
/// 将实例账户上限与当前占用一起返回。
struct UserLimitSnapshot {
    UserLimit limit;
    UserCount occupied;
};

/// 返回调整后的限制和本次是否实际改变设置。
struct UserLimitChange {
    UserLimitSnapshot current;
    bool changed;
};

/// 供停机管理命令核对账户占用并调整实例上限。
class OfflineUserLimit {
public:
    virtual ~OfflineUserLimit() = default;

    /// 在实例锁保护下读取上限与当前占用。
    virtual MaintenanceResult<UserLimitSnapshot> read(const MaintenanceContext&, const InstanceLease&) = 0;

    /// 在同一事务内重计在册人数、校验新上限并保存变更和本地审计。
    virtual MaintenanceResult<UserLimitChange> set(const MaintenanceContext&, const InstanceLease&, UserLimit) = 0;
};
}  // namespace anof
