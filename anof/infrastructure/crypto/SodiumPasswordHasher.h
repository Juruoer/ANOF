// 提供显式指定计算和验证预算的口令适配器。

#pragma once

#include <anof/application/ports/PasswordHasher.h>
#include <anof/infrastructure/crypto/SodiumPasswordPolicy.h>

#include <memory>

namespace anof::infrastructure::crypto {

/// 创建口令散列与验证适配器。工厂先校验策略再初始化 libsodium，成功后适配器持有策略副本。
Result<std::unique_ptr<PasswordHasher>> makeSodiumPasswordHasher(const SodiumPasswordPolicy& policy);

}  // namespace anof::infrastructure::crypto
