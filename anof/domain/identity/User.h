// 区分账户资料和验密快照，供跨阶段操作检查身份是否发生变化。

#pragma once

#include <anof/core/Clock.h>
#include <anof/domain/identity/IdentityValues.h>
#include <anof/domain/identity/Principal.h>
#include <anof/domain/identity/Secrets.h>

namespace anof {
/// 可向调用方提供的账户资料，不含密码摘要。
struct UserProfile {
    UserId id;
    LoginName login;
    DisplayName displayName;
    UserRole role;
    bool enabled;
    AuthEpoch authEpoch;
    Revision revision;
    UtcTime createdAt;
    UtcTime updatedAt;
};

/// 用户列表按规范 UserId 升序；位置只用于 seek，不携带身份或权限。
struct UserListPosition {
    UserId id;
};

/// 事务外验密所需的凭据快照，使用结果前要复核相关版本。
struct PasswordSnapshot {
    UserId userId;
    EncodedPasswordHash encodedHash;
    PasswordVersion passwordVersion;
    AuthEpoch authEpoch;
    Revision userRevision;
    bool enabled;
};

/// 将验密结论绑定到密码版本、认证代次和用户记录版本。
struct PasswordExpectation {
    PasswordVersion passwordVersion;
    AuthEpoch authEpoch;
    Revision userRevision;
};

/// 登记账户所需的初始资料，密码须预先完成编码。
struct NewUser {
    UserProfile profile;
    EncodedPasswordHash encodedHash;
    PasswordVersion passwordVersion;
};
}  // namespace anof
