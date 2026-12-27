// 提供修复和检查共用的运行查询及账目摘要。

#pragma once
#include <anof/application/ports/MetadataRepair.h>
#include <anof/infrastructure/persistence/sqlite/SqliteIdentitySql.h>
#include <anof/infrastructure/persistence/sqlite/internal/MaintenanceCodec.h>
namespace anof::infrastructure::sqlite::maintenance {
/// 将数据库错误与维护阶段、操作身份及提交效果关联。
MaintenanceFailure failure(const MaintenanceContext&, ErrorCode, MaintenanceStage = MaintenanceStage::Recover);
/// 按运行身份还原持久计划和完成状态。
Result<std::optional<MaintenanceRun>> readRun(SqliteTransactionContext&, MaintenanceRunId);
/// 在指定运行中查找动作，联合解码载荷与回执。
Result<std::optional<MaintenanceActionRecord>> readAction(SqliteTransactionContext&, MaintenanceRunId, MaintenanceActionId);
/// 核对已记录的计量与当前资源责任，不改写账本。
Result<void> verifyRecordedAccounting(SqliteTransactionContext&);
/// 计算账目摘要，仅在明确要求更新时同时写回重算结果。
Result<Sha256> accountingDigest(SqliteTransactionContext&, bool update);
}  // namespace anof::infrastructure::sqlite::maintenance
