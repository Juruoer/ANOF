// 用作用域限制临时敏感字节的存活时间。

#pragma once

#include <sodium.h>

#include <array>
#include <cstddef>

namespace anof::infrastructure::crypto::detail {
/// 保存固定长度的敏感数据，在析构时擦除内部数组。
/// 缓冲区不可复制，调用方须自行管理原始输入和其他副本。
template <typename T, std::size_t Size>
struct SecretBuffer {
    std::array<T, Size> bytes{};
    SecretBuffer() = default;
    SecretBuffer(const SecretBuffer&) = delete;
    SecretBuffer& operator=(const SecretBuffer&) = delete;
    ~SecretBuffer() { sodium_memzero(bytes.data(), sizeof(bytes)); }
};
}  // namespace anof::infrastructure::crypto::detail
