#pragma once
#include <anof/application/ports/CursorAuthenticator.h>

#include <memory>

namespace anof::infrastructure::crypto {
// 每次构造独立生成密钥；调用者持有到所有使用者退出，不持久化密钥。
Result<std::unique_ptr<CursorAuthenticator>> makeSodiumCursorAuthenticator();
}  // namespace anof::infrastructure::crypto
