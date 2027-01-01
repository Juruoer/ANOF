// 提供管理员资源请求的异步入口和停止准入开关。

#pragma once

#include <anof/application/ports/ActivityDispatcher.h>
#include <anof/application/ports/AdminResourceDispatcher.h>
#include <anof/application/ports/OverviewDispatcher.h>
#include <anof/runtime/MetadataExecutor.h>

namespace anof::runtime {
class UploadExecutor;
/// 将管理员的资源查询和默认额度更新交给元数据线程执行。
/// 仅所属循环投递和停止。任务、取消句柄和完成槽均由 metadata 管理，已接纳任务不借用本对象。
class AdminResourceExecutor final : public AdminResourceDispatcher, public OverviewDispatcher, public ActivityDispatcher {
public:
    /// 借用元数据执行器，保存启动时加载的实例限制供后续查询。
    AdminResourceExecutor(muduox::net::EventLoop&, MetadataExecutor&, InstanceTransferLimits, UploadExecutor* transfers = nullptr, AuditRetentionDays days = AuditRetentionDays::from(90).value());
    /// 查询账户安全记录，授权在元数据线程完成。
    TaskSubmission submit(RequestContext, SecurityEventsCommand, Completion<SecurityEventPage>) override;
    /// 读取管理白名单内的历史。
    TaskSubmission submit(RequestContext, AuditEventsCommand, Completion<AdminAuditPage>) override;
    /// 按需统计，与概览和实时查询独立。
    TaskSubmission submit(RequestContext, StorageStatisticsCommand, Completion<StorageComposition>) override;
    /// 完整查询需要借用实例传输调度器直到请求退出。
    TaskSubmission overview(RequestContext, Completion<AdminOverview>) override;
    /// 轻量查询只做管理员认证和所属循环采样。
    TaskSubmission runtimeUsage(RequestContext, Completion<RuntimeUsage>) override;

    /// 关闭新请求入口，已提交的元数据任务仍须交付结果。
    void requestStop();

    /// 异步查询创建新账户时采用的默认额度。
    TaskSubmission submit(RequestContext, GetQuotaDefaults, Completion<QuotaDefaultsView>) override;

    /// 按版本更新新账户默认额度，既有账户不随之调整。
    TaskSubmission submit(RequestContext, SetQuotaDefaults, Completion<QuotaDefaultsView>) override;

private:
    /// 在共享元数据队列中执行管理员命令，提交失败时不调用完成回调。
    template <class Command, class T>
    TaskSubmission enqueue(RequestContext, Command, Completion<T>);

    muduox::net::EventLoop& loop_;
    MetadataExecutor& metadata_;
    const InstanceTransferLimits limits_;
    UploadExecutor* transfers_;
    const AuditRetentionDays days_;
    bool stopping_ = false;
};
}  // namespace anof::runtime
