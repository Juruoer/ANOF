// 供离线检查、修复与备份恢复按内容绑定操作本地文件。

#pragma once
#include <anof/application/ports/ContentStore.h>
#include <anof/application/ports/MaintenanceFileStore.h>
namespace anof::infrastructure::storage {
/// 从未封口的检查点和版本摘要生成修复后置条件。
Result<Sha256> contentTailPostcondition(const TruncateUnconfirmedTail&);
/// 创建用于离线检查、备份和恢复的本地文件仓储。调用方保持内容保护对象存活至仓储销毁。
/// 只读 FSCK 可额外借用捕获副本上的 ContentReader，调用方维持其寿命。
Result<std::unique_ptr<MaintenanceFileStore>> makeLocalMaintenanceFileStore(const ContentProtection&, ContentReader* capture = nullptr);
/// 构造不带内容证据的文件适配器，不能用于需要密钥的内容检查。
Result<std::unique_ptr<MaintenanceFileStore>> makeLocalMaintenanceFileStore();
}  // namespace anof::infrastructure::storage
