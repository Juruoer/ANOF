// 分别分配维护运行、计划、动作、隔离项与备份的标识。

#pragma once
#include <anof/domain/maintenance/MaintenanceValues.h>
namespace anof {
/// 为维护产物和执行步骤分配独立身份，供恢复时关联证据。
class MaintenanceIdGenerator {
public:
    virtual ~MaintenanceIdGenerator() = default;
    virtual Result<MaintenanceRunId> nextRun() = 0;
    virtual Result<MaintenancePlanId> nextPlan() = 0;
    virtual Result<MaintenanceActionId> nextAction() = 0;
    virtual Result<QuarantineId> nextQuarantine() = 0;
    virtual Result<BackupId> nextBackup() = 0;
};
}  // namespace anof
