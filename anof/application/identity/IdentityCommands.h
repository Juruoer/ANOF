// 定义登录、注册、会话管理和邀请操作在各阶段传递的数据。

#pragma once

#include <anof/application/RequestContext.h>
#include <anof/domain/drive/NodeDetails.h>
#include <anof/domain/drive/Quota.h>
#include <anof/domain/drive/Space.h>
#include <anof/domain/identity/AuthenticationSource.h>
#include <anof/domain/identity/Invite.h>
#include <anof/domain/identity/Session.h>
#include <anof/domain/identity/User.h>

#include <chrono>
#include <cstdint>

namespace anof {
/// 使用邀请码注册账户，密码和邀请码随请求移交。
struct RegisterCommand {
    LoginName login;
    DisplayName displayName;
    PasswordInput password;
    InviteTokenText invite;
    AuthenticationSource source;
};

/// 验证登录凭据并按请求的模式签发会话。
struct LoginCommand {
    LoginName login;
    PasswordInput password;
    CredentialMode mode;
    AuthenticationSource source;
    LoginClient client{};
};

/// 携带新凭据及过期时刻，令牌明文不得记入日志。
struct LoginResult {
    SecretToken accessToken;
    UtcTime expiresAt;
    UserProfile user;

    /// 用已签发的绝对期限计算 Cookie 剩余整秒。响应等待不延长有效期。
    std::int64_t remainingSeconds(UtcTime now) const noexcept {
        if (now >= expiresAt) return 0;
        // 在无符号域求差，避免 UTC 两个极值相减溢出。
        const auto micros = static_cast<std::uint64_t>(expiresAt.time_since_epoch().count()) -
                            static_cast<std::uint64_t>(now.time_since_epoch().count());
        return static_cast<std::int64_t>(micros / 1000000);
    }
};

/// 撤销本次请求使用的会话。
struct LogoutCommand {};

/// 读取当前会话对应的账户。
struct GetMeCommand {};

/// 将个人资料和所属实例标识一起返回。
struct CurrentUserView {
    UserProfile user;
    InstanceId instanceId;
};

/// 邀请码有效秒数，最长三十天。
using InviteLifetimeSeconds = Quantity<struct InviteLifetimeTag, 1, 2592000>;

/// 按指定使用次数和期限签发邀请码。
struct CreateInviteCommand {
    InviteUseLimit maxUses;
    InviteLifetimeSeconds validFor;
};

/// 使指定邀请失效，保留历史记录。
struct RevokeInviteCommand {
    InviteId id;
};

/// 将新邀请码与可公开的邀请属性分开交付。
struct CreatedInvite {
    InviteInfo invite;
    SecretToken token;
};

/// 列出当前身份可访问的空间。
struct ListSpacesCommand {};

/// 空间额度与当前账户贡献额度分别展示。
struct SpaceView {
    Space space;
    QuotaSnapshot quota;
    std::optional<QuotaSnapshot> myContribution;
};

/// 读取指定节点的元数据，不读取文件正文。
struct GetNodeCommand {
    NodeId id;
};
// transport 检查游标编码与结构；应用在同一读快照中检查用户/空间/目录绑定及可见性。
}  // namespace anof
