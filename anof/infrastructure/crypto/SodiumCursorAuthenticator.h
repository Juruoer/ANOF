// 提供只在本次服务运行期间有效的游标认证器。

#pragma once
#include <anof/application/ports/CursorAuthenticator.h>

#include <memory>

namespace anof::infrastructure::crypto {
/// 创建分页游标认证器。每次独立生成不持久化的密钥，调用方须保持认证器存活至所有使用者退出。
Result<std::unique_ptr<CursorAuthenticator>> makeSodiumCursorAuthenticator();
}  // namespace anof::infrastructure::crypto
