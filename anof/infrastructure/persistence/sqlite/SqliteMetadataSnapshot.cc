#include <anof/infrastructure/persistence/sqlite/SqliteInitializedState.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceFiles.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataSnapshot.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSchema.h>
#include <anof/infrastructure/persistence/sqlite/SqliteValue.h>
#include <anof/infrastructure/persistence/sqlite/internal/ContentRows.h>
#include <anof/infrastructure/persistence/sqlite/internal/InviteEvidence.h>
#include <anof/infrastructure/persistence/sqlite/internal/MaintenanceSql.h>
#include <anof/infrastructure/persistence/sqlite/internal/ShareEvidence.h>
#include <anof/infrastructure/system/SystemClock.h>
#include <anof/infrastructure/system/internal/MaintenanceFiles.h>
#include <anof/infrastructure/system/internal/ManifestFormat.h>
#include <anof/infrastructure/system/internal/ShareKeys.h>
#include <fcntl.h>
#include <sodium.h>
#include <sqlite3.h>
#include <unistd.h>
namespace anof::infrastructure::sqlite {
namespace {
using namespace maintenance;
/// 重新打开暂存目录内已导出的私有数据库，不允许操作已封存的目标。
Result<std::unique_ptr<SqliteConnection>> copyDatabase(const MaintenanceDestination& d) {
    auto destination = system::maintenance::destination(d);
    if (!destination || destination.value()->failed || destination.value()->sealed) return ErrorCode::IntegrityError;
    auto root = system::detail::openInstanceRoot(d.staging());
    if (!root) return root.error();
    auto file = system::detail::openPrivateFile(root.value().rootFd.get(), "metadata.sqlite3", true);
    if (!file) return file.error();
    file.value() = system::detail::OwnedFd{};
    return SqliteConnection::open(d.staging() / "metadata.sqlite3", {}, SqliteOpenMode::MaintenanceCopy);
}
/// 导出持锁实例的数据库副本，并在暂存目录内规范化、验证或准备恢复。
/// 规范化只修改副本。恢复须先验证备份，再按清单建立新的邀请和分享密钥绑定。
/// 适配器保存口令校验预算，调用方保持内容保护对象存活。
class Snapshot final : public MetadataSnapshot, public ShareInspection {
    const ContentProtection* keys_;
    PasswordHashLimits limits_;

public:
    explicit Snapshot(PasswordHashLimits limits, const ContentProtection* keys = nullptr) : keys_(keys), limits_(limits) {}

private:
    MaintenanceResult<void> inspectShares(const MaintenanceContext& c, const InstanceLease& lease, const ShareProtection& expected) override {
        if (!keys_ || !detail::matchesContent(lease, *keys_)) return failure(c, ErrorCode::IntegrityError);
        if (c.cancelled.load()) return system::maintenance::failure(c, MaintenanceStage::Inspect, MaintenanceError::Cancelled);
        auto store = system::makeLinuxShareKeyStore();
        if (!store) return failure(c, store.error().code);
        auto key = store.value()->load(lease, expected.instance());
        if (!key || key.value()->keyId().bytes != expected.keyId().bytes) return failure(c, ErrorCode::IntegrityError);
        auto db = detail::openInstanceDatabase(lease, {}, false);
        if (!db || !detail::verifyShares(*db.value()->connection, *key.value(), limits_, &c.cancelled))
            return system::maintenance::failure(c, MaintenanceStage::Inspect, c.cancelled.load() ? MaintenanceError::Cancelled : MaintenanceError::IntegrityError);
        return {};
    }
    MaintenanceResult<void> verifyShareBackup(const MaintenanceContext& c, const MaintenanceDestination& d) override {
        if (c.cancelled.load()) return system::maintenance::failure(c, MaintenanceStage::Verify, MaintenanceError::Cancelled);
        auto verified = verifyBackup(c, d);
        if (!verified) return verified.error();
        return {};
    }
    /// 在独立目标上导出源数据库，失败不能把部分结果视作备份。
    MaintenanceResult<void> exportConsistent(const MaintenanceContext& c, const InstanceLease& lease, const MaintenanceDestination& d) override {
        auto destination = system::maintenance::destination(d);
        if (!destination || destination.value()->sealed || destination.value()->failed)
            return failure(c, ErrorCode::IntegrityError, MaintenanceStage::Export);
        if (!keys_ || !detail::matchesContent(lease, *keys_)) return failure(c, ErrorCode::IntegrityError);
        auto source = detail::openInstanceDatabase(lease, {}, false);
        if (!source) return failure(c, ErrorCode::IntegrityError, MaintenanceStage::Export);
        auto protection = system::detail::instanceProtection(lease, keys_);
        if (!protection || !detail::verifyShareFile(*source.value()->connection, lease, protection.value()->instance(), limits_, &c.cancelled) || !detail::verifyInvites(*source.value()->connection, *protection.value(), &c.cancelled))
            return system::maintenance::failure(
                c, MaintenanceStage::Export,
                c.cancelled.load() ? MaintenanceError::Cancelled : MaintenanceError::IntegrityError);
        auto root = system::detail::openInstanceRoot(d.staging());
        if (!root) return failure(c, root.error().code, MaintenanceStage::Export);
        system::detail::OwnedFd file(::openat(root.value().rootFd.get(), "metadata.sqlite3",
                                              O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600));
        if (file.get() < 0) return failure(c, system::detail::filesystemError(errno), MaintenanceStage::Export);
        file = system::detail::OwnedFd{};
        auto dest = SqliteConnection::open(d.staging() / "metadata.sqlite3", {}, SqliteOpenMode::MaintenanceCopy);
        if (!dest) return failure(c, dest.error().code, MaintenanceStage::Export);
        auto* backup = sqlite3_backup_init(dest.value()->handle(), "main", source.value()->connection->handle(), "main");
        if (!backup) return failure(c, ErrorCode::InternalError, MaintenanceStage::Export);
        int code = SQLITE_OK;
        do {
            if (c.cancelled.load()) {
                sqlite3_backup_finish(backup);
                return MaintenanceFailure{ MaintenanceError::Cancelled,
                                           MaintenanceStage::Export,
                                           c.operationId,
                                           MaintenanceOutcome::NotStarted,
                                           MaintenanceReportStatus::Incomplete,
                                           {},
                                           {} };
            }
            code = sqlite3_backup_step(backup, 128);
        } while (code == SQLITE_OK);
        auto finished = sqlite3_backup_finish(backup);
        if (code != SQLITE_DONE || finished != SQLITE_OK) return failure(c, ErrorCode::InternalError, MaintenanceStage::Export);
        return {};
    }
    /// 仅清除副本中的临时责任和凭据，按保留对象重算账目。
    MaintenanceResult<BackupExclusions> normalizeBackup(const MaintenanceContext& c, const MaintenanceDestination& d) override {
        if (!keys_) return system::maintenance::failure(c, MaintenanceStage::Normalize, MaintenanceError::UnsupportedFormat);
        auto db = copyDatabase(d);
        if (!db) return failure(c, db.error().code, MaintenanceStage::Normalize);
        auto schema = verifySqliteSchema(*db.value());
        if (!schema) return failure(c, schema.error().code, MaintenanceStage::Normalize);
        if (!db.value()->execute("PRAGMA secure_delete=ON")) return failure(c, ErrorCode::InternalError, MaintenanceStage::Normalize);
        bool active = false;
        SqliteTransactionContext ctx(*db.value(), active);
        auto begun = ctx.begin();
        if (!begun) return failure(c, begun.error().code, MaintenanceStage::Normalize);
        auto q = detail::query(
            ctx,
            "SELECT (SELECT count(*) FROM quarantine_entries),(SELECT coalesce(sum(charged_bytes),0) FROM quarantine_entries),(SELECT count(*) FROM blobs b WHERE NOT EXISTS(SELECT 1 FROM nodes n WHERE n.blob_id=b.id)),(SELECT coalesce(sum(charged_bytes),0) FROM blobs b WHERE NOT EXISTS(SELECT 1 FROM nodes n WHERE n.blob_id=b.id)),(SELECT count(*) FROM uploads),EXISTS(SELECT 1 FROM blobs WHERE state=2),EXISTS(SELECT 1 FROM maintenance_runs WHERE completed=0),EXISTS(SELECT 1 FROM blobs b JOIN nodes n ON n.blob_id=b.id WHERE b.state<>0)");
        if (!q) return failure(c, q.error().code, MaintenanceStage::Normalize);
        auto row = q.value()->step();
        if (!row || !row.value()) return failure(c, ErrorCode::IntegrityError, MaintenanceStage::Normalize);
        auto& s = *q.value();
        if (s.integer(5).value() || s.integer(7).value()) return failure(c, ErrorCode::IntegrityError, MaintenanceStage::Normalize);
        if (s.integer(6).value())
            return MaintenanceFailure{ MaintenanceError::MaintenancePending,
                                       MaintenanceStage::Normalize,
                                       c.operationId,
                                       MaintenanceOutcome::NotStarted,
                                       MaintenanceReportStatus::Incomplete,
                                       {},
                                       {} };
        BackupExclusions out{ readQuantity<NodeCount>(s, 0).value(), readQuantity<ByteCount>(s, 1).value(),
                              readQuantity<NodeCount>(s, 2).value(), readQuantity<ByteCount>(s, 3).value(),
                              readQuantity<NodeCount>(s, 4).value() };
        q.value().reset();
        auto trigger = detail::query(ctx, "SELECT sql FROM sqlite_schema WHERE type='trigger' AND name='blobs_no_referenced_delete'");
        if (!trigger) return failure(c, trigger.error().code);
        auto present = trigger.value()->step();
        if (!present || !present.value()) return failure(c, ErrorCode::IntegrityError);
        auto sql = trigger.value()->text(0);
        if (!sql) return failure(c, sql.error().code);
        trigger.value().reset();
        // 先根据上传和节点判断内容归属，清除归属行后才移除相应临时记录。
        {
            auto binding = detail::ContentRows(ctx).contentBinding();
            if (!binding || !(binding.value() == keys_->binding()) || !detail::verifyContentRows(ctx) ||
                !db.value()->execute(
                    "DELETE FROM contents WHERE upload_id IS NOT NULL OR NOT EXISTS(SELECT 1 FROM nodes WHERE blob_id=contents.blob_id)"))
                return failure(c, ErrorCode::IntegrityError, MaintenanceStage::Normalize);
        }
        // 只在副本上移除原键，先删除上传，避免把仍有清理责任的键单独遗忘。
        auto deleted = db.value()->execute(
            "DELETE FROM sessions;DELETE FROM uploads;"
            "DELETE FROM upload_deletions;UPDATE shares SET origin=1;DELETE FROM share_credentials;DELETE FROM share_key;"
            "DELETE FROM invites;DELETE FROM invite_key;DELETE FROM quarantine_entries;DELETE FROM maintenance_actions;DELETE FROM maintenance_runs;"
            "DROP TRIGGER blobs_no_referenced_delete;DELETE FROM blobs WHERE NOT EXISTS(SELECT 1 FROM nodes WHERE blob_id=blobs.id)");
        if (!deleted) return failure(c, deleted.error().code, MaintenanceStage::Normalize);
        // 只在已通过结构核对的副本事务内恢复原触发器，恢复失败不能提交临时放宽的删除约束。
        auto restore = db.value()->execute(sql.value());
        if (!restore) return failure(c, restore.error().code, MaintenanceStage::Normalize);
        auto ledger = accountingDigest(ctx, true);
        if (!ledger) return failure(c, ledger.error().code, MaintenanceStage::Normalize);
        auto committed = ctx.commit();
        if (!committed) return failure(c, committed.error().code, MaintenanceStage::Normalize);
        // 重建副本，排除删除前已存在的空闲页和页内残留。
        auto rebuilt = db.value()->execute("VACUUM");
        if (!rebuilt) return failure(c, rebuilt.error().code, MaintenanceStage::Normalize);
        return out;
    }
    /// 按备份约束验证规范化结果，不允许依赖原实例旁文件。
    MaintenanceResult<BackupFileDigest> verifyBackup(const MaintenanceContext& c, const MaintenanceDestination& d) override {
        if (!keys_) return system::maintenance::failure(c, MaintenanceStage::Verify, MaintenanceError::UnsupportedFormat);
        auto db = copyDatabase(d);
        if (!db) return failure(c, db.error().code, MaintenanceStage::Verify);
        if (!verifySqliteSchema(*db.value()) ||
            !detail::verifyInitialized(*db.value(), limits_, false, false, detail::InviteBinding::NormalizedBackup))
            return failure(c, ErrorCode::IntegrityError, MaintenanceStage::Verify);
        {
            bool active = false;
            SqliteTransactionContext transaction(*db.value(), active);
            auto begun = transaction.beginRead();
            if (!begun) return failure(c, begun.error().code, MaintenanceStage::Verify);
            {
                auto binding = detail::ContentRows(transaction).contentBinding();
                if (!binding || !(binding.value() == keys_->binding())) return failure(c, ErrorCode::IntegrityError);
            }
            if (!accountingDigest(transaction, false) || !verifyRecordedAccounting(transaction))
                return failure(c, ErrorCode::IntegrityError, MaintenanceStage::Verify);
            // 读事务由上下文析构结束；写事务 commit 不适用于只读快照。
        }
        auto check = SqliteStatement::prepare(
            *db.value(),
            "SELECT NOT EXISTS(SELECT 1 FROM share_credentials) AND NOT EXISTS(SELECT 1 FROM share_key) AND NOT EXISTS(SELECT 1 FROM upload_deletions) AND "
            "NOT EXISTS(SELECT 1 FROM sessions) AND NOT EXISTS(SELECT 1 FROM uploads) AND NOT EXISTS(SELECT 1 FROM invites) AND NOT EXISTS(SELECT 1 FROM invite_key) "
            "AND NOT EXISTS(SELECT 1 FROM quarantine_entries) AND NOT EXISTS(SELECT 1 FROM maintenance_runs) AND NOT EXISTS(SELECT 1 FROM blobs b WHERE state<>0 OR NOT EXISTS(SELECT 1 FROM nodes n WHERE n.blob_id=b.id))");
        if (!check) return failure(c, check.error().code);
        auto row = check.value()->step();
        if (!row || !row.value() || check.value()->integer(0).value() != 1) return failure(c, ErrorCode::IntegrityError);
        check.value().reset();
        auto journal = db.value()->execute("PRAGMA wal_checkpoint(TRUNCATE);PRAGMA journal_mode=DELETE");
        if (!journal) return failure(c, journal.error().code);
        db.value().reset();
        auto root = system::detail::openInstanceRoot(d.staging());
        if (!root) return failure(c, root.error().code);
        for (const auto* suffix : { "invite.key", "invite.key.pending", "share.key", "share.key.pending", "metadata.sqlite3-wal", "metadata.sqlite3-shm",
                                    "metadata.sqlite3-journal" }) {
            struct stat st {};
            if (::fstatat(root.value().rootFd.get(), suffix, &st, AT_SYMLINK_NOFOLLOW) == 0 || errno != ENOENT)
                return failure(c, ErrorCode::IntegrityError);
        }
        auto file = system::detail::openPrivateFile(root.value().rootFd.get(), "metadata.sqlite3", true);
        if (!file) return failure(c, file.error().code);
        if (::fsync(file.value().get())) return failure(c, ErrorCode::InternalError);
        crypto_hash_sha256_state hash;
        crypto_hash_sha256_init(&hash);
        std::array<unsigned char, kMaintenanceBlockBytes> bytes{};
        ByteCount length;
        for (;;) {
            if (c.cancelled.load())
                return MaintenanceFailure{ MaintenanceError::Cancelled,
                                           MaintenanceStage::Verify,
                                           c.operationId,
                                           MaintenanceOutcome::NotStarted,
                                           MaintenanceReportStatus::Incomplete,
                                           {},
                                           {} };
            auto n = ::read(file.value().get(), bytes.data(), bytes.size());
            if (n < 0) {
                if (errno == EINTR) continue;
                return failure(c, ErrorCode::InternalError);
            }
            if (!n) break;
            auto sum = length.add(n);
            if (!sum) return failure(c, sum.error().code);
            length = sum.value();
            crypto_hash_sha256_update(&hash, bytes.data(), static_cast<unsigned long long>(n));
        }
        std::array<std::uint8_t, 32> digest{};
        crypto_hash_sha256_final(&hash, digest.data());
        return BackupFileDigest{ length, Sha256(digest) };
    }
    /// 核对已验证清单后建立新的邀请密钥绑定，内容密钥绑定保持不变。
    MaintenanceResult<void> prepareRestore(const MaintenanceContext& c, const MaintenanceDestination& d, InstanceId id) override {
        auto verified = verifyBackup(c, d);
        if (!verified) return verified.error();
        auto db = copyDatabase(d);
        if (!db) return failure(c, db.error().code);
        auto q = SqliteStatement::prepare(*db.value(), "SELECT instance_id FROM instance_settings WHERE singleton=1");
        if (!q) return failure(c, q.error().code);
        auto row = q.value()->step();
        if (!row || !row.value() || q.value()->text(0).value() != id.toString()) return failure(c, ErrorCode::IntegrityError);
        q.value().reset();
        auto destination = system::maintenance::destination(d);
        if (!destination) return failure(c, destination.error().code);
        if (!destination.value()->restoreManifest || !system::maintenance::checkManifest(*destination.value()->restoreManifest) ||
            !(destination.value()->restoreManifest->content == keys_->binding()) ||
            destination.value()->restoreManifest->database.sha256 != verified.value().sha256 ||
            destination.value()->restoreManifest->database.size != verified.value().size) return failure(c, ErrorCode::IntegrityError);
        auto keys = system::makeLinuxInviteKeyStore();
        if (!keys) return failure(c, keys.error().code);
        // 文件创建早于数据库绑定提交。中断后保留暂存现场，数据库回滚不会删除已经发布的密钥文件。
        auto created = keys.value()->createForRestore(c, d, id);
        if (!created) return created.error();
        // 密钥已持久化。后续失败必须保留 staging，禁止以同一目标重试发布。
        auto failed = [&](ErrorCode code) {
            destination.value()->failed = true;
            auto result = failure(c, code, MaintenanceStage::Verify);
            result.outcome = MaintenanceOutcome::Unknown;
            if (c.cancelled.load() && code != ErrorCode::CommitOutcomeUnknown) result.code = MaintenanceError::Cancelled;
            return result;
        };
        ShareKeyId share{};
        UtcTime restored{};
        {
            auto store = system::makeLinuxShareKeyStore();
            auto clock = system::makeSystemClock();
            if (!store || !clock) return failed(ErrorCode::InternalError);
            auto fresh = store.value()->createForRestore(c, d, id);
            if (!fresh) {
                destination.value()->failed = true;
                auto err = fresh.error();
                err.outcome = MaintenanceOutcome::Unknown;
                return err;
            }
            share = fresh.value();
            restored = clock.value()->now();
        }
        auto wal = db.value()->execute("PRAGMA journal_mode=WAL");
        if (!wal) return failed(wal.error().code);
        bool active = false;
        SqliteTransactionContext transaction(*db.value(), active);
        auto begun = transaction.begin();
        if (!begun) return failed(begun.error().code);
        auto bound = detail::bindInviteKey(*db.value(), created.value());
        if (!bound) return failed(bound.error().code);
        {
            auto inserted = detail::bindShareKey(*db.value(), share);
            if (!inserted) return failed(inserted.error().code);
            auto changed = detail::restoreShares(transaction, destination.value()->restoreManifest->createdAt, restored, c.cancelled);
            if (!changed) return failed(changed.error().code);
        }
        if (c.cancelled.load()) return failed(ErrorCode::InvalidArgument);
        auto committed = transaction.commit();
        if (!committed) return failed(committed.error().code);
        auto key = system::detail::loadInviteKey(destination.value()->stage.get(), id);
        if (!key || !detail::verifyInvites(*db.value(), *key.value(), &c.cancelled)) return failed(ErrorCode::IntegrityError);
        {
            auto checked = system::detail::loadShareKey(destination.value()->stage.get(), id);
            if (!checked || !detail::verifyShares(*db.value(), *checked.value(), limits_, &c.cancelled)) return failed(ErrorCode::IntegrityError);
        }
        auto checkpoint = sqlite3_wal_checkpoint_v2(db.value()->handle(), "main", SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr);
        if (checkpoint != SQLITE_OK) return failed(ErrorCode::InternalError);
        db.value().reset();
        destination.value()->restoreLimits = limits_;
        destination.value()->restorePrepared = id;
        return {};
    }
};
}  // namespace
Result<std::unique_ptr<MetadataSnapshot>> makeSqliteMetadataSnapshot(const ContentProtection& keys, PasswordHashLimits limits) {
    if (!detail::validPasswordLimits(limits)) return ErrorCode::InvalidArgument;
    return std::unique_ptr<MetadataSnapshot>(new Snapshot(limits, &keys));
}
Result<std::unique_ptr<MetadataSnapshot>> makeSqliteMetadataSnapshot(PasswordHashLimits limits) {
    if (!detail::validPasswordLimits(limits)) return ErrorCode::InvalidArgument;
    return std::unique_ptr<MetadataSnapshot>(new Snapshot(limits));
}
}  // namespace anof::infrastructure::sqlite
