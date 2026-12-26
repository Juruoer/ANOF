#pragma once
#include <anof/application/ports/ContentStore.h>
#include <anof/infrastructure/crypto/internal/SecretBuffer.h>

namespace anof::infrastructure::crypto::detail {
using ContentKey = SecretBuffer<unsigned char, 32>;
struct SodiumContentProtection final : ContentProtection {
    ContentBinding identity;
    ContentKey key;
    ContentBinding binding() const noexcept override { return identity; }
};
}  // namespace anof::infrastructure::crypto::detail
