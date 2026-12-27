// 约定邀请密钥的存放、实例相关标识和保护对象的创建。

#pragma once
#include <anof/application/ports/InviteProtection.h>
#include <anof/infrastructure/crypto/internal/SecretBuffer.h>

namespace anof::infrastructure::crypto::detail {
/// 保存一个实例的邀请密钥，不能用内容主密钥替代。
using InviteKey = SecretBuffer<unsigned char, 32>;
/// 结合实例身份和密钥计算可存储的绑定标识。
InviteKeyId identify(InstanceId, const InviteKey&);
/// 创建绑定实例的邀请凭据保护对象。对象保存密钥副本，不依赖输入缓冲区的寿命。
std::unique_ptr<InviteProtection> protect(InstanceId, const InviteKey&);
}  // namespace anof::infrastructure::crypto::detail
