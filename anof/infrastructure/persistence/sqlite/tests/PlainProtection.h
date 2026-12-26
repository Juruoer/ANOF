#pragma once

#include <anof/infrastructure/crypto/SodiumContentKeyStore.h>

namespace anof::infrastructure::sqlite::testing {
inline std::unique_ptr<ContentProtection> plainProtection(const std::filesystem::path& root) {
    auto store = crypto::makeSodiumContentKeyStore();
    return std::get<std::unique_ptr<ContentProtection>>(store.value()->load({}, { root }, ContentBinding{}));
}
}  // namespace anof::infrastructure::sqlite::testing
