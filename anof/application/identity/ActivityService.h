// 在同一个授权快照内读取安全记录、管理事件与存储明细。
#pragma once
#include <anof/application/ports/ActivityDispatcher.h>
#include <anof/application/ports/ActivityRepository.h>
#include <anof/application/ports/MetadataStore.h>
#include <anof/domain/maintenance/MaintenanceValues.h>

namespace anof {
/// 每次翻页重新鉴权并计算当前可见期限。调用方在元数据线程提供连接和时钟。
class ActivityService {
public:
    ActivityService(MetadataStore& store, Clock& clock, AuditRetentionDays days, QueryBudget budget = {})
        : store_(store), clock_(clock), days_(days), budget_(budget) {}
    /// 显式目标要求管理员身份，包括管理员查询自己。
    Result<SecurityEventPage> execute(const RequestContext&, const SecurityEventsCommand&);
    /// 管理者筛选关联账户只影响事件匹配，无须该账户仍有公开资料。
    Result<AdminAuditPage> execute(const RequestContext&, const AuditEventsCommand&);
    /// 只对管理员执行按需扫描。
    Result<StorageComposition> execute(const RequestContext&, StorageStatisticsCommand);

private:
    MetadataStore& store_;
    Clock& clock_;
    AuditRetentionDays days_;
    QueryBudget budget_;
};

/// 在独立事务内按原账户版本追加一次采样，不重试不确定的提交。
Result<void> recordFailedLogin(MetadataStore&, const FailedLoginSample&);
}  // namespace anof
