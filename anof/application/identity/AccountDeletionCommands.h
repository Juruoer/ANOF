// 定义本人或管理员发起的注销请求及任务状态查询。

#pragma once

#include <anof/application/identity/AccountCommands.h>

namespace anof {
/// 以本人凭据申请注销当前账户。
struct DeleteOwnAccount {};

/// 由管理员验证身份后代为注销目标账户。
struct DeleteManagedAccount {
    UserId target;
};

/// 受理本人或管理员提出的注销，清理另行推进。
struct RequestAccountDeletion {
    std::variant<DeleteOwnAccount, DeleteManagedAccount> scope;
    AccountCondition expected;
    PasswordInput currentPassword;
    AuthenticationSource source;
};

/// 读取指定注销任务的进度与阻塞原因。
struct GetAccountDeletion {
    UserId target;
};
}  // namespace anof
