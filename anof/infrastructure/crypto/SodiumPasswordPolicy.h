// 定义单次口令生成和校验允许的资源范围。

#pragma once

#include <anof/domain/identity/Secrets.h>

namespace anof::infrastructure::crypto {

/// 规定新口令的散列参数和验证存量编码的单次资源上限。
/// hashing 不得超过 verification，调用方须另外控制并发操作的总内存。
struct SodiumPasswordPolicy {
    static constexpr std::uint32_t maxMemoryKiB = 262144;
    static constexpr std::uint32_t maxIterations = 10;
    // 无默认工作参数；零初始化必须在工厂验证时拒绝。
    PasswordHashParameters hashing{};
    PasswordHashLimits verification{};
};

/// 校验 Argon2id v19 的工作参数与验证预算。允许 8..262144 KiB、1..10 次迭代，parallelism 固定为 1。
/// hashing 不得超过 verification；实现时在任何密码计算前校验。
Result<void> validateSodiumPasswordPolicy(const SodiumPasswordPolicy& policy);

}  // namespace anof::infrastructure::crypto
