// 在已有连接上启动不同能力范围的只读快照。

#pragma once
#include <anof/application/ports/BrowseMetadataStore.h>
#include <anof/application/ports/DeletionListingStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>

#include <memory>

namespace anof::infrastructure::sqlite {
/// 从同一连接启动包含列表和历史证据的浏览快照。
Result<std::unique_ptr<BrowseReadSnapshot>> makeSqliteBrowseReadSnapshot(SqliteConnection&, bool&, PasswordHashLimits);
/// 启动可查询子树和回收站的目录快照。返回对象借用连接和占用标记。
Result<std::unique_ptr<DriveReadSnapshot>> makeSqliteDriveReadSnapshot(SqliteConnection&, bool&, PasswordHashLimits);
/// 启动传输快照，使上传、对象和账目处于同一视图。
Result<std::unique_ptr<TransferReadSnapshot>> makeSqliteTransferReadSnapshot(SqliteConnection&, bool&, PasswordHashLimits);
/// 启动通用元数据读快照。仓储须保持连接和占用标记有效直到快照销毁。
Result<std::unique_ptr<MetadataReadSnapshot>> makeSqliteReadSnapshot(
    SqliteConnection&, bool& storeActive, PasswordHashLimits);
/// 建立包含注销列表的完整快照，销毁时归还连接使用权。
Result<std::unique_ptr<DeletionListingSnapshot>> makeSqliteDeletionListingSnapshot(SqliteConnection&, bool&, PasswordHashLimits);
}  // namespace anof::infrastructure::sqlite
