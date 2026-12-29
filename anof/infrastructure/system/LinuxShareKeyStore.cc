#include <anof/infrastructure/crypto/internal/ShareProtection.h>
#include <anof/infrastructure/crypto/internal/SodiumSupport.h>
#include <anof/infrastructure/system/internal/InitializationFiles.h>
#include <anof/infrastructure/system/internal/MaintenanceFiles.h>
#include <anof/infrastructure/system/internal/ShareKeys.h>
#include <fcntl.h>
#include <unistd.h>

namespace anof::infrastructure::system {
Result<std::unique_ptr<ShareProtection>> detail::loadShareKey(int directory, InstanceId instance) {
    if (!crypto::detail::initializeSodium()) return ErrorCode::InternalError;
    auto file = openPrivateFile(directory, "share.key", false);
    if (!file || !validatePrivateFile(file.value().get(), true)) return ErrorCode::IntegrityError;
    crypto::detail::ShareKey key;
    std::size_t offset = 0;
    while (offset < key.bytes.size()) {
        auto n = ::read(file.value().get(), key.bytes.data() + offset, key.bytes.size() - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return ErrorCode::IntegrityError;
        offset += static_cast<std::size_t>(n);
    }
    if (sodium_is_zero(key.bytes.data(), key.bytes.size())) return ErrorCode::IntegrityError;
    struct stat held {
    }, named{};
    if (::fstat(file.value().get(), &held) || held.st_size != 32 ||
        ::fstatat(directory, "share.key", &named, AT_SYMLINK_NOFOLLOW) ||
        held.st_dev != named.st_dev || held.st_ino != named.st_ino || !validatePrivateFile(file.value().get(), true))
        return ErrorCode::IntegrityError;
    return crypto::detail::protectShare(instance, key);
}

namespace {
/// 独占写入随机密钥，发布后从正式路径重新加载确认。
Result<ShareKeyId> generate(int directory, InstanceId instance) {
    crypto::detail::ShareKey key;
    randombytes_buf(key.bytes.data(), key.bytes.size());
    constexpr auto temporary = "share.key.pending";
    detail::OwnedFd file(::openat(directory, temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (file.get() < 0) return detail::filesystemError(errno);
    if (!detail::validatePrivateFile(file.get(), true)) return ErrorCode::IntegrityError;
    auto written = maintenance::writeAll(file.get(), key.bytes.data(), key.bytes.size());
    if (!written) return written.error();
    if (::fsync(file.get()) || ::renameat2(directory, temporary, directory, "share.key", RENAME_NOREPLACE))
        return detail::filesystemError(errno);
    if (::fsync(directory)) return ErrorCode::CommitOutcomeUnknown;
    auto checked = detail::loadShareKey(directory, instance);
    const auto id = crypto::detail::identifyShare(instance, key);
    if (!checked || checked.value()->keyId().bytes != id.bytes) return ErrorCode::IntegrityError;
    return id;
}

/// 管理实例分享密钥的创建和加载。新建时由租约授予一次创建资格，恢复时依赖已核验的清单。
/// 密钥文件保存在目标目录，数据库中的绑定由调用方另行提交。
class Store final : public ShareKeyStore {
public:
    /// 为新实例创建分享密钥并返回绑定标识。写文件前即消费资格，失败后不能靠同一租约重新生成。
    InitResult<ShareKeyId> create(const InitializationLease& init) override {
        constexpr auto stage = InitStage::WritePending;
        auto directory = detail::instanceDirectory(init.lease());
        if (!directory || !detail::validateInstanceLease(init.lease()) || !detail::takeFreshShareKeySlot(init))
            return InitFailure{ InitError::InvalidInput, stage };
        auto result = generate(directory.value(), init.identity().instanceId);
        if (result) return result.value();
        if (result.error().code == ErrorCode::CommitOutcomeUnknown) return InitFailure{ InitError::PublicationOutcomeUnknown, stage };
        return detail::initializationError(result.error().code, stage);
    }

    Result<std::unique_ptr<ShareProtection>> load(const InstanceLease& lease, InstanceId id) override {
        auto directory = detail::instanceDirectory(lease);
        if (!directory || !detail::validateInstanceLease(lease)) return ErrorCode::IntegrityError;
        return detail::loadShareKey(directory.value(), id);
    }

    /// 恢复使用全新分享密钥，不能继承源实例的分享凭据。
    MaintenanceResult<ShareKeyId> createForRestore(const MaintenanceContext& call,
                                                   const MaintenanceDestination& destination, InstanceId id) override {
        constexpr auto stage = MaintenanceStage::Verify;
        if (call.cancelled.load()) return maintenance::failure(call, stage, MaintenanceError::Cancelled);
        auto dest = maintenance::destination(destination);
        // 恢复目录和数据库来自同一份已核验清单才允许创建密钥，不能用路径存在代替验证。
        if (!dest || dest.value()->sealed || dest.value()->failed || dest.value()->restoreShareKey ||
            !dest.value()->restoreManifest || dest.value()->restoreManifest->instance != id)
            return maintenance::failure(call, stage, MaintenanceError::IntegrityError);
        auto result = generate(dest.value()->stage.get(), id);
        if (!result) {
            dest.value()->failed = true;
            if (result.error().code == ErrorCode::CommitOutcomeUnknown)
                return maintenance::failure(call, stage, MaintenanceError::PublicationOutcomeUnknown, MaintenanceOutcome::Unknown);
            return maintenance::failure(call, stage, MaintenanceError::IoError, MaintenanceOutcome::Unknown);
        }
        dest.value()->restoreShareKey = result.value();
        return result.value();
    }
};
}  // namespace

Result<std::unique_ptr<ShareKeyStore>> makeLinuxShareKeyStore() {
    if (!crypto::detail::initializeSodium()) return ErrorCode::InternalError;
    return std::unique_ptr<ShareKeyStore>(new Store);
}
}  // namespace anof::infrastructure::system
