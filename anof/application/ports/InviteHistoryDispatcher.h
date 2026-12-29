// 提交邀请码回看请求。

#pragma once

#include <anof/application/batch/BatchCommands.h>
#include <anof/application/identity/IdentityCommands.h>
#include <anof/application/ports/TaskDispatcher.h>

namespace anof {
/// 读取仍可回看的邀请码明文。
struct RevealInviteCommand {
    InviteId id;
};

/// 将邀请码明文交给获授权的读取者，禁止写入日志。
struct RevealedInvite {
    InviteInfo invite;
    SecretToken token;
};

/// 为管理员提供异步回看邀请码的入口。
/// 沿用 IdentityDispatcher 的所属事件循环、接纳和完成通知规则。
class InviteHistoryDispatcher {
public:
    virtual ~InviteHistoryDispatcher() = default;

    /// 异步读取仍可回看的邀请码明文。
    virtual TaskSubmission submit(RequestContext, RevealInviteCommand, Completion<RevealedInvite>) = 0;
};
}  // namespace anof
