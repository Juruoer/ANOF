#pragma once
#include <anof/application/ports/AccountDeletionStore.h>

#include <anof/application/ports/BrowseMetadataStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteTransactionContext.h>

#include <memory>

namespace anof::infrastructure::sqlite {
Result<std::unique_ptr<BrowseReadSnapshot>> makeSqliteBrowseReadSnapshot(SqliteConnection&, bool&, PasswordHashLimits);
Result<std::unique_ptr<DriveReadSnapshot>> makeSqliteDriveReadSnapshot(SqliteConnection&, bool&, PasswordHashLimits);
Result<std::unique_ptr<TransferReadSnapshot>> makeSqliteTransferReadSnapshot(SqliteConnection&, bool&, PasswordHashLimits);
// 内部构造入口，返回对象借用 store 连接和活动标记。
Result<std::unique_ptr<MetadataReadSnapshot>> makeSqliteReadSnapshot(
    SqliteConnection&, bool& storeActive, PasswordHashLimits);
Result<std::unique_ptr<AccountDeletionReadSnapshot>> makeSqliteDeletionReadSnapshot(SqliteConnection&, bool&, PasswordHashLimits);
}  // namespace anof::infrastructure::sqlite
