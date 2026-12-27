// 为后台保留期清理提供分批移除过期审计和已完成运行记录的接口。

#pragma once
#include <anof/application/ports/MaintenanceResult.h>

namespace anof {
/// 区分可以按保留期清理的审计记录类别。
enum class RetainedAuditKind { Identity,
                               Drive,
                               Transfer,
                               Maintenance };

/// 指定本次清理的期限和单批工作上限。
struct AuditRetentionRequest {
    UtcTime before;
    AuditBatchSize totalLimit = AuditBatchSize::from(200).value();
};

/// 汇总本轮裁剪结果，供调用方判断清理进展。
struct AuditRetentionResult {
    NodeCount removed;
    bool more;
};

/// 按保留策略分批清理审计，避免长时间占用写事务。
class AuditRetention {
public:
    virtual ~AuditRetention() = default;

    /// 分批删除超过保留期的审计事件。
    /// 同一事务按time/id稳定顺序轮转各类，总删除量<=totalLimit，不是每表各一次limit。
    /// 仅事件表；不能删除quarantine/run/action等文件责任。
    virtual Result<AuditRetentionResult> eraseExpired(const AuditRetentionRequest&) = 0;

    /// 独立有界事务：固定90天，仅completed且全部动作Verified、无任何文件/隔离责任的run及其action。
    /// 时钟回拨不能提前清理，引用存在即跳过；不得使用可配置审计保留期缩短该期限。
    virtual Result<AuditRetentionResult> eraseCompletedRuns(UtcTime now, AuditBatchSize) = 0;
};
}  // namespace anof
