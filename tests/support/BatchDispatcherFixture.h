// 为账户和文件批次注入可控的调度结果。

#pragma once

#include <anof/application/ports/BatchDispatcher.h>

namespace anof::testing {
/// 测试按路由指定接纳结果或保存 completion，由测试在所属 loop 交付。
/// 未配置的入口会抛出 bad_function_call，便于发现意外派发。
struct BatchDispatcherFixture final : ManagementBatchDispatcher, DriveBatchDispatcher {
    /// 接管批次请求及其完成通知，便于控制逐项结果。
    template <class Command, class Value>
    using Handler = std::function<TaskSubmission(RequestContext, Command, Completion<Value>)>;

    Handler<ListDeletions, BoundDeletionPage> list;
    Handler<DeleteUsersBatch, BatchReply<UserId, AccountDeletionStatus>> deleteUsers;
    Handler<DisableUsersBatch, BatchReply<UserId>> disableUsers;
    Handler<RevokeInvitesBatch, BatchReply<InviteId>> revokeInvites;
    Handler<MoveNodesBatch, BatchReply<NodeId>> move;
    Handler<TrashNodesBatch, BatchReply<NodeId, TrashId>> trash;
    Handler<RestoreTrashBatch, BatchReply<TrashId, NodeId>> restore;
    Handler<PurgeTrashBatch, BatchReply<TrashId>> purge;

    TaskSubmission submit(RequestContext ctx, ListDeletions command, Completion<BoundDeletionPage> callback) override {
        return list(std::move(ctx), std::move(command), std::move(callback));
    }

    TaskSubmission submit(RequestContext ctx, DeleteUsersBatch command, Completion<BatchReply<UserId, AccountDeletionStatus>> callback) override {
        return deleteUsers(std::move(ctx), std::move(command), std::move(callback));
    }

    TaskSubmission submit(RequestContext ctx, DisableUsersBatch command, Completion<BatchReply<UserId>> callback) override {
        return disableUsers(std::move(ctx), std::move(command), std::move(callback));
    }

    TaskSubmission submit(RequestContext ctx, RevokeInvitesBatch command, Completion<BatchReply<InviteId>> callback) override {
        return revokeInvites(std::move(ctx), std::move(command), std::move(callback));
    }

    TaskSubmission submit(RequestContext ctx, MoveNodesBatch command, Completion<BatchReply<NodeId>> callback) override {
        return move(std::move(ctx), std::move(command), std::move(callback));
    }

    TaskSubmission submit(RequestContext ctx, TrashNodesBatch command, Completion<BatchReply<NodeId, TrashId>> callback) override {
        return trash(std::move(ctx), std::move(command), std::move(callback));
    }

    TaskSubmission submit(RequestContext ctx, RestoreTrashBatch command, Completion<BatchReply<TrashId, NodeId>> callback) override {
        return restore(std::move(ctx), std::move(command), std::move(callback));
    }

    TaskSubmission submit(RequestContext ctx, PurgeTrashBatch command, Completion<BatchReply<TrashId>> callback) override {
        return purge(std::move(ctx), std::move(command), std::move(callback));
    }
};
}  // namespace anof::testing
