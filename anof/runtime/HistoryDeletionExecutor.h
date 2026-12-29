// 将删除端口接到现有浏览和身份任务队列，避免另建一套容量及停止流程。
#pragma once
#include <anof/runtime/BrowseExecutor.h>
#include <anof/runtime/IdentityExecutor.h>

namespace anof::runtime {
/// 只在所属事件循环提交。两个执行器由调用者持有，须覆盖受理和回调的整个生命周期。
class HistoryDeletionExecutor final : public HistoryDeletionDispatcher {
public:
    HistoryDeletionExecutor(BrowseExecutor& browse, IdentityExecutor& identity)
        : browse_(browse), identity_(identity) {}

    /// 与上传详情共享浏览名额，不争用文件写入资格。
    TaskSubmission submit(RequestContext ctx, DeleteUploadHistoryCommand command, Completion<void> done) override {
        return browse_.submit(std::move(ctx), command, std::move(done));
    }
    /// 邀请管理复用身份队列和管理员复验。
    TaskSubmission submit(RequestContext ctx, DeleteInviteCommand command, Completion<void> done) override {
        return identity_.submit(std::move(ctx), command, std::move(done));
    }
    /// 每项独立提交，批次停止后由身份执行器交付已知结果。
    TaskSubmission submit(RequestContext ctx, DeleteInvitesBatch command, Completion<BatchReply<InviteId>> done) override {
        return identity_.submit(std::move(ctx), std::move(command), std::move(done));
    }

private:
    BrowseExecutor& browse_;
    IdentityExecutor& identity_;
};
}  // namespace anof::runtime
