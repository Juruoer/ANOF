#include <anof/application/maintenance/BrowseInitialization.h>
#include <anof/infrastructure/persistence/sqlite/SqliteIdentitySql.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInitializedState.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataReadSnapshot.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataStoreInternal.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataTransaction.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSchema.h>
#include <anof/infrastructure/persistence/sqlite/SqliteValue.h>

#include <new>

namespace anof::infrastructure::sqlite {
namespace {
/// 检查当前结构版本，拒绝对不匹配的库执行列表查询。
Result<void> requireBrowseSchema(SqliteConnection& c) {
    auto q = SqliteStatement::prepare(c, "SELECT version FROM schema_info WHERE singleton=1");
    if (!q) return q.error();
    auto row = q.value()->step();
    if (!row || !row.value()) return ErrorCode::IntegrityError;
    auto version = q.value()->integer(0);
    if (!version || version.value() != kSqliteSchemaVersion) return ErrorCode::IntegrityError;
    return {};
}
}  // namespace
Result<std::unique_ptr<MetadataTransaction>> detail::MetadataStoreImpl::beginWrite() {
    if (active_) return ErrorCode::InvalidArgument;
    try {
        auto transaction = std::make_unique<SqliteMetadataTransaction>(*connection_, active_, limits_);
        auto begun = transaction->begin();
        if (!begun) return begun.error();
        return std::unique_ptr<MetadataTransaction>(std::move(transaction));
    } catch (const std::bad_alloc&) {
        return ErrorCode::InternalError;
    }
}
Result<std::unique_ptr<MetadataReadSnapshot>> detail::MetadataStoreImpl::beginRead() {
    if (active_) return ErrorCode::InvalidArgument;
    try {
        return makeSqliteReadSnapshot(*connection_, active_, limits_);
    } catch (const std::bad_alloc&) {
        return ErrorCode::InternalError;
    }
}

Result<std::unique_ptr<BrowseTransaction>> detail::MetadataStoreImpl::beginBrowseWrite() {
    if (active_) return ErrorCode::InvalidArgument;
    auto schema = requireBrowseSchema(*connection_);
    if (!schema) return schema.error();
    try {
        auto tx = std::make_unique<SqliteMetadataTransaction>(*connection_, active_, limits_);
        auto begun = tx->begin();
        if (!begun) return begun.error();
        return std::unique_ptr<BrowseTransaction>(std::move(tx));
    } catch (const std::bad_alloc&) {
        return ErrorCode::InternalError;
    }
}
Result<std::unique_ptr<BrowseReadSnapshot>> detail::MetadataStoreImpl::beginBrowseRead() {
    if (active_) return ErrorCode::InvalidArgument;
    auto schema = requireBrowseSchema(*connection_);
    if (!schema) return schema.error();
    try {
        return makeSqliteBrowseReadSnapshot(*connection_, active_, limits_);
    } catch (const std::bad_alloc&) {
        return ErrorCode::InternalError;
    }
}

Result<std::unique_ptr<DriveTransaction>> detail::MetadataStoreImpl::beginDriveWrite() {
    if (active_) return ErrorCode::InvalidArgument;
    try {
        auto tx = std::make_unique<SqliteMetadataTransaction>(*connection_, active_, limits_);
        auto begun = tx->begin();
        if (!begun) return begun.error();
        return std::unique_ptr<DriveTransaction>(std::move(tx));
    } catch (const std::bad_alloc&) {
        return ErrorCode::InternalError;
    }
}
Result<std::unique_ptr<DriveReadSnapshot>> detail::MetadataStoreImpl::beginDriveRead() {
    if (active_) return ErrorCode::InvalidArgument;
    try {
        return makeSqliteDriveReadSnapshot(*connection_, active_, limits_);
    } catch (const std::bad_alloc&) {
        return ErrorCode::InternalError;
    }
}

Result<std::unique_ptr<TransferTransaction>> detail::MetadataStoreImpl::beginTransferWrite() {
    if (active_) return ErrorCode::InvalidArgument;
    try {
        auto tx = std::make_unique<SqliteMetadataTransaction>(*connection_, active_, limits_);
        auto begun = tx->begin();
        if (!begun) return begun.error();
        return std::unique_ptr<TransferTransaction>(std::move(tx));
    } catch (const std::bad_alloc&) {
        return ErrorCode::InternalError;
    }
}
Result<std::unique_ptr<TransferReadSnapshot>> detail::MetadataStoreImpl::beginTransferRead() {
    if (active_) return ErrorCode::InvalidArgument;
    try {
        return makeSqliteTransferReadSnapshot(*connection_, active_, limits_);
    } catch (const std::bad_alloc&) {
        return ErrorCode::InternalError;
    }
}

Result<std::unique_ptr<BrowseMetadataStore>> openSqliteBrowseMetadataStore(const std::filesystem::path& path, SqliteMetadataOptions options) {
    const auto limits = options.passwordHashLimits;
    if (!detail::validPasswordLimits(limits)) return ErrorCode::InvalidArgument;
    try {
        auto connection = SqliteConnection::open(path, options.connection, SqliteOpenMode::Inspect);
        if (!connection) return connection.error();
        auto schema = verifySqliteSchema(*connection.value());
        if (!schema) return schema.error();
        auto valid = detail::verifyInitialized(*connection.value(), limits);
        if (!valid) return valid.error().code == ErrorCode::NotFound ? Error{ ErrorCode::IntegrityError } : valid.error();
        if (!connection.value()->usable() || connection.value()->inTransaction()) return ErrorCode::InternalError;
        return std::unique_ptr<BrowseMetadataStore>(new detail::MetadataStoreImpl(std::move(connection).value(), limits));
    } catch (const std::bad_alloc&) {
        return ErrorCode::InternalError;
    }
}
Result<std::unique_ptr<DriveMetadataStore>> openSqliteDriveMetadataStore(const std::filesystem::path& path, SqliteMetadataOptions options) {
    const auto limits = options.passwordHashLimits;
    if (!detail::validPasswordLimits(limits)) return ErrorCode::InvalidArgument;
    try {
        auto connection = openSqliteDatabase(path, options.connection);
        if (!connection) return connection.error();
        auto valid = detail::verifyInitialized(*connection.value(), limits);
        if (!valid) return valid.error().code == ErrorCode::NotFound ? Error{ ErrorCode::IntegrityError } : valid.error();
        if (!connection.value()->usable() || connection.value()->inTransaction()) return ErrorCode::InternalError;
        return std::unique_ptr<DriveMetadataStore>(new detail::MetadataStoreImpl(std::move(connection).value(), limits));
    } catch (const std::bad_alloc&) {
        return ErrorCode::InternalError;
    }
}
Result<std::unique_ptr<TransferMetadataStore>> openSqliteTransferMetadataStore(const std::filesystem::path& path,
                                                                               SqliteMetadataOptions options) {
    auto store = openSqliteDriveMetadataStore(path, options);
    if (!store) return store.error();
    return std::unique_ptr<TransferMetadataStore>(std::move(store).value());
}
Result<std::unique_ptr<MetadataStore>> openSqliteMetadataStore(const std::filesystem::path& path, SqliteMetadataOptions options) {
    auto store = openSqliteTransferMetadataStore(path, options);
    if (!store) return store.error();
    return std::unique_ptr<MetadataStore>(std::move(store).value());
}
Result<std::unique_ptr<AccountDeletionTransaction>> detail::MetadataStoreImpl::beginDeletionWrite() {
    if (active_) return ErrorCode::InvalidArgument;
    try {
        auto tx = std::make_unique<SqliteMetadataTransaction>(*connection_, active_, limits_);
        auto begun = tx->begin();
        if (!begun) return begun.error();
        return std::unique_ptr<AccountDeletionTransaction>(std::move(tx));
    } catch (const std::bad_alloc&) {
        return ErrorCode::InternalError;
    }
}
Result<std::unique_ptr<AccountDeletionReadSnapshot>> detail::MetadataStoreImpl::beginDeletionRead() {
    auto snapshot = beginDeletionListingRead();
    if (!snapshot) return snapshot.error();
    return std::unique_ptr<AccountDeletionReadSnapshot>(std::move(snapshot).value());
}
Result<std::unique_ptr<DeletionListingSnapshot>> detail::MetadataStoreImpl::beginDeletionListingRead() {
    if (active_) return ErrorCode::InvalidArgument;
    try {
        return makeSqliteDeletionListingSnapshot(*connection_, active_, limits_);
    } catch (const std::bad_alloc&) {
        return ErrorCode::InternalError;
    }
}
Result<std::unique_ptr<AccountDeletionStore>> openSqliteAccountDeletionStore(const std::filesystem::path& path, SqliteMetadataOptions options) {
    auto store = openSqliteDeletionListingStore(path, options);
    if (!store) return store.error();
    return std::unique_ptr<AccountDeletionStore>(std::move(store).value());
}
Result<std::unique_ptr<DeletionListingStore>> openSqliteDeletionListingStore(const std::filesystem::path& path, SqliteMetadataOptions options) {
    if (!detail::validPasswordLimits(options.passwordHashLimits)) return ErrorCode::InvalidArgument;
    try {
        auto connection = SqliteConnection::open(path, options.connection, SqliteOpenMode::Inspect);
        if (!connection) return connection.error();
        auto schema = verifySqliteSchema(*connection.value(), DeletionInspection::ReopenTask);
        if (!schema) return schema.error();
        auto checked = detail::verifyInitialized(*connection.value(), options.passwordHashLimits, false, true);
        if (!checked) return checked.error();
        return std::unique_ptr<DeletionListingStore>(new detail::MetadataStoreImpl(std::move(connection).value(), options.passwordHashLimits));
    } catch (const std::bad_alloc&) {
        return ErrorCode::InternalError;
    }
}
}  // namespace anof::infrastructure::sqlite
