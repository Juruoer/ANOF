// 声明邀请密钥绑定和存量邀请证据的完整性检查。

#pragma once
#include <anof/infrastructure/persistence/sqlite/SqliteConnection.h>
#include <anof/infrastructure/system/internal/InviteKeys.h>

namespace anof::infrastructure::sqlite::detail {
/// 在引导或恢复事务中登记实例邀请密钥标识。
Result<void> bindInviteKey(SqliteConnection&, const InviteKeyId&);
/// 按页读取可见性和密文，结束读事务后再认证，取消信号仅在调用期间借用。
Result<void> verifyInvites(SqliteConnection&, const InviteProtection&, const std::atomic<bool>* cancelled = nullptr);
}  // namespace anof::infrastructure::sqlite::detail
