#pragma once
#include <anof/application/ports/ContentStore.h>

namespace anof::infrastructure::storage {
// 只提供实例卷容量和流式摘要，不能向下转换为原始文件仓储。
Result<std::unique_ptr<TransferUtilities>> openLocalTransferUtilities(const InstanceLease&, const ContentProtection&);
Result<std::unique_ptr<ContentFileFactory>> makeLocalContentFileFactory();
}
