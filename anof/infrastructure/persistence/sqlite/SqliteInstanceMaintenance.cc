#include <anof/infrastructure/persistence/sqlite/SqliteContent.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInitializedState.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceFiles.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceMaintenance.h>
#include <anof/infrastructure/persistence/sqlite/internal/InviteEvidence.h>
#include <anof/infrastructure/persistence/sqlite/internal/ShareEvidence.h>
#include <anof/infrastructure/system/internal/BoundedFileRead.h>
#include <anof/infrastructure/system/internal/InitializationFiles.h>
#include <anof/infrastructure/system/internal/ShareKeys.h>
#include <fcntl.h>
#include <sys/stat.h>

#include <cerrno>
#include <new>

namespace anof::infrastructure::sqlite {
namespace files = system::detail;
InitResult<std::unique_ptr<detail::InstanceDatabase>> detail::openVerifiedInstance(
    const InstanceLease& lease, const SqliteMaintenanceOptions& options) {
    constexpr auto stage = InitStage::Verify;
    if (auto safe = files::validateInstanceLease(lease); !safe) return detail::maintenanceFailure(safe.error().code, stage);
    const int directory = files::instanceDirectory(lease).value();
    struct stat pending {};
    // 任何类型的 pending 都阻止普通启动；不解释、更不删除半成品。
    if (::fstatat(directory, "initialization.pending", &pending, AT_SYMLINK_NOFOLLOW) == 0) return InitFailure{ InitError::IntegrityError, stage };
    if (errno != ENOENT) return files::initializationErrno(errno, stage);
    auto file = files::openPrivateFile(directory, "instance.json", false);
    if (!file) return detail::maintenanceFailure(file.error().code, stage);
    auto text = files::readBoundedFile(file.value().get(), 4096, ErrorCode::IntegrityError);
    if (!text) return detail::maintenanceFailure(text.error().code, stage);
    auto format = files::parseFormat(text.value(), InitStage::Verify);
    if (!format) return format.error();
    auto content = files::openContentDirectories(directory);
    if (!content) return detail::maintenanceFailure(content.error().code, stage);
    auto database = detail::openInstanceDatabase(lease, options.connection, false);
    if (!database) return database.error();
    auto checked = detail::verifyInitialized(*database.value()->connection, options.passwordHashLimits);
    if (!checked)
        return detail::maintenanceFailure(
            checked.error().code == ErrorCode::NotFound ? ErrorCode::IntegrityError : checked.error().code, stage);
    if (!(checked.value().identity.content == ContentBinding{}) || checked.value().identity.instanceId != format.value())
        return InitFailure{ InitError::IntegrityError, stage };
    auto protection = files::instanceProtection(lease);
    if (!protection || !detail::verifyShareFile(*database.value()->connection, lease, protection.value()->instance(), options.passwordHashLimits) || !detail::verifyInvites(*database.value()->connection, *protection.value()))
        return InitFailure{ InitError::IntegrityError, stage };
    return std::move(database).value();
}
namespace {
/// 在持锁实例上检查启动所需的格式、元数据和密钥绑定。
/// 每次验证单独打开并释放连接，调用方须保持传入的保护对象有效。
class SqliteInstanceMaintenance final : public InstanceMaintenance {
public:
    explicit SqliteInstanceMaintenance(SqliteMaintenanceOptions options, const ContentProtection* keys = nullptr)
        : options_(options), keys_(keys) {}
    /// 在原租约内核对已有实例，返回前释放验证连接。
    Result<void> verify(const InstanceLease& lease) override {
        try {
            if (keys_) {
                auto db = openSqliteContentStore(lease, *keys_, { options_.passwordHashLimits, options_.connection });
                if (!db) return db.error();
                return {};
            }
            auto database = detail::openVerifiedInstance(lease, options_);
            if (!database) return detail::maintenanceError(database.error().code);
            if (auto closed = database.value()->close(lease, false, InitStage::Verify); !closed)
                return detail::maintenanceError(closed.error().code);
            return {};
        } catch (const std::bad_alloc&) {
            return ErrorCode::InternalError;
        } catch (const std::filesystem::filesystem_error&) {
            return ErrorCode::InternalError;
        }
    }

private:
    SqliteMaintenanceOptions options_;
    const ContentProtection* keys_;
};
}  // namespace
Result<std::unique_ptr<InstanceMaintenance>> makeSqliteInstanceMaintenance(const ContentProtection& keys,
                                                                           const SqliteMaintenanceOptions& options) {
    if (!detail::validPasswordLimits(options.passwordHashLimits) || options.connection.busyTimeoutMs < 0 ||
        options.connection.busyTimeoutMs > 5000)
        return ErrorCode::InvalidArgument;
    return std::unique_ptr<InstanceMaintenance>(new SqliteInstanceMaintenance(options, &keys));
}
Result<std::unique_ptr<InstanceMaintenance>> makeSqliteInstanceMaintenance(const SqliteMaintenanceOptions& options) {
    if (!detail::validPasswordLimits(options.passwordHashLimits) || options.connection.busyTimeoutMs < 0 ||
        options.connection.busyTimeoutMs > 5000)
        return ErrorCode::InvalidArgument;
    try {
        return std::unique_ptr<InstanceMaintenance>(new SqliteInstanceMaintenance(options));
    } catch (const std::bad_alloc&) {
        return ErrorCode::InternalError;
    }
}
}  // namespace anof::infrastructure::sqlite
