// 为离线用户上限适配器提供在已验证连接上执行的事务入口。

#pragma once

#include <anof/application/ports/OfflineUserLimit.h>
#include <anof/infrastructure/persistence/sqlite/SqliteConnection.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceMaintenance.h>

namespace anof::infrastructure::sqlite::detail {
/// 在已验证的连接上查询实例用户占用和上限，指定新上限时在同一事务内更新设置并审计。
MaintenanceResult<UserLimitChange> userLimitTransaction(SqliteConnection&, PasswordHashLimits, const MaintenanceContext&,
                                                        std::optional<UserLimit>);
}  // namespace anof::infrastructure::sqlite::detail
