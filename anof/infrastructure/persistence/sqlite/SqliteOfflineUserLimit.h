#pragma once

#include <anof/application/ports/OfflineUserLimit.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceMaintenance.h>

namespace anof::infrastructure::sqlite {
// 借用保护对象，调用方须在适配器销毁后再释放它。每次读写都重新核对持锁实例。
Result<std::unique_ptr<OfflineUserLimit>> makeSqliteOfflineUserLimit(const ContentProtection&, const SqliteMaintenanceOptions&);
Result<std::unique_ptr<OfflineUserLimit>> makeSqliteOfflineUserLimit(const SqliteMaintenanceOptions&);
}
