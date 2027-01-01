// 为 HTTP 和调度测试提供可控制的会话提交入口。未安排的操作同步拒绝。
#pragma once
#include <anof/application/ports/SessionManagementDispatcher.h>

#include <functional>
#include <utility>

namespace anof::testing {
/// 测试可保存完成回调以安排迟到通知、撤销竞争或未知提交结果。
struct SessionManagementFixture final : SessionManagementDispatcher {
    template <class Command, class Value>
    using Handler = std::function<TaskSubmission(RequestContext, Command, Completion<Value>)>;

    Handler<ListSessionsCommand, ActiveSessionList> list;
    Handler<RevokeSessionCommand, void> revoke;
    Handler<RevokeOtherSessionsCommand, void> others;

    TaskSubmission submit(RequestContext ctx, ListSessionsCommand cmd, Completion<ActiveSessionList> cb) override {
        if (!list) return SubmitError::QueueFull;
        return list(ctx, cmd, std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, RevokeSessionCommand cmd, Completion<void> cb) override {
        if (!revoke) return SubmitError::QueueFull;
        return revoke(ctx, cmd, std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, RevokeOtherSessionsCommand cmd, Completion<void> cb) override {
        if (!others) return SubmitError::QueueFull;
        return others(ctx, cmd, std::move(cb));
    }
};
}  // namespace anof::testing
