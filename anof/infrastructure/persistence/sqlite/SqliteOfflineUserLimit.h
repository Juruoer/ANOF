// 提供离线查看和修改用户上限的适配器。

#pragma once

#include <anof/application/ports/OfflineUserLimit.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceMaintenance.h>

namespace anof::infrastructure::sqlite {
/// 创建适用于明文和加密实例的离线用户上限管理器。每次读写都复核持锁实例。
/// 调用方须保持内容保护对象存活至管理器销毁。
Result<std::unique_ptr<OfflineUserLimit>> makeSqliteOfflineUserLimit(const ContentProtection&, const SqliteMaintenanceOptions&);
/// 创建只接受明文实例的离线用户上限管理器，不能用于加密实例。
Result<std::unique_ptr<OfflineUserLimit>> makeSqliteOfflineUserLimit(const SqliteMaintenanceOptions&);
}  // namespace anof::infrastructure::sqlite
