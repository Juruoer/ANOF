#pragma once
#include <anof/application/ports/CursorAuthenticator.h>
namespace anof::infrastructure::crypto::detail {
// 仅内部算法接缝；生产密钥只能由公开工厂随机创建。
Result<CursorTag> authenticateCursor(const std::array<unsigned char, kCursorKeyBytes>&, std::string_view);
}  // namespace anof::infrastructure::crypto::detail
