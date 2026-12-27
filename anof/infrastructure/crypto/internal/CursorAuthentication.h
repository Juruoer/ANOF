// 提供可用确定输入核对游标签名布局的内部入口。

#pragma once
#include <anof/application/ports/CursorAuthenticator.h>
namespace anof::infrastructure::crypto::detail {
/// 用指定密钥计算游标认证标签。固定输入供内部验证，生产密钥由公开工厂随机创建。
Result<CursorTag> authenticateCursor(const std::array<unsigned char, kCursorKeyBytes>&, std::string_view);
}  // namespace anof::infrastructure::crypto::detail
