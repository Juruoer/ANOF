// 描述账户、邀请、会话和额度变更要随业务写入保存的审计事实。

#pragma once

#include <anof/core/Clock.h>
#include <anof/core/Id.h>
#include <anof/domain/drive/Quota.h>

#include <variant>

namespace anof {
/// 标记实例初始账户和空间已经建立。
struct InstanceInitialized {
    UserId administrator;
    InstanceId instance;
};

/// 记录邀请签发，不保存可兑换的明文。
struct InviteCreated {
    UserId actor;
    InviteId invite;
};

/// 指出被撤销的邀请，历史仍可单独管理。
struct InviteRevoked {
    UserId actor;
    InviteId invite;
};

/// 关联成功注册与其使用的邀请。
struct UserRegistered {
    UserId subject;
    InviteId invite;
};

/// 记录会话签发，不能包含可重放凭据。
struct SessionCreated {
    UserId subject;
};

/// 记录会话撤销，与账户禁用区分。
struct SessionRevoked {
    UserId subject;
};

/// 标识由本地管理流程发起的密码重置。
struct AdministratorPasswordReset {
    UserId subject;
};

/// 标识账户密码变更，不包含新旧密码。
struct PasswordChanged {
    UserId subject;
};

/// 记录账户恢复启用。
struct UserEnabled {
    UserId actor;
    UserId subject;
};

/// 记录账户禁用，不代表永久注销。
struct UserDisabled {
    UserId actor;
    UserId subject;
};

/// 标识展示资料发生变更。
struct DisplayNameChanged {
    UserId subject;
};

/// 记录特定计费范围内的额度变更。
struct QuotaChanged {
    UserId actor;
    QuotaScope scope;
};

/// 标识实例的新账户默认额度发生变更。
struct QuotaDefaultsChanged {
    UserId actor;
    InstanceId instance;
};

/// 按事件种类保留身份或额度变更的审计事实。
using IdentityAction = std::variant<InstanceInitialized, InviteCreated, InviteRevoked, UserRegistered, SessionCreated,
                                    SessionRevoked, PasswordChanged, UserEnabled, UserDisabled, DisplayNameChanged,
                                    QuotaChanged, QuotaDefaultsChanged, AdministratorPasswordReset>;

/// 行为 variant 强制所需归属字段；不接收任意 action 字符串、JSON 或秘密。
struct IdentityEvent {
    RequestId requestId;
    UtcTime occurredAt;
    IdentityAction action;
};
}  // namespace anof
