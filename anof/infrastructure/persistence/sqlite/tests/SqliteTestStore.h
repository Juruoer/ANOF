// 允许专项测试在不完整的引导现场打开真实事务实现。

#pragma once

#include <anof/infrastructure/persistence/sqlite/SqliteMetadataStoreInternal.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSchema.h>

namespace anof::infrastructure::sqlite::testing {
/// 为局部契约测试打开元数据仓储，允许夹具缺少设置、完整根节点或额度记录，跳过生产引导校验。
inline Result<std::unique_ptr<MetadataStore>> openTestMetadataStore(const std::filesystem::path& path, SqliteOptions options = {}) {
    // reset 已创建当前 schema；故障测试可以在打开前注入损坏或触发器。
    auto connection = SqliteConnection::open(path, options, SqliteOpenMode::Inspect);
    if (!connection) return connection.error();
    return std::unique_ptr<MetadataStore>(new detail::MetadataStoreImpl(std::move(connection).value(), { 8192, 1, 1 }));
}
}  // namespace anof::infrastructure::sqlite::testing
