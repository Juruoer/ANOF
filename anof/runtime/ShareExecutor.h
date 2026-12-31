// 将访客和管理操作交给身份执行器，读取流与普通下载共用传输执行器。
#pragma once
#include <anof/runtime/IdentityExecutor.h>
#include <anof/runtime/UploadExecutor.h>
namespace anof::runtime {
/// 由实例持有直到身份、传输和元数据回调全部退休。统计最多占用一个普通任务。
class ShareExecutor final : public ShareDispatcher, public ShareActionDispatcher {
public:
    ShareExecutor(IdentityExecutor& identity, UploadExecutor& transfers, MetadataExecutor& metadata)
        : identity_(identity), transfers_(transfers), metadata_(metadata) {}
    TaskSubmission submit(RequestContext ctx, CreateShare cmd, Completion<ShareLink> cb) override { return identity_.submit(ctx, std::move(cmd), std::move(cb)); }
    TaskSubmission submit(RequestContext ctx, GetShare cmd, Completion<ShareInfo> cb) override { return identity_.submit(ctx, std::move(cmd), std::move(cb)); }
    TaskSubmission submit(RequestContext ctx, ListShares cmd, Completion<Page<ShareInfo, SharePosition>> cb) override { return identity_.submit(ctx, std::move(cmd), std::move(cb)); }
    TaskSubmission submit(RequestContext ctx, RevealShare cmd, Completion<ShareLink> cb) override { return identity_.submit(ctx, std::move(cmd), std::move(cb)); }
    TaskSubmission submit(RequestContext ctx, RevokeShare cmd, Completion<void> cb) override { return identity_.submit(ctx, std::move(cmd), std::move(cb)); }
    TaskSubmission submit(RequestContext ctx, DeleteShareHistory cmd, Completion<void> cb) override { return identity_.submit(ctx, std::move(cmd), std::move(cb)); }
    TaskSubmission submit(RequestContext ctx, ShareBatch cmd, Completion<BatchReply<ShareId>> cb) override { return identity_.submit(ctx, std::move(cmd), std::move(cb)); }
    TaskSubmission submit(VisitorContext ctx, ShareAccess cmd, Completion<ShareVisit> cb) override { return identity_.submit(ctx, std::move(cmd), std::move(cb)); }
    TaskSubmission submit(VisitorContext ctx, ListSharedChildren cmd, Completion<Page<SharedNode, ChildPosition>> cb) override { return identity_.submit(ctx, std::move(cmd), std::move(cb)); }
    TaskSubmission submit(VisitorContext ctx, OpenSharedDownload cmd, Completion<OpenedDownload> cb) override {
        if (stopping_) return SubmitError::Stopping;
        return transfers_.submit(ctx, std::move(cmd), std::move(cb));
    }
    /// 只在短期资格确实签发后尝试记录访问。密码挑战和保存不增加计数。
    TaskSubmission submit(VisitorContext, OpenShare, Completion<ShareExchange>) override;
    TaskSubmission submit(RequestContext ctx, SaveSharedNodes cmd, Completion<SaveSharedNodesReply> cb) override {
        if (stopping_) return SubmitError::Stopping;
        return identity_.submit(ctx, std::move(cmd), std::move(cb));
    }
    /// HTTP 首次写入非零正文后通知，不能因通知失败改变传输结果。
    void downloadStarted(ShareId id) noexcept override { observe(id, ShareObservation::Download); }
    /// HTTP 排空期间传输执行器仍为已接收的写入服务，先关闭新的分享读取。
    void requestStop() noexcept { stopping_ = true; }

private:
    bool stopping_ = false;
    void observe(ShareId, ShareObservation) noexcept;
    IdentityExecutor& identity_;
    UploadExecutor& transfers_;
    MetadataExecutor& metadata_;
    bool observing_ = false;
};
}  // namespace anof::runtime
