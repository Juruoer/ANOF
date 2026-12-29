// 声明实例传输协调器的启动恢复、流准入、策略管理和停止条件。

#pragma once
#include <anof/application/ports/OverviewDispatcher.h>
#include <anof/application/ports/ShareDispatcher.h>
#include <anof/application/ports/TransferDispatcher.h>
#include <anof/application/ports/TransferPolicyDispatcher.h>
#include <anof/domain/transfer/TransferValues.h>
#include <anof/runtime/BlobAccessRegistry.h>
#include <anof/runtime/DiskExecutor.h>
#include <anof/runtime/MetadataExecutor.h>

namespace anof::runtime {
/// 在所属事件循环调度上传、下载和传输恢复，按实例与账户策略分配并发名额和字节额度。
/// 磁盘操作与元数据操作分阶段执行，用持久化代次识别迟到的上传结果。启动恢复完成后才接纳在线传输。
class UploadExecutor final : public TransferDispatcher, public TransferPolicyDispatcher, public TransferCapacityDispatcher {
public:
    /// 借用两类执行器，按实例策略建立预算，须在开始接收在线传输前完成恢复。
    UploadExecutor(muduox::net::EventLoop&, MetadataExecutor&, DiskExecutor&, DiskSafetyPolicy, TransferPolicySettings = {}, UploadSettings = {});
    ~UploadExecutor() override;

    /// 仅从所属循环读取已占用名额，调用者须先验证管理员权限。
    RuntimeUsage usage() const;
    /// 通过现有命令名额协调元数据和磁盘取样。
    TaskSubmission overview(RequestContext, InstanceTransferLimits, Completion<AdminOverview>);
    /// 分享下载与普通下载共享实例名额、账户速率和文件清理流程。
    TaskSubmission submit(VisitorContext, OpenSharedDownload, Completion<OpenedDownload>);
    /// 监听前恢复上传及清理责任，并核对持久账目。
    void recover(std::function<void(Result<void>)>);

    /// 用户禁用提交后触发扫描；持久取消标志是权威依据。
    void notifyUserDisabled(UserId, bool confirmed = true);

    /// 检查对象是否仍有活动读者，不能替代持久引用核对。
    bool blobPinned(BlobId) const;

    /// 向维护执行器借出与下载共用的对象访问登记表。
    BlobAccessRegistry& blobAccess();

    /// 停止新工作并等待文件关闭和完成通知，不得先销毁磁盘线程。
    void requestStop(std::function<void()>);
    bool stopped() const;

    /// 异步准备下载，metadataOnly 只查询描述，不拉取正文。
    TaskSubmission submit(RequestContext, OpenDownloadCommand, Completion<OpenedDownload>) override;

    /// 异步登记上传，接纳后延迟通知一次，同步拒绝时不回调。
    TaskSubmission submit(RequestContext, CreateUploadCommand, Completion<UploadCreated>) override;

    /// 异步读取当前账户上传任务的已确认进度。
    TaskSubmission submit(RequestContext, GetUploadCommand, Completion<UploadView>) override;

    /// 异步请求取消上传，物理清理可能稍后完成。
    TaskSubmission submit(RequestContext, CancelUploadCommand, Completion<void>) override;

    /// 异步提交完整上传，允许重新指定发布位置。
    TaskSubmission submit(RequestContext, CompleteUploadCommand, Completion<UploadCompletionAccepted>) override;

    /// 按原文偏移和本次长度申请独占续写。
    TaskSubmission submit(RequestContext, PreparePatchCommand, Completion<PatchPreparation>) override;

    /// 异步读取实例存储账目与可用的磁盘采样。
    TaskSubmission submit(RequestContext, GetStorageCommand, Completion<StorageView>) override;

    /// 按预期版本更新存储预算。
    TaskSubmission submit(RequestContext, SetStorageBudgetCommand, Completion<StorageView>) override;

    /// 异步查询本人或管理员指定用户的有效上传并发数。
    TaskSubmission submit(RequestContext, GetUploadConcurrency, Completion<UploadConcurrencyView>) override;

    /// 按版本调整用户上传并发数，清空时恢复继承。
    TaskSubmission submit(RequestContext, SetUploadConcurrency, Completion<UploadConcurrencyView>) override;

    /// 异步读取实例当前生效的默认速率。
    TaskSubmission submit(RequestContext, GetRateDefaults, Completion<RateDefaultsView>) override;

    /// 按方向替换在线默认速率，缺省方向回到配置值。
    TaskSubmission submit(RequestContext, SetRateDefaults, Completion<RateDefaultsView>) override;

    /// 异步查询本人或管理员指定用户的有效速率。
    TaskSubmission submit(RequestContext, GetUserRates, Completion<UserRatesView>) override;

    /// 按方向替换用户速率，零表示不限速，缺省表示继承。
    TaskSubmission submit(RequestContext, SetUserRates, Completion<UserRatesView>) override;

    /// 异步读取本人的上传记录占用与登记限制。
    TaskSubmission submit(RequestContext, GetMyUploadCapacity, Completion<UploadCapacityView>) override;

    /// 异步查询本人或管理员指定用户的下载并发上限。
    TaskSubmission submit(RequestContext, GetDownloadConcurrency, Completion<DownloadConcurrencyView>) override;

    /// 按版本调整用户下载并发数，清空时恢复继承。
    TaskSubmission submit(RequestContext, SetDownloadConcurrency, Completion<DownloadConcurrencyView>) override;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};
}  // namespace anof::runtime
