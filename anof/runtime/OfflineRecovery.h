// 提供离线恢复所需的内容检查工具与执行适配器。

#pragma once
#include <anof/application/maintenance/Fsck.h>
#include <anof/application/ports/MaintenanceRecovery.h>

#include <memory>
namespace anof::runtime {
/// 同步离线装配：由维护调用线程持锁执行，不创建HTTP loop或周期清理任务。
std::unique_ptr<MaintenanceRecovery> makeOfflineMaintenanceRecovery(const ContentProtection&);

/// 为检查副本装配文件读取、版本摘要和截尾结果核对工具。
InspectionTools makeInspectionTools(const ContentProtection&);
}  // namespace anof::runtime
