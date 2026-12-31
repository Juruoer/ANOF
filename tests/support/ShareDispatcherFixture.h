// 为协议层提供受控的分享、删除和管理员查询入口。未安装的处理器同步拒绝，不产生回调。
#pragma once
#include <anof/application/ports/HistoryDeletionDispatcher.h>
#include <anof/application/ports/OverviewDispatcher.h>
#include <tests/support/SharingFixture.h>
namespace anof::testing {
/// 通过 PendingCompletion 显式控制接纳后的取消、迟到完成及结果，下载通知只记录分享 ID。
struct ShareDispatcherFixture final : ShareDispatcher {
    template <class Ctx, class Cmd, class T>
    using Handler = std::function<TaskSubmission(Ctx, Cmd, Completion<T>)>;
    std::vector<ShareId> downloads;
    void downloadStarted(ShareId id) noexcept override {
        try {
            downloads.push_back(id);
        } catch (...) {
        }
    }
    Handler<RequestContext, CreateShare, ShareLink> create;
    TaskSubmission submit(RequestContext ctx, CreateShare cmd, Completion<ShareLink> cb) override {
        if (!create) return SubmitError::QueueFull;
        return create(ctx, std::move(cmd), std::move(cb));
    }
    Handler<RequestContext, GetShare, ShareInfo> get;
    TaskSubmission submit(RequestContext ctx, GetShare cmd, Completion<ShareInfo> cb) override {
        if (!get) return SubmitError::QueueFull;
        return get(ctx, std::move(cmd), std::move(cb));
    }
    Handler<RequestContext, ListShares, Page<ShareInfo, SharePosition>> list;
    TaskSubmission submit(RequestContext ctx, ListShares cmd, Completion<Page<ShareInfo, SharePosition>> cb) override {
        if (!list) return SubmitError::QueueFull;
        return list(ctx, std::move(cmd), std::move(cb));
    }
    Handler<RequestContext, RevealShare, ShareLink> reveal;
    TaskSubmission submit(RequestContext ctx, RevealShare cmd, Completion<ShareLink> cb) override {
        if (!reveal) return SubmitError::QueueFull;
        return reveal(ctx, std::move(cmd), std::move(cb));
    }
    Handler<RequestContext, RevokeShare, void> revoke;
    TaskSubmission submit(RequestContext ctx, RevokeShare cmd, Completion<void> cb) override {
        if (!revoke) return SubmitError::QueueFull;
        return revoke(ctx, std::move(cmd), std::move(cb));
    }
    Handler<RequestContext, DeleteShareHistory, void> erase;
    TaskSubmission submit(RequestContext ctx, DeleteShareHistory cmd, Completion<void> cb) override {
        if (!erase) return SubmitError::QueueFull;
        return erase(ctx, std::move(cmd), std::move(cb));
    }
    Handler<RequestContext, ShareBatch, BatchReply<ShareId>> batch;
    TaskSubmission submit(RequestContext ctx, ShareBatch cmd, Completion<BatchReply<ShareId>> cb) override {
        if (!batch) return SubmitError::QueueFull;
        return batch(ctx, std::move(cmd), std::move(cb));
    }
    Handler<VisitorContext, ShareAccess, ShareVisit> visit;
    TaskSubmission submit(VisitorContext ctx, ShareAccess cmd, Completion<ShareVisit> cb) override {
        if (!visit) return SubmitError::QueueFull;
        return visit(ctx, std::move(cmd), std::move(cb));
    }
    Handler<VisitorContext, ListSharedChildren, Page<SharedNode, ChildPosition>> children;
    TaskSubmission submit(VisitorContext ctx, ListSharedChildren cmd, Completion<Page<SharedNode, ChildPosition>> cb) override {
        if (!children) return SubmitError::QueueFull;
        return children(ctx, std::move(cmd), std::move(cb));
    }
    Handler<VisitorContext, OpenSharedDownload, OpenedDownload> download;
    TaskSubmission submit(VisitorContext ctx, OpenSharedDownload cmd, Completion<OpenedDownload> cb) override {
        if (!download) return SubmitError::QueueFull;
        return download(ctx, std::move(cmd), std::move(cb));
    }
};
/// 访客兑换与接收者保存可独立挂起，方便在两者之间模拟会话变化。
struct ShareActionDispatcherFixture final : ShareActionDispatcher {
    ShareDispatcherFixture::Handler<VisitorContext, OpenShare, ShareExchange> exchange;
    ShareDispatcherFixture::Handler<RequestContext, SaveSharedNodes, SaveSharedNodesReply> save;

    TaskSubmission submit(VisitorContext ctx, OpenShare cmd, Completion<ShareExchange> cb) override {
        if (!exchange) return SubmitError::QueueFull;
        return exchange(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, SaveSharedNodes cmd, Completion<SaveSharedNodesReply> cb) override {
        if (!save) return SubmitError::QueueFull;
        return save(ctx, std::move(cmd), std::move(cb));
    }
};

/// 分开注入邀请批量删除、单条删除和上传历史删除的回执。
struct HistoryDeletionDispatcherFixture final : HistoryDeletionDispatcher {
    template <class Ctx, class Cmd, class T>
    using Handler = std::function<TaskSubmission(Ctx, Cmd, Completion<T>)>;
    Handler<RequestContext, DeleteInviteCommand, void> invite;
    TaskSubmission submit(RequestContext ctx, DeleteInviteCommand cmd, Completion<void> cb) override {
        if (!invite) return SubmitError::QueueFull;
        return invite(ctx, std::move(cmd), std::move(cb));
    }
    Handler<RequestContext, DeleteInvitesBatch, BatchReply<InviteId>> invites;
    TaskSubmission submit(RequestContext ctx, DeleteInvitesBatch cmd, Completion<BatchReply<InviteId>> cb) override {
        if (!invites) return SubmitError::QueueFull;
        return invites(ctx, std::move(cmd), std::move(cb));
    }
    Handler<RequestContext, DeleteUploadHistoryCommand, void> upload;
    TaskSubmission submit(RequestContext ctx, DeleteUploadHistoryCommand cmd, Completion<void> cb) override {
        if (!upload) return SubmitError::QueueFull;
        return upload(ctx, std::move(cmd), std::move(cb));
    }
};
/// 可分别模拟概况、轻量查询和磁盘暂不可用。
struct OverviewDispatcherFixture final : OverviewDispatcher {
    PendingCompletion<AdminOverview> full;
    PendingCompletion<RuntimeUsage> usage;
    TaskSubmission overview(RequestContext, Completion<AdminOverview> cb) override { return full.accept(std::move(cb)); }
    TaskSubmission runtimeUsage(RequestContext, Completion<RuntimeUsage> cb) override { return usage.accept(std::move(cb)); }
    static AdminOverview sample() {
        auto now = SharingClock{}.now();
        auto id = sharingId<InstanceId>('1');
        QuotaDelta q{ ByteCount::from(4096).value(), NodeCount::from(10).value() };
        return { UserCount::from(3).value(), UserLimit::from(10).value(), 2, now, { 1, 2, 1, now }, { id, { ByteCount::from(8192).value(), {}, {}, {} }, {}, {}, {} }, { { id, {} }, QuotaDefaults::from(q, q).value() }, { { id, {}, {} }, {}, {} }, InstanceTransferLimits::from({}, {}).value(), {} };
    }
};
}  // namespace anof::testing
