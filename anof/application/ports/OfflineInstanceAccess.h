// 隔离离线操作的来源租约、检查快照与目标暂存目录。

#pragma once
#include <anof/application/ports/InstancePreparation.h>
#include <anof/application/ports/MaintenanceResult.h>

#include <atomic>

namespace anof {
/// 标识一次离线操作，并向各阶段传递取消请求和进度通知。
/// 同步调用借用context和取消标志，包括progress callback；退出调用前必须解除所有借用。
/// 返回的Reader/Session/Transaction/Inventory/Backup只可按值保存operationId，不可保存context或取消引用。
/// 后续方法传入相同operationId，可使用新的取消标志。析构/回滚不得依赖调用上下文存活。
struct MaintenanceContext {
    OperationId operationId;
    const std::atomic<bool>& cancelled;
};

/// 仅用于调用入口、任何工作/副作用之前：先检查操作绑定，再检查本次取消。
/// NotStarted只说明本次方法未开始，不代表此前调用的修改已回滚；失败携带本次传入的operationId。
/// 不得在commit/rename等发生后用此检查覆盖真实成功、部分效果或Unknown；结果以实际效果为准。
inline MaintenanceResult<void> validateMaintenanceCall(
    const MaintenanceContext& call, OperationId expected, MaintenanceStage stage) {
    if (call.operationId != expected)
        return MaintenanceFailure{ MaintenanceError::InvalidArgument,
                                   stage,
                                   call.operationId,
                                   MaintenanceOutcome::NotStarted,
                                   MaintenanceReportStatus::Incomplete,
                                   {},
                                   {} };
    if (call.cancelled.load())
        return MaintenanceFailure{ MaintenanceError::Cancelled,
                                   stage,
                                   call.operationId,
                                   MaintenanceOutcome::NotStarted,
                                   MaintenanceReportStatus::Incomplete,
                                   {},
                                   {} };
    return {};
}

/// 保存离线检查所用的原始文件副本及可供查询的工作副本。
/// 采集时只复制原始文件，不打开源数据库。仅在工作副本上恢复附属文件，再以 query_only 模式检查。
/// 持有实例锁直到工作区和所有读取器释放。工作区析构时只清理本次拥有的外部临时目录。
class InspectionCapture {
public:
    virtual ~InspectionCapture() = default;
    virtual const std::filesystem::path& root() const noexcept = 0;

    /// 返回捕获时的来源指纹，供计划执行前核对。
    virtual const MaintenanceFingerprint& fingerprint() const noexcept = 0;

    /// 返回本次捕获的配置摘要，供识别配置变更。
    virtual const Sha256& configurationFingerprint() const noexcept = 0;
};

/// 为备份或恢复锁定目标位置，隔离尚未发布的临时内容。
/// 安全定位父目录、旁路锁和本次staging；析构释放锁但保留未发布产物供诊断，不删除锁文件。
class MaintenanceDestination {
public:
    virtual ~MaintenanceDestination() = default;

    /// 返回最终发布路径，成功发布前不在这里构建文件。
    virtual const std::filesystem::path& target() const noexcept = 0;

    /// 返回本操作独占的暂存位置，失败时保留现场。
    virtual const std::filesystem::path& staging() const noexcept = 0;
};

/// 协调离线实例与目标目录的独占访问，避免误写现有数据。
class OfflineInstanceAccess {
public:
    virtual ~OfflineInstanceAccess() = default;

    /// 非阻塞，仅既有锁；损坏数据库不影响取得lease，绝不创建缺失实例。
    virtual MaintenanceResult<std::unique_ptr<InstanceLease>> acquireExisting(
        const MaintenanceContext&, const std::filesystem::path&) = 0;

    /// 持锁复制检查所需的数据，返回的检查资源须早于实例锁释放。
    virtual MaintenanceResult<std::unique_ptr<InspectionCapture>> captureInspection(
        const MaintenanceContext&, const InstanceLease&, const std::filesystem::path& externalWorkDirectory) = 0;

    /// source与目标不得祖先/后代重叠；拒绝已有目标。多个锁由调用方按规范绝对路径排序取得。
    virtual MaintenanceResult<std::unique_ptr<MaintenanceDestination>> acquireDestination(
        const MaintenanceContext&, const std::filesystem::path& source, const std::filesystem::path& target) = 0;
};
}  // namespace anof
