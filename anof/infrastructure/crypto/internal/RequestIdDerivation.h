// 定义请求身份派生的输入宽度和可独立验证的编码入口。

#pragma once

#include <anof/core/Id.h>
#include <anof/infrastructure/crypto/internal/SodiumSupport.h>

#include <array>
#include <cstdint>

namespace anof::infrastructure::crypto::detail {

/// 单次启动内共享的秘密随机种子，不能记录到日志。
using RequestIdentitySeed = std::array<unsigned char, 32>;
/// 截断前的完整派生结果，不能当作请求身份直接输出。
using RequestIdentityDigest = std::array<unsigned char, 32>;

/// 取摘要前 16 字节生成请求标识，全零时调整末字节以避开空标识。
RequestId requestIdFromDigest(const RequestIdentityDigest& digest);
/// 按连接与请求序号同步派生，哈希失败抛出异常。
RequestId deriveRequestId(const RequestIdentitySeed& seed, std::uint64_t connection,
                          std::uint64_t request, Sha256 sha256);

}  // namespace anof::infrastructure::crypto::detail
