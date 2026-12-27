// 提供实例内容保护与独立内容身份的构造入口。

#pragma once
#include <anof/application/ports/ContentStore.h>

namespace anof::infrastructure::crypto {
/// 构造密钥仓储，实际路径访问和绑定校验发生在 load 期间。
Result<std::unique_ptr<ContentKeyStore>> makeSodiumContentKeyStore();
/// 创建内容身份生成器，不读取实例或文件。
Result<std::unique_ptr<ContentIdGenerator>> makeSodiumContentIdGenerator();
}  // namespace anof::infrastructure::crypto
