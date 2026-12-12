#pragma once

#include <anof/application/ports/OfflineUserLimit.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceMaintenance.h>

namespace anof::infrastructure::sqlite {
Result<std::unique_ptr<OfflineUserLimit>> makeSqliteOfflineUserLimit(const SqliteMaintenanceOptions&);
}
