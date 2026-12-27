// 将整批目标作为一次调度请求交付，按输入顺序返回各项结果。

#pragma once

#include <anof/application/RequestContext.h>
#include <anof/application/batch/BatchCommands.h>
#include <anof/application/ports/TaskDispatcher.h>

namespace anof {
/// 提交批量禁用、注销和撤销邀请的请求，并提供注销进度列表。
/// 一次提交一个自有命令；拒绝无回调，接纳后延后恰一次完成。
/// 已开始写入后，能回复时返回完整逐项结果，不用顶层错误掩盖已提交项。
class ManagementBatchDispatcher {
public:
    virtual ~ManagementBatchDispatcher() = default;

    /// 按可选状态分页读取注销任务。
    virtual TaskSubmission submit(RequestContext, ListDeletions, Completion<BoundDeletionPage>) = 0;

    /// 逐项启动账户注销，复用本批的管理员验密结果。
    virtual TaskSubmission submit(RequestContext, DeleteUsersBatch, Completion<BatchReply<UserId, AccountDeletionStatus>>) = 0;

    /// 逐账户禁用，保留先前已成功项。
    virtual TaskSubmission submit(RequestContext, DisableUsersBatch, Completion<BatchReply<UserId>>) = 0;

    /// 逐项撤销邀请，保留可见的历史记录。
    virtual TaskSubmission submit(RequestContext, RevokeInvitesBatch, Completion<BatchReply<InviteId>>) = 0;
};

/// 逐项提交文件管理操作，批次中途停止也要交付已执行项的结果。
class DriveBatchDispatcher {
public:
    virtual ~DriveBatchDispatcher() = default;

    /// 将各节点移到同一父目录，分别返回执行结果。
    virtual TaskSubmission submit(RequestContext, MoveNodesBatch, Completion<BatchReply<NodeId>>) = 0;

    /// 逐项把节点及其子树送入回收站。
    virtual TaskSubmission submit(RequestContext, TrashNodesBatch, Completion<BatchReply<NodeId, TrashId>>) = 0;

    /// 逐项尝试恢复到原位置。
    virtual TaskSubmission submit(RequestContext, RestoreTrashBatch, Completion<BatchReply<TrashId, NodeId>>) = 0;

    /// 逐项永久清除回收记录对应的子树。
    virtual TaskSubmission submit(RequestContext, PurgeTrashBatch, Completion<BatchReply<TrashId>>) = 0;
};
}  // namespace anof
