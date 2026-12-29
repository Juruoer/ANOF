// 在引导、检查、备份与恢复之间共享密钥绑定和历史验证。
#pragma once
#include <anof/application/ports/ShareMaintenance.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>
namespace anof::infrastructure::sqlite::detail {
/// 只在新建或恢复事务内登记新密钥标识。
Result<void> bindShareKey(SqliteConnection&, ShareKeyId);
/// 独占实例或其捕获副本上分批核对材料，页间不保留数据库事务。
Result<void> verifyShares(SqliteConnection&, const ShareProtection&, PasswordHashLimits, const std::atomic<bool>* cancelled = nullptr);
/// 持锁加载已有密钥并核对实例与数据库，不提供缺钥补建。
Result<void> verifyShareFile(SqliteConnection&, const InstanceLease&, InstanceId, PasswordHashLimits, const std::atomic<bool>* cancelled = nullptr);
/// 在目标写事务内固定备份历史的失效时刻，保留旧有的首次失效原因。
Result<void> restoreShares(SqliteTransactionContext&, UtcTime captured, UtcTime restored, const std::atomic<bool>& cancelled);
/// 没有配置口令预算的只读检查只解析 PHC 结构，绝不进行口令计算。
inline constexpr PasswordHashLimits inspectionHashLimits{ 262144, 10, 1 };
}  // namespace anof::infrastructure::sqlite::detail
