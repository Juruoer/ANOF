#pragma once

#include <anof/application/ports/OfflineUserLimit.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceMaintenance.h>
#include <anof/infrastructure/persistence/sqlite/SqliteConnection.h>

namespace anof::infrastructure::sqlite::detail {
MaintenanceResult<UserLimitChange> userLimitTransaction(SqliteConnection&, PasswordHashLimits, const MaintenanceContext&, std::optional<UserLimit>);
}
