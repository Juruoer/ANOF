// 根据验密前后的身份快照决定登录结果，限制何时可以透露禁用状态。

#pragma once

#include <anof/domain/identity/User.h>

namespace anof {
/// 验密后在最终事务复核。不存在、版本变化或密码错误均不透露账户状态。
inline Result<void> checkLoginCredentials(bool verified, const PasswordSnapshot* before,
                                          const PasswordSnapshot* current) {
    if (!verified || !before || !current || before->userId != current->userId ||
        before->passwordVersion != current->passwordVersion || before->authEpoch != current->authEpoch ||
        before->userRevision != current->userRevision || before->enabled != current->enabled)
        return ErrorCode::InvalidCredentials;
    if (!current->enabled) return ErrorCode::AccountDisabled;
    return {};
}
}  // namespace anof
