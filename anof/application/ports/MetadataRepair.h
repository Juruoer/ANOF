// 保存维护运行与动作进度，限制修复事务可修改的记录。

#pragma once
#include <anof/application/ports/OfflineInstanceAccess.h>

namespace anof {
/// 区分离线维护审计的事件种类。使用本地操作者身份，不能伪造 HTTP 请求身份。
/// 事件与对应的动作状态或账本变更共用事务。
enum class MaintenanceAuditKind { PlanStarted,
                                  ActionPrepared,
                                  ActionApplied,
                                  ActionVerified,
                                  PlanCompleted,
                                  PasswordReset };

/// 记录一次计划执行或动作推进的审计事实。
struct MaintenanceAuditEvent {
    MaintenanceRunId run;
    OperationId operation;
    MaintenanceAuditKind kind;
    MaintenanceOutcome outcome;
    std::optional<MaintenanceError> error;
    std::optional<MaintenanceFileKey> resource;
    std::optional<MaintenanceActionId> action;
    UtcTime occurredAt;
};

/// 将修复动作的状态推进、元数据变更和审计记录作为一个写入单元提交。
/// 事务继承session的operationId值，每次调用独立借用上下文；校验失败不得执行本次SQL。
/// 任一写调用/commit失败后事务不可再提交，必须回滚/销毁；清理不受取消影响。
/// commit入口已取消时不提交；COMMIT开始后保留真实成功/错误/未知结果，不用迟到取消覆盖。
class MetadataRepairTransaction {
public:
    virtual ~MetadataRepairTransaction() = default;  // 未commit回滚；不跨磁盘操作或worker等待。

    /// 在执行首个动作前持久登记本次运行。
    virtual MaintenanceResult<void> insertRun(const MaintenanceContext&, const MaintenanceRun&) = 0;

    /// 记录即将执行的动作，供文件变更中断后定位。
    virtual MaintenanceResult<void> prepareAction(const MaintenanceContext&, MaintenanceRunId, const MaintenanceActionRecord&) = 0;

    /// 根据本次执行或复验取得的证据推进单个修复动作。
    /// 仅Prepared->Applied->Verified，每次推进revision+1；复验run/plan摘要/实例/action及expected绑定。
    /// 证据来自持同一lease的文件适配器，事务内不做文件I/O。持久化完整typed事实而非仅摘要。
    /// 核对动作特定事实及同事务元数据后置条件；Applied不等于Verified，未知证据禁止推进。
    virtual MaintenanceResult<void> advanceAction(const MaintenanceContext&, MaintenanceRunId, MaintenanceActionId,
                                                  Revision expected, MaintenanceActionState, const MaintenanceActionEvidence&, UtcTime) = 0;

    /// 按预期版本将本轮运行标为完成。
    virtual MaintenanceResult<void> completeRun(const MaintenanceContext&, MaintenanceRunId, Revision expected, UtcTime) = 0;

    /// 凭本动作的异常证据标记对象不可用。
    virtual MaintenanceResult<void> markUnavailable(const MaintenanceContext&, const MarkBlobUnavailable&, const MaintenanceActionEvidence&, UtcTime) = 0;

    /// 核验补回对象的证据后恢复可用状态。
    virtual MaintenanceResult<void> restoreAvailable(const MaintenanceContext&, const VerifyRestoredBlob&, const MaintenanceActionEvidence&, UtcTime) = 0;

    /// 对所有可解释逻辑/物理/节点账本整体重算；provenLedger必须匹配同一事务重算的事实。
    virtual MaintenanceResult<void> recomputeAccounting(const MaintenanceContext&, const RecomputeAccounting&) = 0;

    /// prepare同时增加P；held只转状态，不能重复计费；没有自动删除隔离/释放charge入口。
    virtual MaintenanceResult<void> prepareQuarantine(const MaintenanceContext&, const QuarantineEntry&) = 0;

    /// 按预期版本记录已确认的隔离结果。
    virtual MaintenanceResult<void> holdQuarantine(const MaintenanceContext&, QuarantineId, Revision expected, const MaintenanceActionEvidence&, UtcTime) = 0;

    /// 将维护事件与对应阶段的变更一起提交。
    virtual MaintenanceResult<void> appendAudit(const MaintenanceContext&, const MaintenanceAuditEvent&) = 0;

    /// 确认当前阶段，结果未知时先读取运行记录再决定如何继续。
    virtual MaintenanceResult<void> commit(const MaintenanceContext&) = 0;
};

/// 为一次离线修复提供可分阶段开启的写事务。
/// 返回事务不继承任何取消借用；session必须活得比事务长。方法阶段使用Recover。
class MetadataRepairSession {
public:
    virtual ~MetadataRepairSession() = default;

    /// 定位已有运行，避免中断重试时重复创建。
    virtual MaintenanceResult<std::optional<MaintenanceRun>> findRun(const MaintenanceContext&, MaintenancePlanId) = 0;

    /// 按执行顺序读取既有动作，供继续执行时复查。
    virtual MaintenanceResult<Page<MaintenanceActionRecord, MaintenanceActionIndex>> actions(
        const MaintenanceContext&, MaintenanceRunId, PageSize, std::optional<MaintenanceActionIndex>) = 0;

    /// 复核已完成动作的持久结果，不能只凭完成标记跳过。
    virtual MaintenanceResult<void> verifyCompletedAction(const MaintenanceContext&, MaintenanceRunId,
                                                          MaintenanceActionId, const MaintenanceActionEvidence&) = 0;

    /// 为一个修复阶段开启短事务，磁盘操作在事务外完成。
    virtual MaintenanceResult<std::unique_ptr<MetadataRepairTransaction>> beginWrite(const MaintenanceContext&) = 0;
};

/// 读取修复进度并按阶段提交，文件操作须放在事务之外。
class MetadataRepair {
public:
    virtual ~MetadataRepair() = default;

    /// 为已确认的修复计划打开写入会话。
    /// 调用方先验证完整计划、源证据并发布原始备份；session不恢复未完成run、不建库。
    /// 一次仅一事务；提交未知后关闭session，重开新连接读run/action证据，不声称已回滚。
    virtual MaintenanceResult<std::unique_ptr<MetadataRepairSession>> open(
        const MaintenanceContext&, const InstanceLease&) = 0;
};
}  // namespace anof
