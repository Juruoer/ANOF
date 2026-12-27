// 提供会话和邀请共享的随机凭据签发器。

#pragma once

#include <anof/application/ports/CredentialIssuer.h>

#include <memory>

namespace anof::infrastructure::crypto {

/// 创建同时签发凭据与摘要的对象，libsodium 初始化失败时不回退到其他随机源。
Result<std::unique_ptr<CredentialIssuer>> makeSodiumCredentialIssuer();

}  // namespace anof::infrastructure::crypto
