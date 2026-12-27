// 将可公开的内容绑定和仅限适配器访问的主密钥保存在一起。

#pragma once
#include <anof/application/ports/ContentStore.h>
#include <anof/infrastructure/crypto/internal/SecretBuffer.h>

namespace anof::infrastructure::crypto::detail {
/// 按固定长度保存外部主密钥，离开作用域时擦除。
using ContentKey = SecretBuffer<unsigned char, 32>;
/// 保存实例的内容绑定和对应的解封材料。明文模式仅使用绑定，加密模式还持有主密钥。
struct SodiumContentProtection final : ContentProtection {
    ContentBinding identity;
    ContentKey key;
    ContentBinding binding() const noexcept override { return identity; }
};
}  // namespace anof::infrastructure::crypto::detail
