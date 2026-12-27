// 提供业务读取所需的维护状态，避免暴露修复写入能力。

#pragma once
#include <anof/application/ports/MaintenanceStateReader.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>
namespace anof::infrastructure::sqlite {
/// 查询会影响文件操作的隔离记录与未完成维护任务。结果基于借用的读取上下文。
class SqliteMaintenanceStateReader final : public MaintenanceStateReader {
public:
    explicit SqliteMaintenanceStateReader(SqliteTransactionContext& context) : context_(context) {}
    /// 按隔离身份读取已保存的来源和执行阶段。
    Result<std::optional<QuarantineEntry>> findQuarantine(QuarantineId) override;
    /// 检查是否仍有未结束的维护运行。
    Result<bool> hasPendingRuns() override;

private:
    SqliteTransactionContext& context_;
};
}  // namespace anof::infrastructure::sqlite
