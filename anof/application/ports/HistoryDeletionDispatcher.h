// 在 HTTP 入口与历史删除用例之间传递自有目标和完成通知。
#pragma once
#include <anof/application/RequestContext.h>
#include <anof/application/batch/BatchCommands.h>
#include <anof/application/ports/TaskDispatcher.h>
namespace anof {
/// 删除本人的终态历史，不取消传输或删除已发布文件。
struct DeleteUploadHistoryCommand {
    UploadId id;
};
/// 管理员移除邀请记录，同时结束仍有效的注册资格。
struct DeleteInviteCommand {
    InviteId id;
};
/// 逐项删除邀请，在事务之间观察停止信号。
struct DeleteInvitesBatch {
    BatchItems<InviteTarget> targets;
    BatchStopSignal stop;
};
/// 在所属循环提交，拒绝无回调。接纳后即使取消也延后交付一次。
class HistoryDeletionDispatcher {
public:
    virtual ~HistoryDeletionDispatcher() = default;
    /// 仅在删除事务明确提交后报告成功。
    virtual TaskSubmission submit(RequestContext, DeleteUploadHistoryCommand, Completion<void>) = 0;
    /// 按管理员当前权限删除单条邀请。
    virtual TaskSubmission submit(RequestContext, DeleteInviteCommand, Completion<void>) = 0;
    /// 保留已完成项及未执行原因，回执不能包含邀请码。
    virtual TaskSubmission submit(RequestContext, DeleteInvitesBatch, Completion<BatchReply<InviteId>>) = 0;
};
}  // namespace anof
