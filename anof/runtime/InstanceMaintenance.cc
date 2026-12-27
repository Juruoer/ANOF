#include <anof/application/maintenance/internal/FsckSupport.h>
#include <anof/application/ports/DriveMetadataStore.h>
#include <anof/infrastructure/config/TomlInstanceConfiguration.h>
#include <anof/infrastructure/crypto/SodiumContentKeyStore.h>
#include <anof/infrastructure/crypto/SodiumMaintenanceDigest.h>
#include <anof/infrastructure/crypto/SodiumPasswordHasher.h>
#include <anof/infrastructure/crypto/SodiumTransferIdGenerator.h>
#include <anof/infrastructure/persistence/sqlite/SqliteContent.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceMaintenance.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataInspection.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataRepair.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataSnapshot.h>
#include <anof/infrastructure/persistence/sqlite/SqliteOfflineUserLimit.h>
#include <anof/infrastructure/storage/local/LocalMaintenanceFileStore.h>
#include <anof/infrastructure/system/LinuxOfflineInstanceAccess.h>
#include <anof/infrastructure/system/SystemClock.h>
#include <anof/infrastructure/system/internal/BoundedFileRead.h>
#include <anof/infrastructure/system/internal/InitializationFiles.h>
#include <anof/infrastructure/system/internal/InstanceFiles.h>
#include <anof/runtime/InstanceIdentity.h>
#include <anof/runtime/InstanceMaintenance.h>
#include <anof/runtime/InstancePasswordPolicy.h>
#include <anof/runtime/OfflineRecovery.h>

#include <algorithm>
#include <stdexcept>
namespace anof::runtime {
namespace {
template <class T>
T create(Result<T> r) {
    if (!r) throw std::runtime_error("maintenance composition failed");
    return std::move(r).value();
}
template <class T>
T require(const MaintenanceContext& c, Result<T> r) {
    if (!r) {
        auto code = r.error().code == ErrorCode::InvalidArgument        ? MaintenanceError::InvalidArgument
                    : r.error().code == ErrorCode::CommitOutcomeUnknown ? MaintenanceError::CommitOutcomeUnknown
                    : r.error().code == ErrorCode::Retryable            ? MaintenanceError::Busy
                                                                        : MaintenanceError::IntegrityError;
        auto e = maintenance::failure(c, code, MaintenanceStage::Recover);
        if (code == MaintenanceError::CommitOutcomeUnknown) e.outcome = MaintenanceOutcome::Unknown;
        throw e;
    }
    return std::move(r).value();
}
void require(const MaintenanceContext& c, Result<void> r) {
    if (!r) {
        auto e = maintenance::failure(c,
                                      r.error().code == ErrorCode::CommitOutcomeUnknown
                                          ? MaintenanceError::CommitOutcomeUnknown
                                          : MaintenanceError::IntegrityError,
                                      MaintenanceStage::Recover);
        if (e.code == MaintenanceError::CommitOutcomeUnknown) e.outcome = MaintenanceOutcome::Unknown;
        throw e;
    }
}
using Path = std::filesystem::path;
std::unique_ptr<ContentProtection> loadProtection(const MaintenanceContext& c, const ContentConfiguration& cfg,
                                                  std::vector<Path> excluded, std::optional<ContentBinding> expected) {
    maintenance::check(c, MaintenanceStage::Validate);
    excluded.erase(std::remove(excluded.begin(), excluded.end(), Path{}), excluded.end());
    auto keys = require(c, infrastructure::crypto::makeSodiumContentKeyStore());
    auto loaded = keys->load(cfg, excluded, expected);
    auto* result = std::get_if<std::unique_ptr<ContentProtection>>(&loaded);
    if (!result || !*result) throw maintenance::failure(c, MaintenanceError::IntegrityError, MaintenanceStage::Validate);
    return std::move(*result);
}
namespace files = infrastructure::system::detail;

/// 仅打开既有目录并尝试独占，区分锁冲突与不安全的路径。
std::unique_ptr<InstanceLease> lockExisting(const MaintenanceContext& c, const Path& root) {
    maintenance::check(c, MaintenanceStage::AcquireLocks);
    auto dirs = files::openInstanceDirectories(root);
    if (!dirs) throw maintenance::failure(c, MaintenanceError::UnsafePath, MaintenanceStage::AcquireLocks);
    auto lease = files::acquireInstanceLease(std::move(dirs).value(), false);
    if (!lease) throw maintenance::failure(c, lease.error().code == ErrorCode::Conflict ? MaintenanceError::Busy : MaintenanceError::UnsafePath, MaintenanceStage::AcquireLocks);
    return std::move(lease).value();
}
std::unique_ptr<ContentProtection> sourceKeys(const MaintenanceContext& c, const InstanceLease& lease,
                                              const Path& work, const Path& output) {
    // 检查只读取原件的格式标记。数据库绑定在捕获副本内核对，避免打开源库并改变 WAL。
    auto loader = require(c, infrastructure::config::makeTomlContentConfigurationLoader());
    auto cfg = require(c, loader->load(lease));
    auto dir = require(c, files::instanceDirectory(lease));
    auto marker = require(c, files::openPrivateFile(dir, "instance.json", false));
    auto text = require(c, files::readBoundedFile(marker.get(), 4096, ErrorCode::IntegrityError));
    ContentBinding binding;
    if (!files::parseFormat(text, InitStage::Verify, &binding))
        throw maintenance::failure(c, MaintenanceError::UnsupportedFormat, MaintenanceStage::Validate);
    return loadProtection(c, cfg.content, { lease.root(), work, output }, binding);
}
}  // namespace

/// 集中持有离线命令用到的适配器，实例租约按每次操作单独取得。
struct InstanceMaintenance::Impl {
    Impl(const MaintenanceContext& c, const Path& root, Path work = {}, Path output = {})
        : source{ lockExisting(c, root), [this, &c, work, output](const InstanceLease& lease) {
                     if (!(sourceKeys(c, lease, work, output)->binding() == keys->binding()))
                         throw maintenance::failure(c, MaintenanceError::StalePlan);
                 } },
          keys(sourceKeys(c, *source.lease, work, output)) {}
    explicit Impl(std::unique_ptr<ContentProtection> protection) : keys(std::move(protection)) {}
    void verifyBinding(const MaintenanceContext& c) {
        auto binding = require(c, infrastructure::sqlite::makeSqliteContentBindingReader());
        auto stored = binding->readBinding(*source.lease);
        auto* current = std::get_if<ContentBinding>(&stored);
        if (!current || !(*current == keys->binding())) throw maintenance::failure(c, MaintenanceError::IntegrityError);
    }
    MaintenanceSource source{};
    std::unique_ptr<ContentProtection> keys;
    std::unique_ptr<OfflineInstanceAccess> access = create(infrastructure::system::makeLinuxOfflineInstanceAccess(*keys));
    std::unique_ptr<MetadataInspection> inspection = create(infrastructure::sqlite::makeSqliteMetadataInspection(*keys));
    std::unique_ptr<MetadataRepair> repair = create(infrastructure::sqlite::makeSqliteMetadataRepair(*keys));
    std::unique_ptr<MetadataSnapshot> snapshot = create(infrastructure::sqlite::makeSqliteMetadataSnapshot(*keys, instancePasswordPolicy().verification));
    std::unique_ptr<MaintenanceFileStore> files = create(infrastructure::storage::makeLocalMaintenanceFileStore(*keys));
    std::unique_ptr<InstanceConfigurationLoader> config = create(infrastructure::config::makeTomlContentConfigurationLoader());
    std::unique_ptr<MaintenanceRecovery> recovery = makeOfflineMaintenanceRecovery(*keys);
    std::unique_ptr<MaintenanceIdGenerator> ids = create(infrastructure::crypto::makeSodiumMaintenanceIdGenerator());
    std::unique_ptr<Clock> clock = create(infrastructure::system::makeSystemClock());
    infrastructure::crypto::SodiumMaintenanceDigest digest;
    FsckService fsck{ *access, *inspection, *files, *repair, *recovery, digest, *ids, *clock, makeInspectionTools(*keys) };
    BackupService backup{ *access, *inspection, *snapshot, *files, *config, *ids, *clock, fsck };
};
MaintenanceResult<FsckResult> InstanceMaintenance::inspect(const MaintenanceContext& c, const FsckRequest& request,
                                                           const FindingSink& sink) {
    try {
        Impl op(c, request.root, request.workDirectory);
        return op.fsck.inspectHeld(c, *op.source.lease, request, sink);
    } catch (const MaintenanceFailure& e) {
        return e;
    }
}
MaintenanceResult<ApplyRepairResult> InstanceMaintenance::apply(const MaintenanceContext& c, const ApplyRepairRequest& request,
                                                                const MaintenancePlan& plan, const FindingSink& sink) {
    try {
        Impl op(c, request.root, request.workDirectory, request.originalBackup);
        return op.fsck.applyHeld(c, op.source, request, plan, sink);
    } catch (const MaintenanceFailure& e) {
        return e;
    }
}
MaintenanceResult<BackupResult> InstanceMaintenance::backup(const MaintenanceContext& c, const BackupRequest& request) {
    try {
        Impl op(c, request.root, request.workDirectory, request.output);
        return op.backup.backup(c, op.source, request);
    } catch (const MaintenanceFailure& e) {
        return e;
    }
}
MaintenanceResult<RestoreResult> InstanceMaintenance::restore(const MaintenanceContext& c, const RestoreRequest& request) {
    try {
        Impl op(loadProtection(c, request.configuration.content, { request.backup, request.root, request.workDirectory }, {}));
        return op.backup.restore(c, request);
    } catch (const MaintenanceFailure& e) {
        return e;
    }
}
MaintenanceResult<InstanceConfiguration> InstanceMaintenance::configuration(const MaintenanceContext& c, const std::filesystem::path& root) {
    try {
        Impl op(c, root);
        auto& lease = op.source.lease;
        op.verifyBinding(c);
        return require(c, op.config->load(*lease));
    } catch (MaintenanceFailure e) {
        return e;
    }
}
MaintenanceResult<UserLimitChange> InstanceMaintenance::userLimit(const MaintenanceContext& c,
                                                                  const std::filesystem::path& root,
                                                                  std::optional<UserLimit> requested) {
    try {
        maintenance::check(c);
        Impl op(c, root);
        auto& lease = op.source.lease;
        op.verifyBinding(c);
        auto limits = require(c, infrastructure::sqlite::makeSqliteOfflineUserLimit(
                                     *op.keys, { instancePasswordPolicy().verification, {} }));
        if (requested) return limits->set(c, *lease, *requested);
        return UserLimitChange{ maintenance::take(limits->read(c, *lease)), false };
    } catch (MaintenanceFailure e) {
        return e;
    }
}
MaintenanceResult<void> InstanceMaintenance::resetAdministrator(const MaintenanceContext& c, const std::filesystem::path& root, const PasswordInput& password) {
    bool committing = false;
    try {
        maintenance::check(c);
        Impl op(c, root);
        auto& lease = op.source.lease;
        op.verifyBinding(c);
        auto verifier = require(c, infrastructure::sqlite::makeSqliteInstanceMaintenance(*op.keys, { instancePasswordPolicy().verification, {} }));
        require(c, verifier->verify(*lease));
        auto resources = require(c, makeInstanceMetadataResources(*lease, *op.keys));
        auto* store = dynamic_cast<DriveMetadataStore*>(resources.metadata.get());
        if (!store) throw maintenance::failure(c, MaintenanceError::InternalError);
        std::optional<PasswordSnapshot> expected;
        std::optional<UserId> administrator;
        {
            auto read = require(c, store->beginDriveRead());
            if (require(c, read->maintenanceState().hasPendingRuns())) throw maintenance::failure(c, MaintenanceError::MaintenancePending);
            std::optional<UserListPosition> after;
            std::size_t count = 0;
            do {
                auto page = require(c, read->users().list(PageSize::from(200).value(), after));
                for (const auto& u : page.items) {
                    if (++count > 100000) throw maintenance::failure(c, MaintenanceError::CheckIncomplete);
                    if (u.role == UserRole::Administrator) {
                        if (administrator || !u.enabled) throw maintenance::failure(c, MaintenanceError::IntegrityError);
                        administrator = u.id;
                    }
                }
                after = page.next;
            } while (after);
            if (!administrator) throw maintenance::failure(c, MaintenanceError::IntegrityError);
            expected = require(c, read->users().findPasswordById(*administrator));
            if (!expected) throw maintenance::failure(c, MaintenanceError::IntegrityError);
        }
        auto hasher = require(c, infrastructure::crypto::makeSodiumPasswordHasher(instancePasswordPolicy()));
        // 昂贵的口令计算放在读快照与写事务之间，写入前重新确认管理员和口令版本。
        auto hash = require(c, hasher->hash(password));
        maintenance::check(c, MaintenanceStage::Recover);
        auto tx = require(c, store->beginWrite());
        auto now = op.clock->now();
        auto user = require(c, tx->users().find(*administrator));
        if (!user || user->role != UserRole::Administrator || !user->enabled) throw maintenance::failure(c, MaintenanceError::IntegrityError);
        require(c, tx->users().replacePassword(*administrator, { expected->passwordVersion, expected->authEpoch, expected->userRevision }, hash, now));
        require(c, tx->sessions().revokeAll(*administrator, now));
        require(c, tx->identityAudit().append({ RequestId::parse(c.operationId.toString()).value(), now, AdministratorPasswordReset{ *administrator } }));
        maintenance::check(c, MaintenanceStage::Recover);
        // 进入提交后若失去回执，就不能再把异常当成确定未生效。
        committing = true;
        require(c, tx->commit());
        return {};
    } catch (MaintenanceFailure e) {
        return e;
    } catch (...) {
        auto e = maintenance::failure(c, MaintenanceError::InternalError, MaintenanceStage::Recover);
        if (committing) e.outcome = MaintenanceOutcome::Unknown;
        return e;
    }
}
}  // namespace anof::runtime
