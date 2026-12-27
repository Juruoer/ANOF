// 逐项复核批次身份，避免后续操作沿用已经失效的授权。

#pragma once

#include <anof/application/ports/AuthorizationReader.h>

namespace anof {
/// 批次首项前取得的身份只用于比较。每一项仍从本事务读取当前会话和权限。
inline Result<Principal> requireBatchSession(AuthorizationReader& reader, const SessionCredential& credential,
                                             UtcTime now, const Principal* initial) {
    auto actor = reader.requireActiveSession(credential, now);
    if (!actor) return actor.error();
    if (initial && (actor.value().userId != initial->userId || actor.value().authEpoch != initial->authEpoch ||
                    actor.value().role != initial->role)) return ErrorCode::Unauthenticated;
    return actor;
}
}  // namespace anof
