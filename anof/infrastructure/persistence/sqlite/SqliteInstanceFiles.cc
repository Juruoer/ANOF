#include <anof/infrastructure/config/internal/ConfigurationText.h>
#include <anof/infrastructure/crypto/SodiumContentKeyStore.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInitializedState.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceFiles.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataStoreInternal.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSchema.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSettingsRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteStatement.h>
#include <anof/infrastructure/persistence/sqlite/internal/ContentRows.h>
#include <anof/infrastructure/persistence/sqlite/internal/InviteEvidence.h>
#include <anof/infrastructure/persistence/sqlite/internal/MaintenanceSql.h>
#include <anof/infrastructure/persistence/sqlite/internal/ShareEvidence.h>
#include <anof/infrastructure/system/internal/BoundedFileRead.h>
#include <anof/infrastructure/system/internal/InitializationFiles.h>
#include <anof/infrastructure/system/internal/ShareKeys.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstring>

namespace anof::infrastructure::sqlite::detail {
namespace files = system::detail;
namespace {
/// 检查主库和旁文件的私有属性，拒绝链接与错误文件类型。
Result<void> privateStatus(const struct stat& status) {
    if (!S_ISREG(status.st_mode) || status.st_uid != ::geteuid() || status.st_nlink != 1 ||
        (status.st_mode & 07777) != 0600) return ErrorCode::IntegrityError;
    return {};
}

/// 检查已存在的日志及共享内存文件，不补建缺失项。
Result<void> sidecars(int directory) {
    // 只作 fstatat，SQLite 活跃期间不另行开关数据库或 SHM fd，避免干扰 POSIX 锁。
    struct stat status {};
    for (const char* name : { "metadata.sqlite3-wal", "metadata.sqlite3-shm" }) {
        if (::fstatat(directory, name, &status, AT_SYMLINK_NOFOLLOW) != 0) {
            if (errno == ENOENT) continue;
            return files::filesystemError(errno);
        }
        auto valid = privateStatus(status);
        if (!valid) return valid.error();
    }
    if (::fstatat(directory, "metadata.sqlite3-journal", &status, AT_SYMLINK_NOFOLLOW) == 0) return ErrorCode::IntegrityError;
    if (errno != ENOENT) return files::filesystemError(errno);
    return {};
}

/// 比对持有的主库文件与当前目录项身份。
Result<void> sameDatabase(int directory, int held) {
    struct stat a {
    }, b{};
    if (::fstat(held, &a) != 0 || ::fstatat(directory, "metadata.sqlite3", &b, AT_SYMLINK_NOFOLLOW) != 0) {
        return files::filesystemError(errno);
    }
    if (a.st_dev != b.st_dev || a.st_ino != b.st_ino) return ErrorCode::IntegrityError;
    return privateStatus(b);
}

/// 检查数据库文件头中的日志模式，避免打开时意外切换。
Result<void> walHeader(int fd) {
    std::array<unsigned char, 100> header{};
    std::size_t offset = 0;
    while (offset < header.size()) {
        auto count = ::pread(fd, header.data() + offset, header.size() - offset, static_cast<off_t>(offset));
        if (count < 0) {
            if (errno == EINTR) continue;
            return files::filesystemError(errno);
        }
        if (count == 0) return ErrorCode::IntegrityError;
        offset += static_cast<std::size_t>(count);
    }
    if (std::memcmp(header.data(), "SQLite format 3\0", 16) != 0 || header[18] != 2 || header[19] != 2) {
        return ErrorCode::IntegrityError;
    }
    return {};
}

/// 在租约目录内限量读取用于实例核对的文件。
InitResult<std::string> read(int directory, const char* name, std::size_t limit) {
    auto fd = files::openPrivateFile(directory, name, false);
    if (!fd) return maintenanceFailure(fd.error().code, InitStage::Verify);
    auto text = files::readBoundedFile(fd.value().get(), limit, ErrorCode::IntegrityError);
    if (!text) return maintenanceFailure(text.error().code, InitStage::Verify);
    return std::move(text).value();
}
/// 同步初始化阶段需要持久化的文件或目录，错误保留原阶段。
InitResult<void> sync(int fd, InitStage stage) {
    int result;
    do {
        result = ::fsync(fd);
    } while (result != 0 && errno == EINTR);
    if (result != 0) return InitFailure{ InitError::PublicationOutcomeUnknown, stage };
    return {};
}
}  // namespace
InitFailure maintenanceFailure(ErrorCode code, InitStage stage) {
    switch (code) {
    case ErrorCode::InvalidArgument:
        return { InitError::InvalidInput, stage };
    case ErrorCode::NotFound:
        return { InitError::IncompleteInitialization, stage };
    case ErrorCode::Conflict:
        return { InitError::AlreadyExists, stage };
    case ErrorCode::Retryable:
        return { InitError::Busy, stage };
    case ErrorCode::StorageFull:
        return { InitError::StorageFull, stage };
    case ErrorCode::CommitOutcomeUnknown:
        return { InitError::CommitOutcomeUnknown, stage };
    case ErrorCode::IntegrityError:
        return { InitError::IntegrityError, stage };
    default:
        return { InitError::IoError, stage };
    }
}
Error maintenanceError(InitError code) {
    switch (code) {
    case InitError::InvalidInput:
        return { ErrorCode::InvalidArgument };
    case InitError::NotFound:
    case InitError::IncompleteInitialization:
        return { ErrorCode::NotFound };
    case InitError::Busy:
        return { ErrorCode::Retryable };
    case InitError::StorageFull:
        return { ErrorCode::StorageFull };
    case InitError::UnsupportedFormat:
    case InitError::IntegrityError:
        return { ErrorCode::IntegrityError };
    default:
        return { ErrorCode::InternalError };
    }
}
InitResult<void> verifyInitializationFiles(const InstanceLease& lease, const InitializationIdentity& identity, bool creating) {
    auto safe = files::validateInstanceLease(lease);
    if (!safe) return maintenanceFailure(safe.error().code, InitStage::Verify);
    const int directory = files::instanceDirectory(lease).value();
    auto content = files::openContentDirectories(directory);
    if (!content) return maintenanceFailure(content.error().code, InitStage::Verify);
    auto pending = read(directory, "initialization.pending", 4096);
    if (!pending) return pending.error();
    auto parsed = files::parsePending(pending.value(), InitStage::Verify);
    if (!parsed) return parsed.error();
    if (!(parsed.value().content == identity.content) || parsed.value().instanceId != identity.instanceId ||
        parsed.value().operationId != identity.operationId)
        return InitFailure{ InitError::IntegrityError, InitStage::Verify };
    auto config = read(directory, "config.toml", 65536);
    if (!config) return config.error();
    auto valid = config::detail::parseConfiguration(config.value(), true, true);
    if (!valid) return maintenanceFailure(valid.error().code, InitStage::Verify);
    {
        auto keys = crypto::makeSodiumContentKeyStore();
        if (!keys || std::holds_alternative<ContentError>(keys.value()->load(valid.value().content, { lease.root() }, identity.content)))
            return InitFailure{ InitError::IntegrityError, InitStage::Verify };
    }
    struct stat marker {};
    if (::fstatat(directory, "instance.json", &marker, AT_SYMLINK_NOFOLLOW) == 0) {
        if (creating) return InitFailure{ InitError::AlreadyExists, InitStage::Verify };
        auto text = read(directory, "instance.json", 4096);
        if (!text) return text.error();
        ContentBinding binding;
        auto format = files::parseFormat(text.value(), InitStage::Verify, &binding);
        if (!format) return format.error();
        if (format.value() != identity.instanceId || !(binding == identity.content))
            return InitFailure{ InitError::IntegrityError, InitStage::Verify };
    } else if (errno != ENOENT)
        return files::initializationErrno(errno, InitStage::Verify);
    return {};
}
InitResult<std::unique_ptr<InstanceDatabase>> openInstanceDatabase(const InstanceLease& lease, SqliteOptions options, bool create) {
    const auto stage = create ? InitStage::CreateDatabase : InitStage::Verify;
    auto safe = files::validateInstanceLease(lease);
    if (!safe) return maintenanceFailure(safe.error().code, stage);
    const int directory = files::instanceDirectory(lease).value();
    auto result = std::make_unique<InstanceDatabase>();
    if (create) {
        struct stat found {};
        for (const char* name : { "metadata.sqlite3", "metadata.sqlite3-wal", "metadata.sqlite3-shm", "metadata.sqlite3-journal" }) {
            if (::fstatat(directory, name, &found, AT_SYMLINK_NOFOLLOW) == 0) return InitFailure{ InitError::AlreadyExists, stage };
            if (errno != ENOENT) return files::initializationErrno(errno, stage);
        }
        result->file = files::OwnedFd(::openat(directory, "metadata.sqlite3", O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600));
        if (result->file.get() < 0) return files::initializationErrno(errno, stage);
        safe = files::validatePrivateFile(result->file.get(), true);
        if (!safe) return maintenanceFailure(safe.error().code, stage);
    } else {
        auto file = files::openPrivateFile(directory, "metadata.sqlite3", true);
        if (!file) return maintenanceFailure(file.error().code, stage);
        result->file = std::move(file).value();
        if (auto checked = walHeader(result->file.get()); !checked) return maintenanceFailure(checked.error().code, stage);
    }
    if (auto checked = sidecars(directory); !checked) return maintenanceFailure(checked.error().code, stage);
    auto connection = SqliteConnection::open(lease.root() / ".anof/metadata.sqlite3", options,
                                             create ? SqliteOpenMode::Existing : SqliteOpenMode::Inspect);
    if (!connection) return maintenanceFailure(connection.error().code, stage);
    result->connection = std::move(connection).value();
    if (auto checked = sameDatabase(directory, result->file.get()); !checked) return maintenanceFailure(checked.error().code, stage);
    if (auto checked = sidecars(directory); !checked) return maintenanceFailure(checked.error().code, stage);
    if (create) {
        if (auto made = createSqliteSchema(*result->connection); !made) return maintenanceFailure(made.error().code, stage);
    } else {
        auto table = SqliteStatement::prepare(
            *result->connection, "SELECT count(*) FROM sqlite_schema WHERE name='schema_info' AND type='table'");
        if (!table) return maintenanceFailure(table.error().code, stage);
        auto present = table.value()->step();
        if (!present) return maintenanceFailure(present.error().code, stage);
        if (!present.value()) return InitFailure{ InitError::IntegrityError, stage };
        auto count = table.value()->integer(0);
        if (!count || count.value() != 1) return InitFailure{ InitError::IntegrityError, stage };
        table.value().reset();
        auto version = SqliteStatement::prepare(*result->connection, "SELECT version FROM schema_info WHERE singleton=1");
        if (!version) return InitFailure{ InitError::IntegrityError, stage };
        auto row = version.value()->step();
        if (!row) return maintenanceFailure(row.error().code, stage);
        if (!row.value()) return InitFailure{ InitError::IntegrityError, stage };
        auto number = version.value()->integer(0);
        if (!number) return InitFailure{ InitError::IntegrityError, stage };
        if (number.value() != kSqliteSchemaVersion) return InitFailure{ InitError::UnsupportedFormat, stage };
        version.value().reset();
        if (auto checked = verifySqliteSchema(*result->connection); !checked) return maintenanceFailure(checked.error().code, stage);
    }
    return result;
}
InitResult<void> InstanceDatabase::close(const InstanceLease& lease, bool synchronize, InitStage stage) {
    connection.reset();
    const int directory = files::instanceDirectory(lease).value();
    if (auto checked = files::validateInstanceLease(lease); !checked) return maintenanceFailure(checked.error().code, stage);
    if (auto checked = sidecars(directory); !checked) return maintenanceFailure(checked.error().code, stage);
    if (auto checked = sameDatabase(directory, file.get()); !checked) return maintenanceFailure(checked.error().code, stage);
    if (synchronize) {
        if (auto synced = sync(file.get(), stage); !synced) return synced.error();
        for (const char* name : { "metadata.sqlite3-wal", "metadata.sqlite3-shm" }) {
            auto sidecar = files::openPrivateFile(directory, name, true);
            if (!sidecar) {
                if (sidecar.error().code == ErrorCode::NotFound) continue;
                return maintenanceFailure(sidecar.error().code, stage);
            }
            if (auto synced = sync(sidecar.value().get(), stage); !synced) return synced.error();
        }
        if (auto synced = sync(directory, stage); !synced) return synced.error();
        if (auto synced = sync(files::instanceRootDirectory(lease).value(), stage); !synced) return synced.error();
    }
    return {};
}
}  // namespace anof::infrastructure::sqlite::detail

namespace anof::infrastructure::sqlite {
namespace {
// 运行期可能已有其他元数据连接。只用 fstatat 复验主库，避免关闭额外的 fd 释放进程锁。
/// 用已核验的持锁实例定位数据库，限制打开模式。
Result<std::unique_ptr<SqliteConnection>> openBoundDatabase(const InstanceLease& lease, SqliteOptions options, SqliteOpenMode mode) {
    auto directory = system::detail::instanceDirectory(lease);
    if (!directory || !system::detail::validateInstanceLease(lease)) return ErrorCode::IntegrityError;
    int dir = directory.value();
    struct stat before {
    }, after{};
    if (::fstatat(dir, "metadata.sqlite3", &before, AT_SYMLINK_NOFOLLOW) || !detail::privateStatus(before) || !detail::sidecars(dir))
        return ErrorCode::IntegrityError;
    auto connection = SqliteConnection::open(lease.root() / ".anof/metadata.sqlite3", options, mode);
    if (!connection) return connection.error();
    if (::fstatat(dir, "metadata.sqlite3", &after, AT_SYMLINK_NOFOLLOW) || !detail::privateStatus(after) ||
        !detail::sidecars(dir) || before.st_dev != after.st_dev || before.st_ino != after.st_ino ||
        !system::detail::validateInstanceLease(lease))
        return ErrorCode::IntegrityError;
    return connection;
}
/// 把实例身份和内容绑定一起传递给数据库核对步骤。
struct InstanceMarker {
    InstanceId id;
    ContentBinding binding;
};
/// 从持锁目录读取实例标记并核对完整配置。
ContentResult<InstanceMarker> readMarker(const InstanceLease& lease) {
    if (!system::detail::validateInstanceLease(lease)) return ContentError::Integrity;
    const auto dir = system::detail::instanceDirectory(lease).value();
    struct stat pending {};
    if (!::fstatat(dir, "initialization.pending", &pending, AT_SYMLINK_NOFOLLOW) || errno != ENOENT)
        return ContentError::Integrity;
    auto marker = detail::read(dir, "instance.json", 4096);
    auto text = detail::read(dir, "config.toml", 65536);
    if (!marker || !text) return ContentError::Integrity;
    ContentBinding binding;
    auto id = system::detail::parseFormat(marker.value(), InitStage::Verify, &binding);
    if (!id) return ContentError::UnsupportedFormat;
    // 已发布实例允许省略可选配置。仍要求显式声明内容保护模式并核对实例绑定。
    auto cfg = config::detail::parseConfiguration(text.value(), false, true);
    if (!cfg || cfg.value().content.format != binding.format) return ContentError::BindingMismatch;
    return InstanceMarker{ id.value(), binding };
}
/// 核对数据库版本、实例身份和内容保护绑定。
ContentResult<ContentBinding> verifyBinding(SqliteConnection& db, const InstanceMarker& marker) {
    bool active = false;
    SqliteTransactionContext ctx(db, active);
    if (!ctx.beginRead()) return ContentError::Transient;
    auto version = detail::query(ctx, "SELECT version,(SELECT user_version FROM pragma_user_version) FROM schema_info WHERE singleton=1");
    if (!version) return ContentError::Integrity;
    auto row = version.value()->step();
    if (!row || !row.value()) return ContentError::Integrity;
    for (int i : { 0, 1 }) {
        auto number = version.value()->integer(i);
        if (!number || number.value() != kSqliteSchemaVersion) return ContentError::UnsupportedFormat;
    }
    auto stored = detail::ContentRows(ctx).contentBinding();
    auto settings = SqliteSettingsRepository(ctx).get();
    if (!stored || !settings || !settings.value() || settings.value()->instanceId != marker.id ||
        !(marker.binding == stored.value())) return ContentError::BindingMismatch;
    return marker.binding;
}
/// 在加载外部密钥之前只读取实例和数据库声明的绑定。
class BindingReader final : public ContentBindingReader {
public:
    /// 要求标记与数据库一致，返回值不包含密钥原文。
    ContentResult<ContentBinding> readBinding(const InstanceLease& lease) override {
        auto marker = readMarker(lease);
        if (auto* error = std::get_if<ContentError>(&marker)) return *error;
        auto db = openBoundDatabase(lease, {}, SqliteOpenMode::OnlineRead);
        if (!db) return ContentError::Integrity;
        return verifyBinding(*db.value(), std::get<InstanceMarker>(marker));
    }
};
}  // namespace
bool detail::matchesContent(const InstanceLease& lease, const ContentProtection& keys) {
    auto stored = BindingReader{}.readBinding(lease);
    return std::holds_alternative<ContentBinding>(stored) && std::get<ContentBinding>(stored) == keys.binding();
}
Result<std::unique_ptr<ContentBindingReader>> makeSqliteContentBindingReader() {
    return std::unique_ptr<ContentBindingReader>(new BindingReader);
}
Result<std::unique_ptr<SqliteConnection>> detail::openContentConnection(
    const InstanceLease& lease, const ContentProtection& keys, SqliteOptions options, SqliteOpenMode mode) {
    auto marker = readMarker(lease);
    auto* identity = std::get_if<InstanceMarker>(&marker);
    if (!identity || !(identity->binding == keys.binding())) return ErrorCode::IntegrityError;
    auto db = openBoundDatabase(lease, options, mode);
    if (!db) return db.error();
    auto verified = verifySqliteSchema(*db.value());
    if (!verified) return verified.error();
    auto binding = verifyBinding(*db.value(), *identity);
    if (auto* error = std::get_if<ContentError>(&binding))
        return *error == ContentError::Transient ? ErrorCode::Retryable : ErrorCode::IntegrityError;
    return std::move(db).value();
}
Result<std::unique_ptr<SqliteConnection>> detail::openVerifiedContentConnection(
    const InstanceLease& lease, const ContentProtection& keys, const SqliteMaintenanceOptions& options) {
    if (!detail::validPasswordLimits(options.passwordHashLimits)) return ErrorCode::InvalidArgument;
    auto db = detail::openContentConnection(lease, keys, options.connection, SqliteOpenMode::Inspect);
    if (!db) return db.error();
    auto valid = detail::verifyInitialized(*db.value(), options.passwordHashLimits);
    if (!valid || !(valid.value().identity.content == keys.binding())) return ErrorCode::IntegrityError;
    {
        bool active = false;
        SqliteTransactionContext ctx(*db.value(), active);
        if (!ctx.beginRead() || !maintenance::verifyRecordedAccounting(ctx)) return ErrorCode::IntegrityError;
    }
    // 账目快照在打开密钥文件前已经结束。即使没有邀请行也必须核对实例自己的密钥标识。
    auto invite = system::detail::loadInviteKey(system::detail::instanceDirectory(lease).value(), valid.value().identity.instanceId);
    if (!invite || !detail::verifyShareFile(*db.value(), lease, invite.value()->instance(), options.passwordHashLimits) || !detail::verifyInvites(*db.value(), *invite.value())) return ErrorCode::IntegrityError;
    return std::move(db).value();
}
Result<std::unique_ptr<DeletionListingStore>> openSqliteContentStore(const InstanceLease& lease,
                                                                     const ContentProtection& keys,
                                                                     SqliteMetadataOptions options) {
    auto db = detail::openVerifiedContentConnection(lease, keys, { options.passwordHashLimits, options.connection });
    if (!db) return db.error();
    return std::unique_ptr<DeletionListingStore>(new detail::MetadataStoreImpl(std::move(db).value(), options.passwordHashLimits));
}
}  // namespace anof::infrastructure::sqlite
