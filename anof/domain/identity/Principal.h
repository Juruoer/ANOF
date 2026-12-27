// 表示鉴权后的操作主体，供空间访问和业务授权使用。

#pragma once

#include <anof/core/Id.h>
#include <anof/core/Quantity.h>

namespace anof {

/// 标识授权时使用的账户角色，不能从请求参数推断。
enum class UserRole { Member,
                      Administrator };

/// 为当前事务的授权判断提供已验证的用户标识、角色和认证代次。后续事务必须重新验证身份。
struct Principal {
    UserId userId;
    UserRole role;
    AuthEpoch authEpoch;
};

}  // namespace anof
