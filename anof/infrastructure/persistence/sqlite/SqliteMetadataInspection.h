// 构造面向离线捕获副本的元数据检查器。

#pragma once
#include <anof/application/ports/ContentStore.h>
#include <anof/application/ports/MetadataInspection.h>
#include <anof/domain/drive/TreePolicy.h>
namespace anof::infrastructure::sqlite {
/// 为捕获副本构造检查器，保护对象必须覆盖检查器和读取器寿命。
Result<std::unique_ptr<MetadataInspection>> makeSqliteMetadataInspection(const ContentProtection&);
/// 构造未绑定保护对象的检查器，可单独限制修复摘要的查询预算。
Result<std::unique_ptr<MetadataInspection>> makeSqliteMetadataInspection(std::optional<QueryBudget> repairDigestBudget = std::nullopt);
}  // namespace anof::infrastructure::sqlite
