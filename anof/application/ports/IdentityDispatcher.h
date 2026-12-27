// 约定身份和账户请求如何跨越元数据与密码计算阶段交付结果。

#pragma once

#include <anof/application/identity/AccountCommands.h>
#include <anof/application/identity/IdentityCommands.h>
#include <anof/application/ports/TaskDispatcher.h>

namespace anof {
/// 异步提交注册、登录、会话和账户管理请求。
/// 在所属事件循环移交自有命令。同步拒绝时不回调，接纳后延后通知一次。
/// 回调只弱引用 HTTP 对象。各阶段共用一个任务标识，等待口令计算时不持有事务。
class IdentityDispatcher {
public:
    virtual ~IdentityDispatcher() = default;

    /// 异步使用邀请码注册账户，密码和邀请码随请求移交。
    virtual TaskSubmission submit(RequestId, RegisterCommand, Completion<UserProfile>) = 0;

    /// 异步验证登录凭据并按请求的模式签发会话。
    virtual TaskSubmission submit(RequestId, LoginCommand, Completion<LoginResult>) = 0;

    /// 异步撤销本次请求使用的会话。
    virtual TaskSubmission submit(RequestContext, LogoutCommand, Completion<void>) = 0;

    /// 异步读取当前会话对应的账户。
    virtual TaskSubmission submit(RequestContext, GetMeCommand, Completion<CurrentUserView>) = 0;

    /// 按指定使用次数和期限签发邀请码。
    virtual TaskSubmission submit(RequestContext, CreateInviteCommand, Completion<CreatedInvite>) = 0;

    /// 异步使指定邀请失效，保留历史记录。
    virtual TaskSubmission submit(RequestContext, RevokeInviteCommand, Completion<void>) = 0;

    /// 异步列出当前身份可访问的空间。
    virtual TaskSubmission submit(RequestContext, ListSpacesCommand, Completion<std::vector<SpaceView>>) = 0;

    /// 异步读取指定节点的元数据，不读取文件正文。
    virtual TaskSubmission submit(RequestContext, GetNodeCommand, Completion<NodeDetails>) = 0;

    /// 异步修改当前账户的显示名称，保留登录名。
    virtual TaskSubmission submit(RequestContext, UpdateDisplayNameCommand, Completion<UserProfile>) = 0;

    /// 异步验证原密码并替换当前账户的凭据。
    virtual TaskSubmission submit(RequestContext, ChangePasswordCommand, Completion<void>) = 0;

    /// 以管理员身份读取指定账户。
    virtual TaskSubmission submit(RequestContext, GetUserCommand, Completion<AdminUserView>) = 0;

    /// 按预期版本启用或禁用目标账户。
    virtual TaskSubmission submit(RequestContext, SetUserEnabledCommand, Completion<AdminUserView>) = 0;

    /// 异步查询指定范围的用量、预留和限额。
    virtual TaskSubmission submit(RequestContext, GetQuotaCommand, Completion<ManagedQuota>) = 0;

    /// 按预期版本修改逻辑额度上限。
    virtual TaskSubmission submit(RequestContext, SetQuotaLimitCommand, Completion<ManagedQuota>) = 0;
};
}  // namespace anof
