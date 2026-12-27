// 随请求携带服务端生成的关联标识和可供用例重新验证的身份信息。

#pragma once

#include <anof/core/Id.h>
#include <anof/domain/identity/IdentityValues.h>

namespace anof {
/// 携带可信入口分配的请求标识和待校验的身份，业务写入仍需在事务内授权。
struct RequestContext {
    SessionCredential credential;
    RequestId requestId;
};
}  // namespace anof
