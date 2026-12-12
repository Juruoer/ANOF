#pragma once

#include <anof/application/ports/OfflineInstanceAccess.h>
#include <anof/domain/identity/IdentityValues.h>

namespace anof {
struct UserLimitSnapshot {
    UserLimit limit;
    UserCount occupied;
};
struct UserLimitChange {
    UserLimitSnapshot current;
    bool changed;
};
class OfflineUserLimit {
public:
    virtual ~OfflineUserLimit() = default;
    virtual MaintenanceResult<UserLimitSnapshot> read(const MaintenanceContext&, const InstanceLease&) = 0;
    // Recount registration occupancy, check the new limit, persist change + local audit atomically.
    virtual MaintenanceResult<UserLimitChange> set(const MaintenanceContext&, const InstanceLease&, UserLimit) = 0;
};
}  // namespace anof
