// 从调用者所在的快照或事务核验会话并取得当前主体。

#pragma once

#include <anof/core/Clock.h>
#include <anof/core/Result.h>
#include <anof/domain/identity/IdentityValues.h>
#include <anof/domain/identity/Principal.h>

namespace anof {
/// 用当前快照核实会话和账户，跨事务后不能沿用旧授权结论。
class AuthorizationReader {
public:
    virtual ~AuthorizationReader() = default;

    /// 缺失、模式不符、到期、撤销、禁用或 epoch 不符统一 Unauthenticated。
    virtual Result<Principal> requireActiveSession(const SessionCredential&, UtcTime) = 0;
};
}  // namespace anof
