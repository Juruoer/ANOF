// 为持锁测试实例构造与明文模式匹配的内容保护对象。

#pragma once

#include <anof/infrastructure/crypto/SodiumContentKeyStore.h>

namespace anof::infrastructure::sqlite::testing {
/// 从实际密钥仓储取得明文保护对象，避免绕过绑定入口。
inline std::unique_ptr<ContentProtection> plainProtection(const std::filesystem::path& root) {
    auto store = crypto::makeSodiumContentKeyStore();
    return std::get<std::unique_ptr<ContentProtection>>(store.value()->load({}, { root }, ContentBinding{}));
}
}  // namespace anof::infrastructure::sqlite::testing
