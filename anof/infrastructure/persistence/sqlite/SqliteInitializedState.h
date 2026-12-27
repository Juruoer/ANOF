// 定义新建、运行及规范化副本各自的初始化校验要求。

#pragma once
#include <anof/application/maintenance/Initialization.h>
#include <anof/infrastructure/persistence/sqlite/SqliteConnection.h>
namespace anof::infrastructure::sqlite::detail {
/// 正常实例需要邀请密钥绑定，规范化备份应已清除该绑定。
enum class InviteBinding { Instance,
                           NormalizedBackup };
/// 在独立读事务中验证引导证据，初次检查还要求初始计量准确。
Result<InitReceipt> verifyInitialized(SqliteConnection&, PasswordHashLimits, bool initial = false, bool reopenDeletion = false,
                                      InviteBinding binding = InviteBinding::Instance);
/// 检查读取存量口令编码时允许的资源上限。
inline bool validPasswordLimits(PasswordHashLimits limits) {
    return limits.maxMemoryKiB >= 8 && limits.maxMemoryKiB <= 262144 && limits.maxIterations >= 1 &&
           limits.maxIterations <= 10 && limits.maxParallelism == 1;
}
}  // namespace anof::infrastructure::sqlite::detail
