// 编排每类加密记录的附加认证数据，绑定内容身份、用途、位置和长度。

#pragma once
#include <anof/domain/transfer/Content.h>

#include <algorithm>

namespace anof {
/// 标识受保护记录的用途，避免在不同位置混用记录。
enum class ContentRecord : std::uint8_t { Envelope = 0,
                                          Tail = 1,
                                          Seal = 2,
                                          Main = 3 };

/// 携带参与认证的公开字段，编码顺序必须与读取端一致。
using ContentAssociatedData = std::array<std::uint8_t, 49>;

/// 只编码公开字段。尾记录必须在声明终点之前，最后的短块也属于主文件。
inline Result<ContentAssociatedData> contentAssociatedData(const ContentDescriptor& content, ContentRecord role,
                                                           std::int64_t index, std::int64_t size) {
    const auto prefix = contentPrefix(content);
    if (!prefix || index < 0 || size <= 0) return ErrorCode::InvalidArgument;
    const auto n = content.length.value();
    const auto count = n / kContentBlockBytes + (n % kContentBlockBytes != 0);
    switch (role) {
    case ContentRecord::Envelope:
        if (index != 0 || size != 32) return ErrorCode::InvalidArgument;
        break;
    case ContentRecord::Seal:
        if (index != count || size != 32) return ErrorCode::InvalidArgument;
        break;
    case ContentRecord::Tail:
        if (index >= count || size >= kContentBlockBytes || size >= n - index * kContentBlockBytes)
            return ErrorCode::InvalidArgument;
        break;
    case ContentRecord::Main:
        if (index >= count || size != std::min(kContentBlockBytes, n - index * kContentBlockBytes))
            return ErrorCode::InvalidArgument;
        break;
    default:
        return ErrorCode::InvalidArgument;
    }
    ContentAssociatedData out{};
    std::copy(prefix.value().begin(), prefix.value().end(), out.begin());
    out[32] = static_cast<std::uint8_t>(role);
    for (std::size_t i = 0; i < 8; ++i, index >>= 8, size >>= 8) {
        out[33 + i] = static_cast<std::uint8_t>(index);
        out[41 + i] = static_cast<std::uint8_t>(size);
    }
    return out;
}
}  // namespace anof
