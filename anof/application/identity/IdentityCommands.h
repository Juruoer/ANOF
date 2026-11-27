#pragma once

#include <anof/application/RequestContext.h>
#include <anof/domain/drive/NodeDetails.h>
#include <anof/domain/drive/Quota.h>
#include <anof/domain/drive/Space.h>
#include <anof/domain/identity/AuthenticationSource.h>
#include <anof/domain/identity/Invite.h>
#include <anof/domain/identity/Session.h>
#include <anof/domain/identity/User.h>

namespace anof {
struct RegisterCommand {
    LoginName login;
    DisplayName displayName;
    PasswordInput password;
    InviteTokenText invite;
    AuthenticationSource source;
};
struct LoginCommand {
    LoginName login;
    PasswordInput password;
    CredentialMode mode;
    AuthenticationSource source;
};
struct LoginResult {
    SecretToken accessToken;
    UtcTime expiresAt;
    UserProfile user;
};
struct LogoutCommand {};
struct GetMeCommand {};
struct CurrentUserView {
    UserProfile user;
    InstanceId instanceId;
};
using InviteLifetimeSeconds = Quantity<struct InviteLifetimeTag, 1, 2592000>;
struct CreateInviteCommand {
    InviteUseLimit maxUses;
    InviteLifetimeSeconds validFor;
};
struct RevokeInviteCommand {
    InviteId id;
};
struct CreatedInvite {
    InviteInfo invite;
    SecretToken token;
};
struct ListSpacesCommand {};
struct SpaceView {
    Space space;
    QuotaSnapshot quota;
    std::optional<QuotaSnapshot> myContribution;
};
struct GetNodeCommand {
    NodeId id;
};
// transport 检查游标编码与结构；应用在同一读快照中检查用户/空间/目录绑定及可见性。
}  // namespace anof
