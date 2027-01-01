// 将登录列表及退出其他设备的请求交给身份执行器。
#pragma once

#include <anof/application/RequestContext.h>
#include <anof/application/ports/TaskDispatcher.h>
#include <anof/domain/identity/Session.h>
#include <anof/domain/identity/SessionSettings.h>

#include <vector>

namespace anof {
/// 列出本次凭据所属账户的有效登录。
struct ListSessionsCommand {};
/// 退出另一条登录，当前登录仍使用 LogoutCommand。
struct RevokeSessionCommand {
    SessionId target;
};
/// 保留发起请求的会话，退出其他全部登录。
struct RevokeOtherSessionsCommand {};

/// 已有会话数可能高于新配置的签发上限，列表仍需完整返回。
struct ActiveSessionList {
    std::vector<ActiveSession> items;
    ActiveSessionLimit maxActiveSessions;
};

/// 继承身份调度的所属循环约束。接纳后延后通知一次，拒绝时不回调。
class SessionManagementDispatcher {
public:
    virtual ~SessionManagementDispatcher() = default;

    /// 查询本人会话并标记请求来源。
    virtual TaskSubmission submit(RequestContext, ListSessionsCommand, Completion<ActiveSessionList>) = 0;
    /// 撤销指定的其他会话。
    virtual TaskSubmission submit(RequestContext, RevokeSessionCommand, Completion<void>) = 0;
    /// 在一个事务内撤销其他会话。
    virtual TaskSubmission submit(RequestContext, RevokeOtherSessionsCommand, Completion<void>) = 0;
};
}  // namespace anof
