// 分离节点标识的随机采样和确定性编码。

#pragma once

#include <anof/core/Id.h>

#include <array>

namespace anof::infrastructure::crypto::detail {

/// 将随机字节编码为节点标识。生产生成器每次提供新鲜随机字节。
Result<NodeId> nodeIdFromRandomBytes(std::array<unsigned char, 16> bytes);

}  // namespace anof::infrastructure::crypto::detail
