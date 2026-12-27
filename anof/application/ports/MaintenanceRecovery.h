// 根据已持久化的修复意图继续处理未完成的文件和元数据操作。

#pragma once
#include <anof/application/ports/OfflineInstanceAccess.h>
namespace anof {
/// 在停机维护期间继续未完成的上传和对象删除操作。
/// 仅离线编排持锁调用，执行单个已持久化意图；不能隐式恢复其他对象或开启周期任务。
class MaintenanceRecovery {
public:
    virtual ~MaintenanceRecovery() = default;

    /// 在持有实例锁时按计划恢复指定上传。
    virtual MaintenanceResult<void> resume(const MaintenanceContext&, const InstanceLease&, const ResumeUpload&) = 0;

    /// 删除已标记回收的对象文件并同步目录，保留待结算的元数据。
    /// 动作达到 APPLIED 时对象仍处于 DELETING。后续由 finalize 结算，重试时可以确认已有结果。
    virtual MaintenanceResult<void> remove(const MaintenanceContext&, const InstanceLease&, const ResumeDeletingBlob&) = 0;

    /// 文件移除得到确认后完成对象回收的持久化收尾。
    virtual MaintenanceResult<void> finalize(const MaintenanceContext&, const InstanceLease&, const ResumeDeletingBlob&) = 0;
};
}  // namespace anof
