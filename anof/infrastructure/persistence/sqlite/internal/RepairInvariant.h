// 声明检查与修复共同使用的计划相关不变量摘要。

#pragma once
#include <anof/domain/maintenance/MaintenanceValues.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>
namespace anof::infrastructure::sqlite::maintenance {
/// 在同一快照中计算计划允许变化以外的数据摘要，供修复重入时比较。
Result<Sha256> repairInvariant(SqliteTransactionContext&, const MaintenancePlan&);
}  // namespace anof::infrastructure::sqlite::maintenance
