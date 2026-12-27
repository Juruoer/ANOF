// 启动时查询隔离项与未完成的维护任务，避免带着悬而未决的修复继续运行。

#pragma once
#include <anof/core/Page.h>
#include <anof/domain/maintenance/MaintenanceValues.h>
namespace anof {
/// 普通只读快照内的启动责任查询；不打开检查副本，不提供修复/SQL入口。
class MaintenanceStateReader {
public:
    virtual ~MaintenanceStateReader() = default;

    /// 按隔离标识读取恢复所需的记录。
    virtual Result<std::optional<QuarantineEntry>> findQuarantine(QuarantineId) = 0;

    /// 检查是否存在尚未结束的维护任务，供启动前判断。
    virtual Result<bool> hasPendingRuns() = 0;
};
}  // namespace anof
