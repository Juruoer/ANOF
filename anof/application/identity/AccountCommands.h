// 描述账户资料、状态、密码和额度变更所需的输入及版本条件。

#pragma once

#include <anof/core/Page.h>
#include <anof/domain/drive/Quota.h>
#include <anof/domain/identity/AuthenticationSource.h>
#include <anof/domain/identity/User.h>

#include <optional>
#include <variant>

namespace anof {
/// 保留条件的资源种类与绑定；应用在授权、目标检查之后比较，不能只传 revision。
struct UserCondition {
    UserId id;
    Revision revision;
};

/// 限定要更新的额度及其版本。
struct QuotaCondition {
    QuotaScope scope;
    Revision revision;
};

/// 将账户更新绑定到目标身份和读取时的版本。
using AccountCondition = std::variant<UserCondition, QuotaCondition>;

/// 管理员读取单个账户时使用的视图。
struct AdminUserView {
    UserProfile user;
    SpaceId privateSpaceId;
};

/// 将额度读数与下次修改所需的条件一起返回。
struct ManagedQuota {
    QuotaScope scope;
    QuotaSnapshot quota;
};

/// 修改当前账户的显示名称，保留登录名。
struct UpdateDisplayNameCommand {
    AccountCondition expected;
    DisplayName displayName;
};

/// 验证原密码并替换当前账户的凭据。
struct ChangePasswordCommand {
    AccountCondition expected;
    PasswordInput currentPassword;
    PasswordInput newPassword;
    AuthenticationSource source;
};

/// 以管理员身份读取指定账户。
struct GetUserCommand {
    UserId id;
};

/// 按预期版本启用或禁用目标账户。
struct SetUserEnabledCommand {
    UserId id;
    AccountCondition expected;
    bool enabled;
};

/// 查询指定范围的用量、预留和限额。
struct GetQuotaCommand {
    QuotaScope scope;
};

/// 按预期版本修改逻辑额度上限。
struct SetQuotaLimitCommand {
    QuotaScope scope;
    AccountCondition expected;
    QuotaDelta limit;
};
}  // namespace anof
