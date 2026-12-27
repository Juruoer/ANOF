// 衔接初始化资格、邀请密钥文件与离线检查副本。

#pragma once
#include <anof/application/ports/ContentStore.h>
#include <anof/infrastructure/system/LinuxInviteKeyStore.h>

namespace anof::infrastructure::system::detail {
/// 消费新建租约的一次性密钥创建资格。
bool takeFreshKeySlot(const InitializationLease&);
/// 从借用目录加载邀请密钥，并绑定给指定实例。
Result<std::unique_ptr<InviteProtection>> loadInviteKey(int directory, InstanceId);
/// 核对标记和内容绑定，再加载该实例的邀请保护对象。
Result<std::unique_ptr<InviteProtection>> instanceProtection(const InstanceLease&, const ContentProtection* = nullptr);
/// 借用捕获副本中的保护对象，副本销毁后指针失效。
const InviteProtection* capturedProtection(const InspectionCapture&);
}  // namespace anof::infrastructure::system::detail
