// 提交邀请码回看及单项或批量隐藏请求。

#pragma once

#include <anof/application/batch/BatchCommands.h>
#include <anof/application/identity/IdentityCommands.h>
#include <anof/application/ports/TaskDispatcher.h>

namespace anof {
/// 读取仍可回看的邀请码明文。
struct RevealInviteCommand {
    InviteId id;
};

/// 隐藏失效邀请并移除可回看的密文。
struct HideInviteCommand {
    InviteId id;
};

/// 将邀请码明文交给获授权的读取者，禁止写入日志。
struct RevealedInvite {
    InviteInfo invite;
    SecretToken token;
};

/// 返回隐藏操作后的可见性信息。
struct InviteVisibility {
    InviteId id;
    UtcTime hiddenAt;
};

/// 为管理员提供异步回看邀请码、单项和批量隐藏邀请历史的入口。
/// 沿用 IdentityDispatcher 的所属事件循环、接纳和完成通知规则。
class InviteHistoryDispatcher {
public:
    virtual ~InviteHistoryDispatcher() = default;

    /// 异步读取仍可回看的邀请码明文。
    virtual TaskSubmission submit(RequestContext, RevealInviteCommand, Completion<RevealedInvite>) = 0;

    /// 异步隐藏失效邀请并移除可回看的密文。
    virtual TaskSubmission submit(RequestContext, HideInviteCommand, Completion<InviteVisibility>) = 0;

    /// 按邀请逐项隐藏历史，仍有效的邀请会被拒绝。
    virtual TaskSubmission submit(RequestContext, HideInvitesBatch, Completion<BatchReply<InviteId>>) = 0;
};
}  // namespace anof
