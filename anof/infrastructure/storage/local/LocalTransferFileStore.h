// 提供独立验证底层文件操作的裸目录入口。

#pragma once
#include <anof/application/ports/TransferFileStore.h>

#include <filesystem>
namespace anof::infrastructure::storage {
/// 打开测试用的原始传输文件仓储。仅接受不含实例标记、数据库和待完成文件的裸目录夹具。
FileResult<std::unique_ptr<TransferFileStore>> openLocalTransferFileStore(const std::filesystem::path& root);
}  // namespace anof::infrastructure::storage
