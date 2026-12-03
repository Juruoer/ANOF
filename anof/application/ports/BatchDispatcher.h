#pragma once

#include <anof/application/RequestContext.h>
#include <anof/application/batch/BatchCommands.h>
#include <anof/application/ports/TaskDispatcher.h>

namespace anof {
// 一次提交一个自有命令；拒绝无回调，接纳后延后恰一次完成。
// 已开始写入后，能回复时返回完整逐项结果，不用顶层错误掩盖已提交项。
class ManagementBatchDispatcher {
public:
    virtual ~ManagementBatchDispatcher() = default;
    virtual TaskSubmission submit(RequestContext, ListDeletions, Completion<BoundDeletionPage>) = 0;
    virtual TaskSubmission submit(RequestContext, DeleteUsersBatch, Completion<BatchReply<UserId, AccountDeletionStatus>>) = 0;
    virtual TaskSubmission submit(RequestContext, DisableUsersBatch, Completion<BatchReply<UserId>>) = 0;
    virtual TaskSubmission submit(RequestContext, RevokeInvitesBatch, Completion<BatchReply<InviteId>>) = 0;
};
class DriveBatchDispatcher {
public:
    virtual ~DriveBatchDispatcher() = default;
    virtual TaskSubmission submit(RequestContext, MoveNodesBatch, Completion<BatchReply<NodeId>>) = 0;
    virtual TaskSubmission submit(RequestContext, TrashNodesBatch, Completion<BatchReply<NodeId, TrashId>>) = 0;
    virtual TaskSubmission submit(RequestContext, RestoreTrashBatch, Completion<BatchReply<TrashId, NodeId>>) = 0;
    virtual TaskSubmission submit(RequestContext, PurgeTrashBatch, Completion<BatchReply<TrashId>>) = 0;
};
}  // namespace anof
