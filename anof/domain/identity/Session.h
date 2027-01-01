// 保存会话与账户的绑定、有效期和失效依据。

#pragma once

#include <anof/core/Clock.h>
#include <anof/core/Id.h>
#include <anof/domain/identity/IdentityValues.h>
#include <anof/domain/identity/LoginOrigin.h>
#include <anof/domain/identity/Secrets.h>

#include <optional>

namespace anof {
/// 仅向会话所有者展示，current 相对于本次请求使用的凭据计算。
struct ActiveSession {
    SessionId id;
    CredentialMode mode;
    UtcTime createdAt;
    UtcTime expiresAt;
    bool current;
    std::optional<LoginOrigin> origin{};
};

/// 描述需要持久化的会话，凭据只保存摘要。
struct NewSession {
    SessionDigest digest;
    UserId userId;
    AuthEpoch authEpoch;
    CredentialMode mode;
    UtcTime createdAt;
    UtcTime expiresAt;
    LoginOrigin origin;
};

/// 将会话明文交付给调用者，持久化使用其配套摘要。
struct IssuedSessionToken {
    SecretToken text;
    SessionDigest digest;
};

/// 将可兑换的邀请码和用于查找邀请的摘要一起交付。
struct IssuedInviteToken {
    SecretToken text;
    InviteDigest digest;
};
}  // namespace anof
