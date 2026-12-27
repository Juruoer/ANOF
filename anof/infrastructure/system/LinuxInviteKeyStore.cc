#include <anof/infrastructure/crypto/internal/InviteProtection.h>
#include <anof/infrastructure/crypto/internal/SodiumSupport.h>
#include <anof/infrastructure/system/internal/BoundedFileRead.h>
#include <anof/infrastructure/system/internal/InitializationFiles.h>
#include <anof/infrastructure/system/internal/InviteKeys.h>
#include <anof/infrastructure/system/internal/MaintenanceFiles.h>
#include <fcntl.h>
#include <unistd.h>

namespace anof::infrastructure::system {
Result<std::unique_ptr<InviteProtection>> detail::loadInviteKey(int directory, InstanceId instance) {
    if (!crypto::detail::initializeSodium()) return ErrorCode::InternalError;
    auto file = openPrivateFile(directory, "invite.key", false);
    if (!file || !validatePrivateFile(file.value().get(), true)) return ErrorCode::IntegrityError;
    crypto::detail::InviteKey key;
    std::size_t offset = 0;
    while (offset < key.bytes.size()) {
        auto n = ::read(file.value().get(), key.bytes.data() + offset, key.bytes.size() - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return ErrorCode::IntegrityError;
        offset += static_cast<std::size_t>(n);
    }
    struct stat held {
    }, named{};
    if (::fstat(file.value().get(), &held) || held.st_size != 32 ||
        ::fstatat(directory, "invite.key", &named, AT_SYMLINK_NOFOLLOW) ||
        held.st_dev != named.st_dev || held.st_ino != named.st_ino || !validatePrivateFile(file.value().get(), true))
        return ErrorCode::IntegrityError;
    return crypto::detail::protect(instance, key);
}

Result<std::unique_ptr<InviteProtection>> detail::instanceProtection(const InstanceLease& lease, const ContentProtection* keys) {
    auto directory = instanceDirectory(lease);
    if (!directory || !validateInstanceLease(lease)) return ErrorCode::IntegrityError;
    auto file = openPrivateFile(directory.value(), "instance.json", false);
    if (!file) return file.error();
    auto text = readBoundedFile(file.value().get(), 4096, ErrorCode::IntegrityError);
    if (!text) return text.error();
    ContentBinding binding;
    auto id = parseFormat(text.value(), InitStage::Verify, keys ? &binding : nullptr);
    if (keys && !(keys->binding() == binding)) return ErrorCode::IntegrityError;
    if (!id) return ErrorCode::IntegrityError;
    return loadInviteKey(directory.value(), id.value());
}

namespace {
/// 独占写入随机密钥，发布后从正式路径重新加载确认。
Result<InviteKeyId> generate(int directory, InstanceId instance) {
    crypto::detail::InviteKey key;
    randombytes_buf(key.bytes.data(), key.bytes.size());
    constexpr auto temporary = "invite.key.pending";
    detail::OwnedFd file(::openat(directory, temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (file.get() < 0) return detail::filesystemError(errno);
    if (!detail::validatePrivateFile(file.get(), true)) return ErrorCode::IntegrityError;
    auto written = maintenance::writeAll(file.get(), key.bytes.data(), key.bytes.size());
    if (!written) return written.error();
    if (::fsync(file.get()) || ::renameat2(directory, temporary, directory, "invite.key", RENAME_NOREPLACE))
        return detail::filesystemError(errno);
    if (::fsync(directory)) return ErrorCode::CommitOutcomeUnknown;
    auto checked = detail::loadInviteKey(directory, instance);
    const auto id = crypto::detail::identify(instance, key);
    if (!checked || checked.value()->keyId().bytes != id.bytes) return ErrorCode::IntegrityError;
    return id;
}

/// 管理实例邀请密钥的创建和加载。新建时由租约授予一次创建资格，恢复时依赖已核验的清单。
/// 密钥文件保存在目标目录，数据库中的绑定由调用方另行提交。
class Store final : public InviteKeyStore {
public:
    /// 为新实例创建邀请密钥并返回绑定标识。写文件前即消费资格，失败后不能靠同一租约重新生成。
    InitResult<InviteKeyId> create(const InitializationLease& init) override {
        constexpr auto stage = InitStage::WritePending;
        auto directory = detail::instanceDirectory(init.lease());
        if (!directory || !detail::validateInstanceLease(init.lease()) || !detail::takeFreshKeySlot(init))
            return InitFailure{ InitError::InvalidInput, stage };
        auto result = generate(directory.value(), init.identity().instanceId);
        if (result) return result.value();
        if (result.error().code == ErrorCode::CommitOutcomeUnknown) return InitFailure{ InitError::PublicationOutcomeUnknown, stage };
        return detail::initializationError(result.error().code, stage);
    }

    Result<std::unique_ptr<InviteProtection>> load(const InstanceLease& lease, InstanceId id) override {
        auto directory = detail::instanceDirectory(lease);
        if (!directory || !detail::validateInstanceLease(lease)) return ErrorCode::IntegrityError;
        return detail::loadInviteKey(directory.value(), id);
    }

    /// 恢复使用全新邀请密钥，不能继承源实例的邀请凭据。
    MaintenanceResult<InviteKeyId> createForRestore(const MaintenanceContext& call,
                                                    const MaintenanceDestination& destination, InstanceId id) override {
        constexpr auto stage = MaintenanceStage::Verify;
        if (call.cancelled.load()) return maintenance::failure(call, stage, MaintenanceError::Cancelled);
        auto dest = maintenance::destination(destination);
        // 恢复目录和数据库来自同一份已核验清单才允许创建密钥，不能用路径存在代替验证。
        if (!dest || dest.value()->sealed || dest.value()->failed || dest.value()->restoreKey ||
            !dest.value()->restoreManifest || dest.value()->restoreManifest->instance != id)
            return maintenance::failure(call, stage, MaintenanceError::IntegrityError);
        auto result = generate(dest.value()->stage.get(), id);
        if (!result) {
            dest.value()->failed = true;
            if (result.error().code == ErrorCode::CommitOutcomeUnknown)
                return maintenance::failure(call, stage, MaintenanceError::PublicationOutcomeUnknown, MaintenanceOutcome::Unknown);
            return maintenance::failure(call, stage, MaintenanceError::IoError, MaintenanceOutcome::Unknown);
        }
        dest.value()->restoreKey = result.value();
        return result.value();
    }
};
}  // namespace

Result<std::unique_ptr<InviteKeyStore>> makeLinuxInviteKeyStore() {
    if (!crypto::detail::initializeSodium()) return ErrorCode::InternalError;
    return std::unique_ptr<InviteKeyStore>(new Store);
}
}  // namespace anof::infrastructure::system
