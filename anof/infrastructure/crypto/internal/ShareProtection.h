// 约定分享密钥的存放、实例相关标识和保护对象的创建。

#pragma once
#include <anof/application/ports/ShareProtection.h>
#include <anof/infrastructure/crypto/internal/SecretBuffer.h>

namespace anof::infrastructure::crypto::detail {
/// 保存一个实例的分享密钥，不能用内容主密钥替代。
using ShareKey = SecretBuffer<unsigned char, 32>;
/// 结合实例身份和密钥计算可存储的绑定标识。
ShareKeyId identifyShare(InstanceId, const ShareKey&);
/// 创建绑定实例的分享凭据保护对象。对象保存密钥副本，不依赖输入缓冲区的寿命。
std::unique_ptr<ShareProtection> protectShare(InstanceId, const ShareKey&);
}  // namespace anof::infrastructure::crypto::detail
