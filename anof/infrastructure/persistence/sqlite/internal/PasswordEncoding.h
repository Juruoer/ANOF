// 统一账户和分享凭据的 Argon2id 存量编码检查。
#pragma once
#include <anof/domain/identity/Secrets.h>
namespace anof::infrastructure::sqlite::detail {
/// 按配置预算检查存量编码，不执行口令计算。
inline bool validHash(const EncodedPasswordHash& hash, PasswordHashLimits limits) {
    if (limits.maxMemoryKiB < 8 || limits.maxMemoryKiB > 262144 || !limits.maxIterations || limits.maxIterations > 10 ||
        limits.maxParallelism != 1)
        return false;
    auto checked = EncodedPasswordHash::parse(hash.view(), limits);
    const auto text = hash.view();
    const auto saltStart = text.find('$', 16);
    const auto hashStart = saltStart == text.npos ? text.npos : text.find('$', saltStart + 1);
    return checked && saltStart != text.npos && hashStart != text.npos &&
           hashStart - saltStart - 1 == 22 && text.size() - hashStart - 1 == 43;
}
}  // namespace anof::infrastructure::sqlite::detail
