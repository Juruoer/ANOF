// 衔接初始化资格、分享密钥文件与离线检查副本。

#pragma once
#include <anof/application/ports/ContentStore.h>
#include <anof/infrastructure/system/LinuxShareKeyStore.h>

namespace anof::infrastructure::system::detail {
/// 消费新建租约的一次性密钥创建资格。
bool takeFreshShareKeySlot(const InitializationLease&);
/// 从借用目录加载分享密钥，并绑定给指定实例。
Result<std::unique_ptr<ShareProtection>> loadShareKey(int directory, InstanceId);
/// 在捕获对象的生命周期内借用源实例保护对象，不复制密钥文件。
const ShareProtection* capturedShares(const InspectionCapture&);
}  // namespace anof::infrastructure::system::detail
