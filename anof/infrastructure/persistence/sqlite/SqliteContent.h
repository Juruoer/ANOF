// 按实例内容绑定打开元数据仓储并为各磁盘线程建立只读索引。

#pragma once
#include <anof/application/ports/ContentStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataStore.h>

namespace anof::infrastructure::sqlite {
/// 为当前磁盘线程打开独占的只读内容索引。每次查询读取已提交状态，返回前结束快照。
Result<std::unique_ptr<ContentIndex>> openSqliteContentIndex(const InstanceLease&, const ContentProtection&, SqliteOptions = {});
/// 构造引导内容密钥加载所需的持锁绑定读取器。
Result<std::unique_ptr<ContentBindingReader>> makeSqliteContentBindingReader();
/// 核对实例、内容和邀请证据后交付独占的元数据连接，须在所属线程使用。
Result<std::unique_ptr<DeletionListingStore>> openSqliteContentStore(const InstanceLease&, const ContentProtection&, SqliteMetadataOptions);
}  // namespace anof::infrastructure::sqlite
