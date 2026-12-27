// 提供身份业务所需的类型化标识生成入口。

#pragma once

#include <anof/application/ports/IdentityIdGenerator.h>

#include <memory>

namespace anof::infrastructure::crypto {

/// 初始化 libsodium 后创建身份标识生成器，生成的随机标识仍须由仓储检查唯一性。
Result<std::unique_ptr<IdentityIdGenerator>> makeSodiumIdentityIdGenerator();

}  // namespace anof::infrastructure::crypto
