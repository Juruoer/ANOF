// 提供邀请凭据到查询摘要的转换入口。

#pragma once

#include <anof/application/ports/InviteTokenCodec.h>

#include <memory>

namespace anof::infrastructure::crypto {

/// 初始化 libsodium 后创建邀请摘要编码器，调用时先验证邀请前缀再摘要随机字节。
Result<std::unique_ptr<InviteTokenCodec>> makeSodiumInviteTokenCodec();

}  // namespace anof::infrastructure::crypto
