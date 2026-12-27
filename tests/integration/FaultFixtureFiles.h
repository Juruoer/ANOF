// 为故障测试构造受控的文件适配器。

#pragma once
#include <anof/infrastructure/storage/local/internal/FileOperations.h>

namespace anof::testing {
/// 只用于直接布置或检查故障现场（如短写、未登记的孤儿和已删除的对象）。
inline auto faultFixtureFiles(const std::filesystem::path& root) {
    namespace disk = infrastructure::storage::detail;
    return disk::openLocalTransferFileStore(root, std::make_shared<disk::FileOperations>());
}
}  // namespace anof::testing
