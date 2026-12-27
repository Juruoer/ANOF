// 提供按业务范围打开已有数据库的元数据工厂。

#pragma once
#include <anof/application/ports/BrowseMetadataStore.h>
#include <anof/application/ports/DeletionListingStore.h>
#include <anof/application/ports/TransferMetadataStore.h>
#include <anof/domain/identity/Secrets.h>
#include <anof/infrastructure/persistence/sqlite/SqliteOptions.h>

#include <filesystem>

namespace anof::infrastructure::sqlite {

/// 元数据连接配置及存量口令编码可接受的计算成本上限。
struct SqliteMetadataOptions {
    PasswordHashLimits passwordHashLimits{};
    SqliteOptions connection;
};

/// 打开已有且已引导的数据库，不创建或升级 schema。返回值仅公开业务端口。
/// store 必须比事务活得久；store 和事务仅在所属元数据线程上使用。
Result<std::unique_ptr<MetadataStore>> openSqliteMetadataStore(
    const std::filesystem::path& path, SqliteMetadataOptions options);

/// 为列表、历史和回收站路径查询打开已引导的浏览仓储。只接受当前结构，不创建实例文件。
Result<std::unique_ptr<BrowseMetadataStore>> openSqliteBrowseMetadataStore(const std::filesystem::path&, SqliteMetadataOptions);

/// 打开可操作目录树和回收站的元数据仓储，沿用基础仓储的结构及引导状态校验。
Result<std::unique_ptr<DriveMetadataStore>> openSqliteDriveMetadataStore(const std::filesystem::path&, SqliteMetadataOptions);
/// 为上传和下载打开独占连接，借出事务期间不能重新开始另一事务。
Result<std::unique_ptr<TransferMetadataStore>> openSqliteTransferMetadataStore(
    const std::filesystem::path& path, SqliteMetadataOptions options);

/// 打开能够复核已受阻任务的注销仓储，仍须检查持久状态。
Result<std::unique_ptr<AccountDeletionStore>> openSqliteAccountDeletionStore(const std::filesystem::path&, SqliteMetadataOptions options = {});

/// 打开带管理列表的注销仓储，只有明确受阻的账目例外允许重开。
Result<std::unique_ptr<DeletionListingStore>> openSqliteDeletionListingStore(const std::filesystem::path&, SqliteMetadataOptions options = {});

}  // namespace anof::infrastructure::sqlite
