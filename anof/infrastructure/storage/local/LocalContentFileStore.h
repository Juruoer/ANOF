// 提供受实例绑定约束的内容仓储、卷容量与流式摘要入口。

#pragma once
#include <anof/application/ports/ContentStore.h>

namespace anof::infrastructure::storage {
/// 打开实例卷容量查询和流式摘要工具。租约和保护对象须覆盖工具及其摘要状态的使用期。
/// 只提供实例卷容量和流式摘要，不能向下转换为原始文件仓储。
Result<std::unique_ptr<TransferUtilities>> openLocalTransferUtilities(const InstanceLease&, const ContentProtection&);
/// 创建内容文件工厂，打开的仓储及其句柄借用租约和保护对象。
Result<std::unique_ptr<ContentFileFactory>> makeLocalContentFileFactory();
}  // namespace anof::infrastructure::storage
