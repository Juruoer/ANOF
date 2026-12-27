// 提供绑定实例身份的邀请密钥仓储。

#pragma once
#include <anof/application/ports/InviteProtection.h>

namespace anof::infrastructure::system {
/// 构造无路径状态的仓储，每次操作从调用方持有的租约或维护目标定位密钥。
Result<std::unique_ptr<InviteKeyStore>> makeLinuxInviteKeyStore();
}  // namespace anof::infrastructure::system
