// 用真实任务验证分批注销、账目受阻、备份恢复和共享内容存续。

#include <anof/application/ports/HistoryDeletion.h>
#include <anof/infrastructure/persistence/sqlite/internal/UserLimit.h>

#include "PlainContentFixture.h"
#include "PlainProtection.h"
#include "PlainUploadFixture.h"
#define BOOST_TEST_MODULE SqliteAccountDeletion
#include <anof/application/ports/TransferPolicyRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteIdentitySql.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataSnapshot.h>
#include <anof/infrastructure/persistence/sqlite/internal/MaintenanceSql.h>
#include <anof/infrastructure/persistence/sqlite/tests/DeletionFixture.h>
#include <anof/infrastructure/persistence/sqlite/tests/SqliteFaultVfs.h>
#include <anof/infrastructure/storage/local/LocalMaintenanceFileStore.h>
#include <anof/infrastructure/system/LinuxOfflineInstanceAccess.h>
#include <anof/infrastructure/system/internal/MaintenanceFiles.h>
#include <sqlite3.h>

using namespace anof;
using namespace anof::infrastructure::sqlite;
using namespace anof::infrastructure::sqlite::testing;
namespace {
template <class T>
T take(Result<T> r) {
    BOOST_REQUIRE(r);
    return std::move(r).value();
}
std::string id(unsigned n) {
    char suffix[13];
    snprintf(suffix, sizeof(suffix), "%012x", n);
    return std::string("abcdef01-1234-4234-8234-") + suffix;
}
std::unique_ptr<AccountDeletionStore> connect(const DeletionFixture& f) {
    return take(openSqliteAccountDeletionStore(f.database(), { bootstrapBudget, {} }));
}
AcceptAccountDeletion request(const DeletionFixture& f) {
    return { f.accounts.member.id, {}, f.accounts.administrator, bootstrapId<RequestId>(11), f.accounts.now };
}
std::int64_t scalar(SqliteConnection& c, std::string_view text) {
    auto q = take(SqliteStatement::prepare(c, text));
    BOOST_REQUIRE(take(q->step()));
    return take(q->integer(0));
}
void sql(SqliteConnection& c, std::string_view text) { BOOST_REQUIRE(c.execute(text)); }
/// 同时核对注销任务结构与实际资源账目。
void evidence(SqliteConnection& c) {
    BOOST_REQUIRE(verifySqliteSchema(c));
    bool active = false;
    SqliteTransactionContext ctx(c, active);
    BOOST_REQUIRE(ctx.beginRead());
    BOOST_REQUIRE(maintenance::verifyRecordedAccounting(ctx));
}
/// 在一笔事务内完成传输结束、单批清理和最终注销，适用于小型私有树。
AccountDeletionTask finish(AccountDeletionTransaction& tx, AccountDeletionTask t, UtcTime now) {
    t = take(tx.deletions().finishTransfers({ t.status.userId, t.revision }, now));
    t = take(tx.deletions().purgePrivateBatch({ t.status.userId, t.revision }, now));
    return take(tx.deletions().finalize({ t.status.userId, t.revision }, now));
}
}  // namespace
// 超过单批的私有树分次清理，公共节点引用的对象仍须保留。
BOOST_AUTO_TEST_CASE(private_tree_crosses_batch_limit_and_public_shared_blob_survives) {
    DeletionFixture f;
    auto db = take(openSqliteDatabase(f.database()));
    const auto user = f.accounts.member.id.toString(), space = f.accounts.privateSpace.toString(),
               root = bootstrapId<NodeId>(10).toString(), pub = bootstrapId<SpaceId>(3).toString(),
               pubroot = bootstrapId<NodeId>(5).toString();
    sql(*db, "BEGIN IMMEDIATE");
    for (unsigned n = 1; n <= 1001; ++n)
        sql(*db,
            "INSERT INTO nodes(id,space_id,parent_id,name,kind,created_by,blob_id,revision,trashed,created_at,updated_at) VALUES('" +
                id(n) + "','" + space + "','" + root + "','n" + std::to_string(n) + "',0,'" + user + "',NULL,1,0,200,200)");
    sql(*db,
        plainBlobs(
            "INSERT INTO blobs(content_id,content_format,id,size,sha256,state,created_at,updated_at,revision,charged_bytes) VALUES('" +
            id(2000) + "',0,'" + id(2000) + "',7,zeroblob(32),0,200,200,1,7)"));
    unsigned n = 2001;
    for (const auto& pair : { std::pair{ space, root }, std::pair{ pub, pubroot } }) {
        sql(*db,
            "INSERT INTO nodes(id,space_id,parent_id,name,kind,created_by,blob_id,revision,trashed,created_at,updated_at) VALUES('" +
                id(n++) + "','" + pair.first + "','" + pair.second + "','shared',1,'" + user + "','" + id(2000) +
                "',1,0,200,200)");
    }
    sql(*db, "UPDATE space_quotas SET used_nodes=1003,used_bytes=7 WHERE space_id='" + space +
                 "';UPDATE space_quotas SET used_nodes=2,used_bytes=7 WHERE space_id='" + pub +
                 "';UPDATE public_contribution_quotas SET used_nodes=1,used_bytes=7 WHERE user_id='" + user +
                 "';UPDATE node_accounting SET used_nodes=1006;UPDATE storage_accounting SET retained_bytes=7;COMMIT");
    evidence(*db);
    auto store = connect(f);
    auto tx = take(store->beginDeletionWrite());
    auto t = take(tx->deletions().accept(request(f)));
    t = take(tx->deletions().finishTransfers({ t.status.userId, t.revision }, f.accounts.now));
    BOOST_REQUIRE(tx->commit());
    tx = take(store->beginDeletionWrite());
    t = take(tx->deletions().purgePrivateBatch({ t.status.userId, t.revision }, f.accounts.now));
    BOOST_REQUIRE(tx->commit());
    tx.reset();
    store.reset();
    BOOST_CHECK_EQUAL(scalar(*db, "SELECT count(*) FROM nodes WHERE space_id='" + space + "'"), 3);
    evidence(*db);
    store = connect(f);
    tx = take(store->beginDeletionWrite());
    t = take(tx->deletions().purgePrivateBatch({ t.status.userId, t.revision }, f.accounts.now));
    BOOST_CHECK(std::get<ProcessingDeletion>(t.status.progress).phase == DeletionPhase::Finalize);
    t = take(tx->deletions().finalize({ t.status.userId, t.revision }, f.accounts.now));
    BOOST_REQUIRE(tx->commit());
    BOOST_CHECK_EQUAL(scalar(*db, "SELECT count(*) FROM spaces WHERE id='" + space + "'"), 0);
    BOOST_CHECK_EQUAL(scalar(*db, "SELECT count(*) FROM space_identities WHERE id='" + space + "'"), 1);
    BOOST_CHECK_EQUAL(scalar(*db, "SELECT used_bytes FROM public_contribution_quotas WHERE user_id='" + user + "'"), 7);
    BOOST_CHECK_EQUAL(scalar(*db, "SELECT count(*) FROM nodes WHERE id='" + id(2002) + "' AND created_by='" + user + "'"), 1);
    BOOST_CHECK_EQUAL(scalar(*db, "SELECT count(*) FROM blobs WHERE id='" + id(2000) + "' AND unreferenced_at IS NULL"), 1);
    evidence(*db);
    tx = take(store->beginDeletionWrite());
    auto changed = tx->quotas().setLimit(PublicContributionQuota{ bootstrapId<SpaceId>(3), f.accounts.member.id }, {},
                                         { {}, NodeCount::from(1).value() });
    BOOST_REQUIRE(!changed);
    BOOST_CHECK(changed.error().code == ErrorCode::NotFound);
}
// 清除私有回收站时原路径与最后引用状态一起更新。
BOOST_AUTO_TEST_CASE(private_trash_paths_and_last_reference_cleanup_are_atomic) {
    DeletionFixture f;
    auto db = take(openSqliteDatabase(f.database()));
    auto user = f.accounts.member.id.toString();
    auto space = f.accounts.privateSpace.toString();
    auto root = bootstrapId<NodeId>(10).toString();
    sql(*db, "BEGIN IMMEDIATE");
    sql(*db,
        plainBlobs(
            "INSERT INTO blobs(content_id,content_format,id,size,sha256,state,created_at,updated_at,revision,charged_bytes) VALUES('" +
            id(1) + "',0,'" + id(1) + "',7,zeroblob(32),0,200,200,1,7)"));
    sql(*db,
        "INSERT INTO nodes(id,space_id,parent_id,name,kind,created_by,blob_id,revision,trash_entry_id,trashed,created_at,updated_at) VALUES('" +
            id(2) + "','" + space + "',NULL,'removed',1,'" + user + "','" + id(1) + "',1,'" + id(3) + "',1,200,200)");
    sql(*db, "INSERT INTO trash_entries VALUES('" + id(3) + "','" + space + "','" + id(2) + "','" + root +
                 "','removed',1,'" + user + "',200,2592000000200,1,1,7,'" + user + "');INSERT INTO trash_paths VALUES('" +
                 id(3) + "','[\"removed\"]');UPDATE space_quotas SET used_nodes=2,used_bytes=7 WHERE space_id='" + space +
                 "';UPDATE node_accounting SET used_nodes=4;UPDATE storage_accounting SET retained_bytes=7;COMMIT");
    auto store = connect(f);
    auto tx = take(store->beginDeletionWrite());
    auto t = take(tx->deletions().accept(request(f)));
    t = take(tx->deletions().finishTransfers({ t.status.userId, t.revision }, f.accounts.now));
    BOOST_REQUIRE(tx->commit());
    tx = take(store->beginDeletionWrite());
    take(tx->deletions().purgePrivateBatch({ t.status.userId, t.revision }, f.accounts.now));
    tx.reset();
    BOOST_CHECK_EQUAL(scalar(*db, "SELECT count(*) FROM trash_paths"), 1);
    tx = take(store->beginDeletionWrite());
    t = take(tx->deletions().purgePrivateBatch({ t.status.userId, t.revision }, f.accounts.now));
    BOOST_REQUIRE(tx->commit());
    BOOST_CHECK_EQUAL(scalar(*db, "SELECT count(*) FROM trash_paths"), 0);
    BOOST_CHECK_EQUAL(scalar(*db, "SELECT unreferenced_at FROM blobs"), 200);
    BOOST_CHECK_EQUAL(scalar(*db, "SELECT retained_bytes FROM storage_accounting"), 7);
    evidence(*db);
}
// 日志故障后核对任务和审计，最终状态不能只提交一半。
BOOST_AUTO_TEST_CASE(wal_failures_preserve_task_audit_and_atomic_completion) {
    for (auto failure : { SqliteFaultVfs::Failure::WalWrite, SqliteFaultVfs::Failure::WalSync })
        for (bool complete : { false, true }) {
            SqliteFaultVfs vfs;
            DeletionFixture f;
            auto store = connect(f);
            auto tx = take(store->beginDeletionWrite());
            auto t = take(tx->deletions().accept(request(f)));
            if (complete) {
                BOOST_REQUIRE(tx->commit());
                tx = take(store->beginDeletionWrite());
                finish(*tx, t, f.accounts.now);
            }
            vfs.arm(failure);
            auto result = tx->commit();
            BOOST_REQUIRE(vfs.triggered());
            BOOST_REQUIRE(!result);
            BOOST_CHECK(result.error().code == ErrorCode::CommitOutcomeUnknown || result.error().code == ErrorCode::InternalError);
            tx.reset();
            store.reset();
            auto db = take(openSqliteDatabase(f.database()));
            evidence(*db);
            auto state = scalar(*db, "SELECT lifecycle FROM users WHERE id='" + f.accounts.member.id.toString() + "'");
            BOOST_CHECK_EQUAL(scalar(*db, "SELECT count(*) FROM deletion_audit_events WHERE kind=0"), state != 0 ? 1 : 0);
            BOOST_CHECK_EQUAL(scalar(*db, "SELECT count(*) FROM deletion_audit_events WHERE kind=1"), state == 2 ? 1 : 0);
            store = connect(f);
            auto read = take(store->beginDeletionRead());
            auto found = take(read->deletions().findTask(f.accounts.member.id));
            BOOST_CHECK(bool(found) == (state != 0));
        }
}
// 旧快照保持一致，发现损坏任务也不得自动重写。
BOOST_AUTO_TEST_CASE(snapshot_and_corrupt_task_evidence_do_not_silently_repair) {
    DeletionFixture f;
    auto store = connect(f);
    auto pinned = take(store->beginDeletionRead());
    BOOST_CHECK(dynamic_cast<AccountDeletionRepository*>(&pinned->deletions()) == nullptr);
    BOOST_CHECK(take(pinned->deletions().lifecycle(f.accounts.member.id)) == AccountLifecycle::Registered);
    auto other = connect(f);
    auto tx = take(other->beginDeletionWrite());
    auto t = take(tx->deletions().accept(request(f)));
    BOOST_REQUIRE(tx->commit());
    BOOST_CHECK(!take(pinned->deletions().findTask(f.accounts.member.id)));
    pinned.reset();
    auto db = take(openSqliteDatabase(f.database()));
    auto copy = take(SqliteConnection::open(f.root / "copy.sqlite", {}, SqliteOpenMode::Create));
    auto* backup = sqlite3_backup_init(copy->handle(), "main", db->handle(), "main");
    BOOST_REQUIRE(backup);
    BOOST_REQUIRE_EQUAL(sqlite3_backup_step(backup, -1), SQLITE_DONE);
    BOOST_REQUIRE_EQUAL(sqlite3_backup_finish(backup), SQLITE_OK);
    evidence(*copy);
    sql(*copy, "DROP TRIGGER deletion_no_delete;DELETE FROM account_deletions");
    BOOST_CHECK(!verifySqliteDeletionEvidence(*copy));
    BOOST_CHECK_EQUAL(scalar(*db, "SELECT count(*) FROM account_deletions"), 1);
    tx = take(other->beginDeletionWrite());
    auto blocked = take(tx->deletions().block({ t.status.userId, t.revision }, DeletionBlockReason::IntegrityError, f.accounts.now));
    BOOST_REQUIRE(tx->commit());
    sql(*db, "UPDATE space_quotas SET used_nodes=2 WHERE space_id='" + f.accounts.privateSpace.toString() + "'");
    tx = take(other->beginDeletionWrite());
    auto resume = tx->deletions().resume({ t.status.userId, blocked.revision }, f.accounts.now);
    BOOST_REQUIRE(!resume);
    BOOST_CHECK(resume.error().code == ErrorCode::IntegrityError);
    BOOST_CHECK(!tx->commit());
}
// 用量损坏后仍可记录受阻，重开查因并在修正后继续。
BOOST_AUTO_TEST_CASE(detected_quota_damage_can_be_blocked_and_queried_after_reopen) {
    DeletionFixture f;
    auto store = connect(f);
    auto tx = take(store->beginDeletionWrite());
    auto t = take(tx->deletions().accept(request(f)));
    BOOST_REQUIRE(tx->commit());
    auto db = take(openSqliteDatabase(f.database()));
    const auto scope = " WHERE space_id='" + f.accounts.privateSpace.toString() + "'";
    sql(*db, "UPDATE space_quotas SET used_nodes=0" + scope);
    const DeletionCondition condition{ t.status.userId, t.revision };
    tx = take(store->beginDeletionWrite());
    auto failed = tx->deletions().finishTransfers(condition, f.accounts.now);
    BOOST_REQUIRE(!failed);
    BOOST_CHECK(failed.error().code == ErrorCode::IntegrityError);
    tx.reset();
    tx = take(store->beginDeletionWrite());
    auto blocked = take(tx->deletions().block(condition, DeletionBlockReason::IntegrityError, f.accounts.now));
    BOOST_REQUIRE(tx->commit());
    tx.reset();
    store.reset();
    BOOST_CHECK(!verifySqliteSchema(*db));
    store = connect(f);
    auto read = take(store->beginDeletionRead());
    auto saved = take(read->deletions().findTask(condition.user));
    BOOST_REQUIRE(saved);
    auto progress = std::get<BlockedDeletion>(saved->status.progress);
    BOOST_CHECK(progress.phase == DeletionPhase::Transfers);
    BOOST_CHECK(progress.reason == DeletionBlockReason::IntegrityError);
    read.reset();
    tx = take(store->beginDeletionWrite());
    BOOST_CHECK(!tx->deletions().resume({ condition.user, blocked.revision }, f.accounts.now));
    BOOST_CHECK(!tx->commit());
    BOOST_CHECK_EQUAL(scalar(*db, "SELECT used_nodes FROM space_quotas" + scope), 0);
    sql(*db, "UPDATE space_quotas SET used_nodes=1" + scope);
    tx = take(store->beginDeletionWrite());
    take(tx->deletions().resume({ condition.user, blocked.revision }, f.accounts.now));
    BOOST_REQUIRE(tx->commit());
}
// 通过语句跟踪确认普通提交和清理批次不递归扫描所有注销私有树。
BOOST_AUTO_TEST_CASE(full_deletion_tree_scan_is_reserved_for_inspection) {
    DeletionFixture f;
    auto db = take(openSqliteDatabase(f.database()));
    bool active = false;
    unsigned scans = 0;
    auto trace = [](unsigned, void* counter, void* statement, void*) -> int {
        const char* sql = sqlite3_sql(static_cast<sqlite3_stmt*>(statement));
        if (sql && std::string_view(sql).find("WITH RECURSIVE active(space,id,depth)") != std::string_view::npos)
            ++*static_cast<unsigned*>(counter);
        return 0;
    };
    BOOST_REQUIRE_EQUAL(sqlite3_trace_v2(db->handle(), SQLITE_TRACE_STMT, trace, &scans), SQLITE_OK);
    {
        SqliteMetadataTransaction tx(*db, active, bootstrapBudget);
        BOOST_REQUIRE(tx.begin());
        auto t = take(tx.deletions().accept(request(f)));
        t = take(tx.deletions().finishTransfers({ t.status.userId, t.revision }, f.accounts.now));
        take(tx.deletions().purgePrivateBatch({ t.status.userId, t.revision }, f.accounts.now));
        BOOST_REQUIRE(tx.commit());
    }
    {
        SqliteMetadataTransaction tx(*db, active, bootstrapBudget);
        BOOST_REQUIRE(tx.begin());
        take(tx.users().setDisplayName(f.accounts.administrator, {}, DisplayName::parse("Administrator Two").value(), f.accounts.now));
        BOOST_REQUIRE(tx.commit());
    }
    BOOST_CHECK_EQUAL(scans, 0U);
    BOOST_REQUIRE(verifySqliteSchema(*db));
    BOOST_CHECK_GT(scans, 0U);
    sqlite3_trace_v2(db->handle(), 0, nullptr, nullptr);
}
// 每个注销阶段都能随规范化副本恢复，副本续作不能推进源任务。
BOOST_AUTO_TEST_CASE(backup_normalization_preserves_each_deletion_phase_and_resumes_from_copy) {
    for (int phase = 0; phase != 4; ++phase) {
        DeletionFixture f;
        DeletionFixture destinationOwner;
        auto store = connect(f);
        auto tx = take(store->beginDeletionWrite());
        auto& policies = dynamic_cast<TransferPolicyRepository&>(*tx);
        const auto admin = f.accounts.administrator;
        const PolicyChangeActor actor{ admin, bootstrapId<RequestId>(11), f.accounts.now };
        const auto limited = take(TransferRate::from(45));
        auto online = take(policies.setInstanceRates({}, { limited, {} }, actor));
        auto user = take(policies.setUserRates(admin, {}, { TransferRate{}, limited }, actor));
        auto download = take(dynamic_cast<DownloadConcurrencyRepository&>(*tx).setDownloadLimit(admin, {}, take(TransferCount::from(4)), actor));
        auto limit = take(policies.setUploadLimit(admin, {}, take(TransferCount::from(10)), actor));
        auto t = take(tx->deletions().accept(request(f)));
        if (phase > 0) t = take(tx->deletions().finishTransfers({ t.status.userId, t.revision }, f.accounts.now));
        if (phase > 1) t = take(tx->deletions().purgePrivateBatch({ t.status.userId, t.revision }, f.accounts.now));
        if (phase > 2) t = take(tx->deletions().finalize({ t.status.userId, t.revision }, f.accounts.now));
        BOOST_REQUIRE(tx->commit());
        tx.reset();
        store.reset();
        std::atomic<bool> cancelled{ false };
        MaintenanceContext call{ bootstrapId<OperationId>(11), cancelled };
        auto protection = anof::infrastructure::sqlite::testing::plainProtection(f.root);
        auto access = take(anof::infrastructure::system::makeLinuxOfflineInstanceAccess(*protection));
        auto destination = access->acquireDestination(call, f.root, destinationOwner.root / "backup");
        BOOST_REQUIRE(destination);
        {
            auto source = take(openSqliteDatabase(f.database()));
            auto adjusted = anof::infrastructure::sqlite::detail::userLimitTransaction(*source, bootstrapBudget, call,
                                                                                       take(UserLimit::from(20)));
            BOOST_REQUIRE(adjusted && adjusted.value().changed);
            auto copy = take(SqliteConnection::open(destination.value()->staging() / "metadata.sqlite3", {}, SqliteOpenMode::Create));
            auto* backup = sqlite3_backup_init(copy->handle(), "main", source->handle(), "main");
            BOOST_REQUIRE(backup);
            BOOST_REQUIRE_EQUAL(sqlite3_backup_step(backup, -1), SQLITE_DONE);
            BOOST_REQUIRE_EQUAL(sqlite3_backup_finish(backup), SQLITE_OK);
        }
        std::filesystem::permissions(destination.value()->staging() / "metadata.sqlite3",
                                     std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
        auto snapshot = take(makeSqliteMetadataSnapshot(*protection, bootstrapBudget));
        auto excluded = snapshot->normalizeBackup(call, *destination.value());
        BOOST_REQUIRE(excluded);
        auto verified = snapshot->verifyBackup(call, *destination.value());
        BOOST_REQUIRE(verified);
        auto files = take(anof::infrastructure::storage::makeLocalMaintenanceFileStore(*protection));
        InstanceConfiguration config;
        config.developmentHttp = true;
        auto configuration = files->writeConfiguration(call, *destination.value(), config);
        BOOST_REQUIRE(configuration);
        auto index = files->finishObjectIndex(call, *destination.value());
        BOOST_REQUIRE(index);

        // 直接使用规范化副本，补入正常恢复流程在复制时传递的已核验清单。
        const auto instance = bootstrapId<InstanceId>(12);
        BackupManifest manifest{ kContentBackupFormat, "sqlite", "test", kContentSchemaVersion,
                                 kContentInstanceFormat, bootstrapId<BackupId>(15), instance,
                                 f.accounts.now, verified.value(), configuration.value(), index.value(), excluded.value() };
        BOOST_REQUIRE(validateContentManifest(manifest));
        auto dest = anof::infrastructure::system::maintenance::destination(*destination.value());
        BOOST_REQUIRE(dest);
        dest.value()->restoreManifest = manifest;
        BOOST_REQUIRE(snapshot->prepareRestore(call, *destination.value(), instance));
        {
            auto copy = take(openSqliteDatabase(destination.value()->staging() / "metadata.sqlite3"));
            auto savedLimit = anof::infrastructure::sqlite::detail::userLimitTransaction(*copy, bootstrapBudget, call, {});
            BOOST_REQUIRE(savedLimit);
            BOOST_CHECK_EQUAL(savedLimit.value().current.limit.value(), 20);
            BOOST_CHECK_EQUAL(scalar(*copy, "SELECT count(*) FROM user_limit_audit_events WHERE old_limit=10 AND new_limit=20"), 1);
            BOOST_CHECK_EQUAL(scalar(*copy, "SELECT count(*) FROM transfer_policy_audit_events WHERE kind=3"), 1);
        }
        auto restored = take(openSqliteAccountDeletionStore(destination.value()->staging() / "metadata.sqlite3", { bootstrapBudget, {} }));
        auto read = take(restored->beginDeletionRead());
        auto& reader = dynamic_cast<TransferPolicyReader&>(*read);
        auto onlineCopy = take(reader.instanceRates());
        auto userCopy = take(reader.userRates(admin));
        auto limitCopy = take(reader.uploadLimit(admin));
        auto restoredLimit = take(dynamic_cast<DownloadConcurrencyReader&>(*read).downloadLimit(admin));
        BOOST_CHECK(restoredLimit.revision == download.revision && restoredLimit.value == download.value);
        BOOST_CHECK(onlineCopy.revision == online.revision && onlineCopy.value.upload == limited && !onlineCopy.value.download);
        BOOST_CHECK(userCopy.revision == user.revision && userCopy.value.upload == TransferRate{} && userCopy.value.download == limited);
        BOOST_CHECK(limitCopy.revision == limit.revision && limitCopy.value == limit.value);
        auto saved = take(read->deletions().findTask(t.status.userId));
        BOOST_REQUIRE(saved);
        BOOST_CHECK(saved->revision == t.revision);
        if (phase < 3) {
            BOOST_REQUIRE(std::holds_alternative<ProcessingDeletion>(saved->status.progress));
            BOOST_CHECK(std::get<ProcessingDeletion>(saved->status.progress).phase == std::get<ProcessingDeletion>(t.status.progress).phase);
        } else {
            BOOST_CHECK(std::holds_alternative<CompletedDeletion>(saved->status.progress));
        }
        read.reset();
        if (phase < 3) {
            auto write = take(restored->beginDeletionWrite());
            if (phase == 0) t = take(write->deletions().finishTransfers({ t.status.userId, t.revision }, f.accounts.now));
            if (phase < 2) t = take(write->deletions().purgePrivateBatch({ t.status.userId, t.revision }, f.accounts.now));
            take(write->deletions().finalize({ t.status.userId, t.revision }, f.accounts.now));
            BOOST_REQUIRE(write->commit());
        }
        // 副本继续任务不改变源实例的阶段或账户状态。
        auto source = connect(f);
        auto sourceRead = take(source->beginDeletionRead());
        BOOST_CHECK(take(sourceRead->deletions().findTask(f.accounts.member.id))->revision == saved->revision);
    }
}
// 上传责任按位置翻页，活动责任阻止推进，空间退役后终态历史仍在。
BOOST_AUTO_TEST_CASE(transfer_seek_busy_boundary_and_terminal_history_survive_space_retirement) {
    DeletionFixture f;
    auto store = connect(f);
    auto tx = take(store->beginDeletionWrite());
    for (unsigned i = 1; i <= 2; ++i) {
        const auto space = i == 1 ? f.accounts.privateSpace : bootstrapId<SpaceId>(3);
        UploadTarget target{ i == 1 ? bootstrapId<NodeId>(10) : bootstrapId<NodeId>(5), "pending" };
        Upload upload{ UploadId::parse(id(i)).value(),
                       f.accounts.member.id,
                       OperationId::parse(id(i)).value(),
                       { space, target, {}, {} },
                       target,
                       {},
                       UploadState::Creating,
                       {},
                       {},
                       {},
                       StagingLocation::Temporary,
                       {},
                       f.accounts.now,
                       f.accounts.now,
                       uploadExpiry(f.accounts.now, f.accounts.now).value(),
                       {},
                       {} };
        upload.deadline = makeUploadDeadline(upload.createdAt, {}).value();
        BOOST_REQUIRE(tx->uploads().insert(upload));
        BOOST_REQUIRE(registerPlain(*tx, upload));
        BOOST_REQUIRE(tx->quotas().reserve(SpaceQuota{ space }, { {}, NodeCount::from(1).value() }));
        if (i == 2)
            BOOST_REQUIRE(tx->quotas().reserve(PublicContributionQuota{ space, f.accounts.member.id },
                                               { {}, NodeCount::from(1).value() }));
        BOOST_REQUIRE(tx->nodeAccounting().reserve(NodeCount::from(1).value()));
    }
    auto t = take(tx->deletions().accept(request(f)));
    BOOST_REQUIRE(tx->commit());
    auto read = take(store->beginDeletionRead());
    auto first = take(read->deletions().transferResponsibilities(t.status.userId, PageSize::from(1).value(), {}));
    BOOST_REQUIRE_EQUAL(first.items.size(), 1);
    BOOST_REQUIRE(first.next);
    auto last = take(read->deletions().transferResponsibilities(t.status.userId, PageSize::from(1).value(), first.next));
    BOOST_REQUIRE_EQUAL(last.items.size(), 1);
    BOOST_CHECK(!last.next);
    read.reset();
    tx = take(store->beginDeletionWrite());
    auto busy = tx->deletions().finishTransfers({ t.status.userId, t.revision }, f.accounts.now);
    BOOST_REQUIRE(!busy);
    BOOST_CHECK(busy.error().code == ErrorCode::UploadBusy);
    tx.reset();
    auto db = take(openSqliteDatabase(f.database()));
    // 模拟根侧传输清理的同事务确认；这里只测试持久责任门槛，不模拟文件已经删除。
    sql(*db,
        "BEGIN;UPDATE uploads SET state=7,terminal_at=200,forget_after=200+7*86400000000,cleanup_pending=1,generation=generation+1;UPDATE space_quotas SET reserved_nodes=0;UPDATE public_contribution_quotas SET reserved_nodes=0;UPDATE node_accounting SET reserved_nodes=0;COMMIT");
    tx = take(store->beginDeletionWrite());
    busy = tx->deletions().finishTransfers({ t.status.userId, t.revision }, f.accounts.now);
    BOOST_REQUIRE(!busy);
    BOOST_CHECK(busy.error().code == ErrorCode::UploadBusy);
    tx.reset();
    sql(*db, "BEGIN;DELETE FROM contents WHERE upload_id IS NOT NULL;UPDATE uploads SET cleanup_pending=0,generation=generation+1;COMMIT");
    tx = take(store->beginDeletionWrite());
    auto& deleted = dynamic_cast<UploadDeletionRepository&>(tx->uploads());
    take(deleted.deleteHistory(t.status.userId, UploadId::parse(id(1)).value(), RequestId::parse(id(1)).value(), f.accounts.now));
    BOOST_REQUIRE_EQUAL(take(deleted.forgetDeletedByUser(t.status.userId, PageSize{})), 1U);
    finish(*tx, t, f.accounts.now);
    BOOST_REQUIRE(tx->commit());
    read = take(store->beginDeletionRead());
    BOOST_CHECK(take(read->deletions().transferResponsibilities(t.status.userId, PageSize{}, {})).items.empty());
    BOOST_REQUIRE(!take(read->uploads().find(UploadId::parse(id(1)).value())));
    BOOST_REQUIRE(!take(read->uploads().findByClientId(t.status.userId, OperationId::parse(id(1)).value())));
    read.reset();
    BOOST_CHECK_EQUAL(scalar(*db, "SELECT count(*) FROM upload_deletions"), 0);
    BOOST_CHECK_EQUAL(scalar(*db, "SELECT count(*) FROM uploads"), 1);
    evidence(*db);
}

// 无待处理上传的孤立用户预留应报告账目异常，不能一直等待。
BOOST_AUTO_TEST_CASE(orphan_user_reservations_are_integrity_errors) {
    DeletionFixture f;
    auto store = connect(f);
    auto tx = take(store->beginDeletionWrite());
    auto task = take(tx->deletions().accept(request(f)));
    BOOST_REQUIRE(tx->commit());
    auto db = take(openSqliteDatabase(f.database()));
    for (const std::string column : { "reserved_nodes", "reserved_bytes" }) {
        for (const std::string table : { "space_quotas", "public_contribution_quotas" }) {
            auto scope = table == "space_quotas" ? "space_id='" + f.accounts.privateSpace.toString()
                                                 : "user_id='" + task.status.userId.toString();
            auto change = "UPDATE " + table + " SET " + column + "=";
            sql(*db, change + "1 WHERE " + scope + "'");
            tx = take(store->beginDeletionWrite());
            auto next = tx->deletions().finishTransfers({ task.status.userId, task.revision }, f.accounts.now);
            BOOST_REQUIRE(!next);
            BOOST_CHECK(next.error().code == ErrorCode::IntegrityError);
            BOOST_CHECK(!tx->commit());
            tx.reset();
            sql(*db, change + "0 WHERE " + scope + "'");
        }
    }
}

// 物理或节点预留不平时维持原受阻阶段，修正后才允许恢复。
BOOST_AUTO_TEST_CASE(blocked_transfers_require_balanced_shared_reservations_to_resume) {
    for (const std::string ledger : { "storage_accounting SET reserved_bytes=", "node_accounting SET reserved_nodes=" }) {
        DeletionFixture f;
        auto store = connect(f);
        auto tx = take(store->beginDeletionWrite());
        auto task = take(tx->deletions().accept(request(f)));
        BOOST_REQUIRE(tx->commit());
        auto db = take(openSqliteDatabase(f.database()));
        sql(*db, "UPDATE " + ledger + "1 WHERE singleton=1");
        tx = take(store->beginDeletionWrite());
        const DeletionCondition condition{ task.status.userId, task.revision };
        auto next = tx->deletions().finishTransfers(condition, f.accounts.now);
        BOOST_REQUIRE(!next);
        BOOST_CHECK(next.error().code == ErrorCode::IntegrityError);
        tx.reset();
        tx = take(store->beginDeletionWrite());
        auto blocked = take(tx->deletions().block(condition, DeletionBlockReason::IntegrityError, f.accounts.now));
        BOOST_REQUIRE(tx->commit());
        const DeletionCondition retry{ condition.user, blocked.revision };
        tx = take(store->beginDeletionWrite());
        auto resumed = tx->deletions().resume(retry, f.accounts.now);
        BOOST_REQUIRE(!resumed);
        BOOST_CHECK(resumed.error().code == ErrorCode::IntegrityError);
        BOOST_CHECK(!tx->commit());
        tx.reset();
        auto read = take(store->beginDeletionRead());
        auto saved = take(read->deletions().findTask(condition.user));
        BOOST_REQUIRE(saved);
        BOOST_CHECK(saved->revision == blocked.revision);
        auto progress = std::get<BlockedDeletion>(saved->status.progress);
        BOOST_CHECK(progress.phase == DeletionPhase::Transfers);
        BOOST_CHECK(progress.reason == DeletionBlockReason::IntegrityError);
        read.reset();
        sql(*db, "UPDATE " + ledger + "0 WHERE singleton=1");
        tx = take(store->beginDeletionWrite());
        auto running = take(tx->deletions().resume(retry, f.accounts.now));
        auto advanced = take(tx->deletions().finishTransfers({ condition.user, running.revision }, f.accounts.now));
        BOOST_CHECK(std::get<ProcessingDeletion>(advanced.status.progress).phase == DeletionPhase::PrivateTree);
        BOOST_REQUIRE(tx->commit());
    }
}
