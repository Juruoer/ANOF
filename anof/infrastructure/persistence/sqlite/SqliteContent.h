#pragma once
#include <anof/application/ports/ContentStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataStore.h>

namespace anof::infrastructure::sqlite {
// 每个磁盘线程独占一个索引。逐次读取 WAL 中的已提交状态，返回前结束快照。
Result<std::unique_ptr<ContentIndex>> openSqliteContentIndex(const InstanceLease&, const ContentProtection&, SqliteOptions = {});
Result<std::unique_ptr<ContentBindingReader>> makeSqliteContentBindingReader();
Result<std::unique_ptr<DeletionListingStore>> openSqliteContentStore(const InstanceLease&, const ContentProtection&, SqliteMetadataOptions);
}  // namespace anof::infrastructure::sqlite
