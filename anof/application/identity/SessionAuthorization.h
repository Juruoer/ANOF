// 身份和账户用例在各自的读快照、批次写入和提交前复核中使用相同的身份比较规则。

#pragma once
#include <anof/application/RequestContext.h>
#include <anof/application/ports/MetadataTransaction.h>

namespace anof::identity {
/// 先核验当下的有效会话，再核对批次最初的操作者。身份变化优先于管理员权限不足。
inline Result<Principal> authorize(AuthorizationReader& reader, const RequestContext& context, Clock& clock,
                                   bool admin = false, const Principal* expected = nullptr) {
    auto user = reader.requireActiveSession(context.credential, clock.now());
    if (!user) return user.error();
    if (expected && (user.value().userId != expected->userId || user.value().authEpoch != expected->authEpoch ||
                     user.value().role != expected->role))
        return ErrorCode::Unauthenticated;
    if (admin && user.value().role != UserRole::Administrator) return ErrorCode::Forbidden;
    return user;
}

/// 在原事务中重新读取时间和授权，改密等主动撤销自身凭据的操作必须在撤销前调用。
inline Result<void> recheck(MetadataTransaction& tx, const RequestContext& context, Clock& clock, const Principal& initial) {
    auto user = authorize(tx.authorization(), context, clock, false, &initial);
    if (!user) return user.error();
    return {};
}
}  // namespace anof::identity
