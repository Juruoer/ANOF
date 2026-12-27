// 允许维护测试替换单个文件仓储使用的系统调用。

#pragma once
#include <anof/application/ports/ContentStore.h>
#include <anof/infrastructure/storage/local/LocalMaintenanceFileStore.h>
#include <anof/infrastructure/system/internal/MaintenanceIo.h>
namespace anof::infrastructure::storage::detail {
/// 构造使用指定操作表的维护文件仓储，测试方须保持可选的密钥对象有效。
Result<std::unique_ptr<MaintenanceFileStore>> makeLocalMaintenanceFileStore(std::shared_ptr<system::maintenance::Io>,
                                                                            const ContentProtection* keys = nullptr);
}  // namespace anof::infrastructure::storage::detail
