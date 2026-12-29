// 验证真实删除事务的名额、持久证据、清理与副本边界。测试入口由共享契约提供。
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataSnapshot.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSchema.h>
#include <anof/infrastructure/persistence/sqlite/SqliteStatement.h>
#include <anof/infrastructure/persistence/sqlite/internal/HistoryDeletion.h>
#include <anof/infrastructure/system/LinuxOfflineInstanceAccess.h>
#include <sqlite3.h>
#include <sys/wait.h>
#include <tests/support/InviteHistoryFixture.h>

#include <future>

#include "DeletionFixture.h"
#include "PlainContentFixture.h"
#include "PlainProtection.h"
#include "PlainUploadFixture.h"

namespace anof::infrastructure::sqlite {
/// 复用共享传输夹具的装载入口，保留上传领域校验。
Result<void> seedTransferUpload(SqliteTransactionContext&, const Upload&);
}  // namespace anof::infrastructure::sqlite

namespace anof::infrastructure::sqlite::testing {
namespace {
template <class T>
T take(Result<T> r) {
    BOOST_REQUIRE(r);
    return std::move(r).value();
}
template <class T>
void expectError(Result<T> r, ErrorCode code) {
    BOOST_REQUIRE(!r);
    BOOST_CHECK(r.error().code == code);
}
std::int64_t scalar(SqliteConnection& db, std::string_view sql) {
    auto s = take(SqliteStatement::prepare(db, sql));
    BOOST_REQUIRE(take(s->step()));
    return take(s->integer(0));
}
const auto request = bootstrapId<RequestId>(12);
const auto owner = bootstrapId<UserId>(8);
const auto one = PageSize::from(1).value();
const auto now = UtcTime{ std::chrono::hours(24) };
const auto bytes = ByteCount::from(4).value();
Upload upload(unsigned n, UserId user = owner) {
    UploadTarget target{ bootstrapId<NodeId>(5), "file" };
    Upload u{ bootstrapId<UploadId>(n), user, bootstrapId<OperationId>(n), { bootstrapId<SpaceId>(3), target, FileLength::from(4).value(), {} }, target, {}, UploadState::Creating, {}, {}, {}, StagingLocation::Temporary, {}, now, now, {}, {}, {} };
    u.deadline = take(makeUploadDeadline(now, {}));
    u.expiresAt = take(uploadExpiry(now, now, *u.deadline));
    return u;
}
UploadDeletionRepository& history(TransferTransaction& tx) {
    return dynamic_cast<UploadDeletionRepository&>(tx.uploads());
}
UploadCapacityRepository& capacity(TransferTransaction& tx) {
    return dynamic_cast<UploadCapacityRepository&>(tx.uploads());
}
/// 在确认文件已清理的事务中解除内容归属和预留，再按原代次更新上传。
void settle(TransferTransaction& tx, Upload u) {
    BOOST_REQUIRE(dynamic_cast<ContentRepository&>(tx).releaseContent(u.id, u.generation));
    BOOST_REQUIRE(tx.storage().releaseReservation(bytes));
    auto match = UploadMatch{ u.state, u.generation, u.durableOffset };
    u.generation = take(u.generation.add(1));
    u.cleanupPending = false;
    BOOST_REQUIRE(tx.uploads().replace(u.id, match, u));
}
/// 使用真实引导库，分别从写事务、后续快照和独立连接核对同一份记录。
struct History : DeletionFixture {
    std::unique_ptr<AccountDeletionStore> connect() {
        return take(openSqliteAccountDeletionStore(database(), { bootstrapBudget, {} }));
    }
    std::unique_ptr<AccountDeletionStore> store = connect();
    auto write() { return take(store->beginDeletionWrite()); }
    auto db() { return take(openSqliteDatabase(database())); }
    Upload terminal(unsigned n, bool pending = false) {
        auto tx = write();
        auto u = upload(n);
        BOOST_REQUIRE(tx->uploads().insert(u));
        BOOST_REQUIRE(registerPlain(*tx, u));
        BOOST_REQUIRE(tx->storage().reserve(bytes));
        UploadMatch before{ u.state, u.generation, u.durableOffset };
        u.generation = take(u.generation.add(1));
        u.state = UploadState::Cancelled;
        u.cleanupPending = true;
        u.terminalAt = now;
        u.forgetAfter = take(earliestForgetTime(now, UploadDays::from(1).value()));
        BOOST_REQUIRE(tx->uploads().replace(u.id, before, u));
        if (!pending) {
            settle(*tx, u);
            u.cleanupPending = false;
            u.generation = take(u.generation.add(1));
        }
        BOOST_REQUIRE(tx->commit());
        return u;
    }
    void erase(const Upload& u) {
        auto tx = write();
        BOOST_REQUIRE(history(*tx).deleteHistory(owner, u.id, request, now));
        BOOST_REQUIRE(tx->commit());
    }
};
}  // namespace

// 完整行在删除提交时消失。回拨时间不早于终态，旧快照与新快照分别看到一致的行和键。
BOOST_FIXTURE_TEST_CASE(history_key_snapshot_and_expiration, History) {
    auto u = terminal(1);
    auto reader = connect();
    auto old = take(reader->beginTransferRead());
    BOOST_REQUIRE(take(old->uploads().findByClientId(owner, u.clientUploadId)));
    auto tx = write();
    BOOST_REQUIRE(history(*tx).deleteHistory(owner, u.id, request, now - std::chrono::hours(1)));
    BOOST_REQUIRE(tx->commit());
    BOOST_CHECK(!take(dynamic_cast<UploadDeletionReader&>(old->uploads()).deletionById(owner, u.id)));
    BOOST_CHECK(take(old->uploads().find(u.id)));
    old.reset();
    auto fresh = take(reader->beginTransferRead());
    BOOST_CHECK(!take(fresh->uploads().find(u.id)));
    auto key = take(dynamic_cast<UploadDeletionReader&>(fresh->uploads()).deletionByKey(owner, u.clientUploadId));
    BOOST_REQUIRE(key);
    BOOST_CHECK(key->deletedAt == now && key->forgetAfter == *u.forgetAfter);
    fresh.reset();
    for (bool changed : { false, true }) {
        tx = write();
        auto retry = upload(1);
        if (changed) retry.original.target.name = retry.target.name = "other";
        expectError(tx->uploads().insert(retry), ErrorCode::UploadKeyConflict);
        BOOST_CHECK(!tx->commit());
    }
    tx = write();
    BOOST_CHECK_EQUAL(take(history(*tx).pruneDeleted(*u.forgetAfter - std::chrono::microseconds(1), one)), 0U);
    BOOST_CHECK_EQUAL(take(history(*tx).pruneDeleted(*u.forgetAfter, one)), 1U);
    BOOST_REQUIRE(tx->commit());
    tx = write();
    BOOST_REQUIRE(tx->uploads().insert(upload(1)));
    BOOST_CHECK_EQUAL(scalar(*db(), "SELECT count(*) FROM browse_audit_events WHERE action='upload_history_deleted'"), 1);
}

// 两层名额同时满时先判原键。释放一个名额后两个账户各自打开连接竞争，只有一个能提交。
BOOST_FIXTURE_TEST_CASE(history_capacity_race, History) {
    auto u = terminal(1);
    UploadCapacityLimits limits;
    limits.recordsInstance = limits.recordsUser = take(UploadRecordLimit::from(1));
    {
        auto tx = write();
        expectError(capacity(*tx).insertWithLimits(upload(1), limits), ErrorCode::Conflict);
    }
    {
        auto tx = write();
        expectError(capacity(*tx).insertWithLimits(upload(2), limits), ErrorCode::UserUploadRecordLimit);
    }
    {
        auto tx = write();
        expectError(capacity(*tx).insertWithLimits(upload(2, accounts.administrator), limits), ErrorCode::InstanceUploadRecordLimit);
    }
    {
        auto tx = write();
        BOOST_REQUIRE(capacity(*tx).insertWithLimits(upload(2), {}));
    }
    erase(u);
    store.reset();
    auto path = database();
    std::promise<void> start;
    auto go = start.get_future().share();
    auto claim = [&](Upload candidate) -> Result<void> {
        auto db = SqliteConnection::open(path, { 5000 });
        if (!db) return db.error();
        go.wait();
        bool active = false;
        SqliteMetadataTransaction tx(*db.value(), active, bootstrapBudget);
        auto begin = tx.begin();
        if (!begin) return begin;
        auto inserted = capacity(tx).insertWithLimits(candidate, limits);
        if (!inserted) return inserted;
        auto registered = registerPlain(tx, candidate);
        if (!registered) return registered;
        auto reserved = tx.storage().reserve(bytes);
        if (!reserved) return reserved;
        auto node = tx.nodeAccounting().reserve(NodeCount::from(1).value());
        if (!node) return node;
        return tx.commit();
    };
    auto a = std::async(std::launch::async, claim, upload(2));
    auto b = std::async(std::launch::async, claim, upload(3, accounts.administrator));
    start.set_value();
    auto first = a.get(), second = b.get();
    BOOST_REQUIRE(bool(first) != bool(second));
    expectError(first ? second : first, ErrorCode::InstanceUploadRecordLimit);
    BOOST_CHECK_EQUAL(scalar(*db(), "SELECT count(*) FROM uploads"), 1);
    store = connect();
    auto tx = write();
    expectError(capacity(*tx).insertWithLimits(upload(1), limits), ErrorCode::UploadKeyConflict);
}

// 已发布文件由节点和对象持有。删除上传历史不会释放其物理占用或撤销文件。
BOOST_FIXTURE_TEST_CASE(history_completed_keeps_published_file, History) {
    auto u = upload(1);
    u.state = UploadState::Completed;
    u.location = StagingLocation::Object;
    u.actualSha256 = Sha256({});
    u.pendingBlobId = bootstrapId<BlobId>(14);
    u.resultNodeId = bootstrapId<NodeId>(15);
    u.durableOffset = take(UploadOffset::from(4));
    u.terminalAt = now;
    u.forgetAfter = take(earliestForgetTime(now, UploadDays::from(1).value()));
    {
        auto raw = db();
        bool active = false;
        SqliteTransactionContext ctx(*raw, active);
        BOOST_REQUIRE(ctx.begin());
        auto blob = u.pendingBlobId->toString();
        auto space = bootstrapId<SpaceId>(3).toString();
        BOOST_REQUIRE(raw->execute(plainBlobs(
            "INSERT INTO blobs(content_id,content_format,id,size,sha256,state,created_at,updated_at,revision,charged_bytes) VALUES('" +
            blob + "',0,'" + blob + "',4,zeroblob(32),0,200,200,1,4)")));
        BOOST_REQUIRE(raw->execute(
            "INSERT INTO nodes(id,space_id,parent_id,name,kind,created_by,blob_id,revision,trashed,created_at,updated_at) VALUES('" +
            u.resultNodeId->toString() + "','" + space + "','" + bootstrapId<NodeId>(5).toString() + "','file',1,'" +
            owner.toString() + "','" + blob +
            "',1,0,200,200);"
            "UPDATE space_quotas SET used_nodes=2,used_bytes=4 WHERE space_id='" +
            space +
            "';UPDATE public_contribution_quotas SET used_nodes=1,used_bytes=4 WHERE user_id='" + owner.toString() +
            "';UPDATE node_accounting SET used_nodes=used_nodes+1;UPDATE storage_accounting SET retained_bytes=4"));
        BOOST_REQUIRE(seedTransferUpload(ctx, u));
        BOOST_REQUIRE(ctx.commit());
    }
    erase(u);
    auto raw = db();
    BOOST_CHECK_EQUAL(scalar(*raw, "SELECT count(*) FROM uploads"), 0);
    BOOST_CHECK_EQUAL(scalar(*raw, "SELECT count(*) FROM nodes n JOIN blobs b ON b.id=n.blob_id JOIN contents c ON c.blob_id=b.id WHERE n.name='file' AND b.state=0 AND c.confirmed=4"), 1);
    BOOST_CHECK_EQUAL(scalar(*raw, "SELECT retained_bytes FROM storage_accounting"), 4);
}

// 已删除残行不进入个人列表和精确键查询。清理事务失败后，账户责任、内容与物理预留仍可恢复。
BOOST_FIXTURE_TEST_CASE(history_pending_cleanup_and_pagination, History) {
    auto first = terminal(1);
    auto u = terminal(2, true);
    auto last = terminal(3);
    erase(u);
    store = connect();
    auto read = take(store->beginBrowseRead());
    BOOST_CHECK(!take(read->uploads().findByClientId(owner, u.clientUploadId)));
    auto counts = take(read->uploads().counts(owner));
    BOOST_CHECK_EQUAL(counts.retainedUser, 2U);
    BOOST_CHECK_EQUAL(counts.retainedGlobal, 2U);
    auto left = take(read->uploads().list(owner, one, {}));
    BOOST_REQUIRE(left.next && !left.items.empty() && left.items.front().id == first.id);
    auto right = take(read->uploads().list(owner, one, left.next));
    BOOST_REQUIRE(!right.next && !right.items.empty() && right.items.front().id == last.id);
    UploadListing query{ { owner, UserRole::Member, {} }, { { UploadSort::CreatedAt, SortDirection::Ascending }, one, {} }, {} };
    auto page = take(read->listings().uploads(query));
    BOOST_REQUIRE(page.next && !page.items.empty() && page.items.front().id == first.id);
    query.window.after = page.next;
    page = take(read->listings().uploads(query));
    BOOST_REQUIRE(!page.next && !page.items.empty() && page.items.front().id == last.id);
    read.reset();
    for (bool commit : { false, true }) {
        store = connect();
        auto tx = write();
        auto pending = take(tx->uploads().scan(UploadScan::CleanupPending, now, one, {}));
        BOOST_REQUIRE_EQUAL(pending.items.size(), 1U);
        BOOST_CHECK(pending.items.front().generation == u.generation);
        BOOST_CHECK(take(tx->storage().get()).reserved == bytes);
        BOOST_CHECK_EQUAL(take(history(*tx).pruneDeleted(*u.forgetAfter, one)), 0U);
        settle(*tx, u);
        if (commit) BOOST_REQUIRE(tx->commit());
    }
    store = connect();
    auto tx = write();
    BOOST_CHECK(!take(tx->uploads().find(u.id)));
    BOOST_CHECK_EQUAL(take(tx->storage().get()).reserved.value(), 0);
    BOOST_CHECK(take(history(*tx).deletionById(owner, u.id)));
    BOOST_CHECK_EQUAL(take(history(*tx).pruneDeleted(*u.forgetAfter, one)), 1U);
    BOOST_CHECK_EQUAL(take(capacity(*tx).pruneExpiredHistory(*u.forgetAfter, one, {})), 1U);
    BOOST_CHECK_EQUAL(take(tx->uploads().counts(owner)).retainedGlobal, 1U);
    BOOST_REQUIRE(tx->commit());
}

// 用一条证据模拟实例上限。满时保留完整历史和名额，到期后可在同一事务清出空间。
BOOST_FIXTURE_TEST_CASE(deletion_pressure_is_independent_of_registration, History) {
    auto a = terminal(1);
    auto b = terminal(2);
    erase(a);
    auto raw = db();
    bool active = false;
    for (bool expired : { false, true }) {
        SqliteTransactionContext ctx(*raw, active);
        BOOST_REQUIRE(ctx.begin());
        auto result = detail::deleteUploadHistory(ctx, owner, b.id, request, expired ? *a.forgetAfter : now, 1);
        if (!expired) {
            expectError(result, ErrorCode::Retryable);
            BOOST_CHECK(!ctx.commit());
            BOOST_CHECK_EQUAL(scalar(*raw, "SELECT count(*) FROM uploads"), 1);
            BOOST_CHECK_EQUAL(scalar(*raw, "SELECT count(*) FROM browse_audit_events"), 1);
        } else {
            BOOST_REQUIRE(result);
            BOOST_REQUIRE(ctx.commit());
            BOOST_CHECK_EQUAL(scalar(*raw, "SELECT count(*) FROM uploads"), 0);
            BOOST_CHECK_EQUAL(scalar(*raw, "SELECT count(*) FROM upload_deletions"), 1);
        }
    }
}

// 非本人、非终态和审计写入失败均不能留下防重证据或释放原有名额。
BOOST_FIXTURE_TEST_CASE(history_authority_state_and_audit_failure, History) {
    auto u = terminal(1);
    {
        auto tx = write();
        expectError(history(*tx).deleteHistory(accounts.administrator, u.id, request, now), ErrorCode::NotFound);
        BOOST_CHECK(!tx->commit());
    }
    {
        auto tx = write();
        auto active = upload(2);
        BOOST_REQUIRE(tx->uploads().insert(active));
        expectError(history(*tx).deleteHistory(owner, active.id, request, now), ErrorCode::UploadStateConflict);
        BOOST_CHECK(!tx->commit());
    }
    auto raw = db();
    BOOST_REQUIRE(raw->execute("CREATE TRIGGER fail_delete BEFORE INSERT ON browse_audit_events BEGIN SELECT raise(ABORT,'audit'); END"));
    auto tx = write();
    BOOST_CHECK(!history(*tx).deleteHistory(owner, u.id, request, now));
    BOOST_CHECK(!tx->commit());
    BOOST_CHECK_EQUAL(scalar(*raw, "SELECT count(*) FROM uploads"), 1);
    BOOST_CHECK_EQUAL(scalar(*raw, "SELECT count(*) FROM upload_deletions"), 0);
    BOOST_REQUIRE(raw->execute("DROP TRIGGER fail_delete"));
    BOOST_REQUIRE(verifySqliteSchema(*raw));
}

// 模拟绕过触发器的磁盘损坏。重开核验必须拒绝与待清理行时限不一致的证据。
BOOST_FIXTURE_TEST_CASE(history_corrupt_cleanup_evidence, History) {
    erase(terminal(1, true));
    auto raw = db();
    BOOST_CHECK(!raw->execute("DELETE FROM upload_deletions"));
    BOOST_CHECK(!raw->execute("UPDATE upload_deletions SET forget_after=forget_after+1"));
    BOOST_REQUIRE_EQUAL(sqlite3_db_config(raw->handle(), SQLITE_DBCONFIG_ENABLE_TRIGGER, 0, nullptr), SQLITE_OK);
    BOOST_REQUIRE(raw->execute("UPDATE upload_deletions SET forget_after=forget_after+1"));
    raw.reset();
    expectError(openSqliteDatabase(database()), ErrorCode::IntegrityError);
}

// WAL 已提交但回执失败，只允许新连接观察原键和唯一审计，不能重放删除。
BOOST_FIXTURE_TEST_CASE(history_unknown_commit_reopens_evidence, History) {
    auto u = terminal(1);
    store.reset();
    {
        auto raw = db();
        bool active = false;
        SqliteMetadataTransaction tx(*raw, active, bootstrapBudget);
        BOOST_REQUIRE(tx.begin());
        BOOST_REQUIRE(history(tx).deleteHistory(owner, u.id, request, now));
        sqlite3_wal_hook(raw->handle(), [](void*, sqlite3*, const char*, int) { return SQLITE_IOERR; }, nullptr);
        expectError(tx.commit(), ErrorCode::CommitOutcomeUnknown);
        BOOST_CHECK(!raw->usable());
    }
    store = connect();
    auto tx = write();
    BOOST_CHECK(take(history(*tx).deletionByKey(owner, u.clientUploadId)));
    BOOST_CHECK(!take(tx->uploads().find(u.id)));
    expectError(history(*tx).deleteHistory(owner, u.id, request, now), ErrorCode::NotFound);
    BOOST_CHECK(!tx->commit());
    BOOST_CHECK_EQUAL(scalar(*db(), "SELECT count(*) FROM browse_audit_events"), 1);
}

// 子进程在提交前或提交后直接退出，重开仍按原代次决定是否有清理责任。
BOOST_FIXTURE_TEST_CASE(history_process_exit_preserves_cleanup, History) {
    auto u = terminal(1, true);
    store.reset();
    for (bool commit : { false, true }) {
        auto pid = ::fork();
        BOOST_REQUIRE(pid >= 0);
        if (!pid) {
            auto raw = openSqliteDatabase(database());
            if (!raw) ::_exit(2);
            bool active = false;
            SqliteMetadataTransaction tx(*raw.value(), active, bootstrapBudget);
            if (!tx.begin() || !history(tx).deleteHistory(owner, u.id, request, now)) ::_exit(3);
            if (commit && !tx.commit()) ::_exit(4);
            ::_exit(0);
        }
        int status = 0;
        BOOST_REQUIRE_EQUAL(::waitpid(pid, &status, 0), pid);
        BOOST_REQUIRE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        auto fresh = connect();
        auto view = take(fresh->beginTransferRead());
        auto deleted = take(dynamic_cast<UploadDeletionReader&>(view->uploads()).deletionByKey(owner, u.clientUploadId));
        BOOST_CHECK_EQUAL(bool(deleted), commit);
        auto item = take(view->uploads().find(u.id));
        BOOST_REQUIRE(item && item->cleanupPending && item->generation == u.generation);
        BOOST_CHECK(take(view->storage().get()).reserved == bytes);
        BOOST_CHECK_EQUAL(scalar(*db(), "SELECT count(*) FROM browse_audit_events"), commit ? 1 : 0);
    }
}

// 提前遗忘只允许用于注销。文件清理和最后一批证据均须先于阶段推进。
BOOST_FIXTURE_TEST_CASE(history_account_deletion_forgets_only_after_cleanup, History) {
    auto a = terminal(1);
    auto b = terminal(2, true);
    erase(a);
    erase(b);
    auto tx = write();
    BOOST_CHECK_EQUAL(take(history(*tx).forgetDeletedByUser(owner, one)), 0U);
    auto task = take(tx->deletions().accept({ owner, {}, accounts.administrator, request, now }));
    BOOST_CHECK_EQUAL(take(history(*tx).forgetDeletedByUser(owner, one)), 0U);
    auto pending = take(tx->deletions().transferResponsibilities(owner, one, {}));
    BOOST_REQUIRE_EQUAL(pending.items.size(), 1U);
    settle(*tx, b);
    BOOST_CHECK_EQUAL(take(history(*tx).forgetDeletedByUser(owner, one)), 1U);
    BOOST_REQUIRE(tx->commit());
    tx = write();
    expectError(tx->deletions().finishTransfers({ owner, task.revision }, now), ErrorCode::UploadBusy);
    BOOST_CHECK(!tx->commit());
    tx = write();
    BOOST_CHECK_EQUAL(take(history(*tx).forgetDeletedByUser(owner, one)), 1U);
    BOOST_REQUIRE(tx->deletions().finishTransfers({ owner, task.revision }, now));
    BOOST_REQUIRE(tx->commit());
    BOOST_CHECK_EQUAL(scalar(*db(), "SELECT count(*) FROM upload_deletions"), 0);
}

// 已使用的邀请与有效邀请一样可以删除。提交前的竞争注册不能绕过写锁，重读后不能再消费。
BOOST_FIXTURE_TEST_CASE(history_invite_used_and_concurrent_registration, History) {
    anof::testing::InviteSample sample;
    sample.admin = accounts.administrator;
    auto invite = sample.invitation();
    auto tx = write();
    BOOST_REQUIRE(tx->invites().insert(invite));
    BOOST_REQUIRE(tx->invites().consume(invite.digest, sample.clock.now()));
    BOOST_REQUIRE(tx->commit());
    auto competitor = take(SqliteConnection::open(database(), { 0 }));
    BOOST_REQUIRE(competitor->execute("CREATE TRIGGER fail_invite BEFORE INSERT ON identity_audit_events WHEN NEW.action='invite_deleted' BEGIN SELECT raise(ABORT,'audit'); END"));
    tx = write();
    BOOST_CHECK(!dynamic_cast<InviteDeletionRepository&>(tx->invites()).deleteInvite(sample.admin, invite.info.id, request, sample.clock.now()));
    BOOST_CHECK(!tx->commit());
    BOOST_CHECK_EQUAL(scalar(*competitor, "SELECT count(*) FROM invites WHERE used_count=1 AND length(sealed_token)=96"), 1);
    BOOST_REQUIRE(competitor->execute("DROP TRIGGER fail_invite"));
    tx = write();
    BOOST_REQUIRE(dynamic_cast<InviteDeletionRepository&>(tx->invites()).deleteInvite(sample.admin, invite.info.id, request, sample.clock.now()));
    expectError(competitor->beginWrite(), ErrorCode::Retryable);
    BOOST_REQUIRE(tx->commit());
    bool active = false;
    SqliteMetadataTransaction concurrent(*competitor, active, bootstrapBudget);
    BOOST_REQUIRE(concurrent.begin());
    expectError(concurrent.invites().consume(invite.digest, sample.clock.now()), ErrorCode::InviteUnavailable);
    BOOST_CHECK(!concurrent.commit());
    BOOST_CHECK_EQUAL(scalar(*competitor, "SELECT count(*) FROM invites"), 0);
    BOOST_CHECK_EQUAL(scalar(*competitor, "SELECT count(*) FROM identity_audit_events WHERE action='invite_deleted'"), 1);
    BOOST_CHECK_EQUAL(scalar(*competitor, "SELECT count(*) FROM identity_audit_events WHERE action='invite_revoked'"), 0);
}

// 规范化真实数据库副本，源库继续持有文件责任、防重键和邀请，独立审计不随副本历史消失。
BOOST_FIXTURE_TEST_CASE(history_backup_removes_only_copy, History) {
    erase(terminal(1));
    erase(terminal(2, true));
    anof::testing::InviteSample sample;
    sample.admin = accounts.administrator;
    {
        auto tx = write();
        BOOST_REQUIRE(tx->invites().insert(sample.invitation()));
        BOOST_REQUIRE(tx->commit());
    }
    DeletionFixture destinationOwner;
    std::atomic<bool> cancelled{ false };
    MaintenanceContext call{ bootstrapId<OperationId>(11), cancelled };
    auto protection = plainProtection(root);
    auto access = take(system::makeLinuxOfflineInstanceAccess(*protection));
    auto dest = access->acquireDestination(call, root, destinationOwner.root / "backup");
    BOOST_REQUIRE(dest);
    auto path = dest.value()->staging() / "metadata.sqlite3";
    auto source = db();
    {
        auto copy = take(SqliteConnection::open(path, {}, SqliteOpenMode::Create));
        auto* backup = sqlite3_backup_init(copy->handle(), "main", source->handle(), "main");
        BOOST_REQUIRE(backup);
        BOOST_REQUIRE_EQUAL(sqlite3_backup_step(backup, -1), SQLITE_DONE);
        BOOST_REQUIRE_EQUAL(sqlite3_backup_finish(backup), SQLITE_OK);
    }
    std::filesystem::permissions(path, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
    auto snapshot = take(makeSqliteMetadataSnapshot(*protection, bootstrapBudget));
    BOOST_REQUIRE(snapshot->normalizeBackup(call, *dest.value()));
    BOOST_REQUIRE(snapshot->verifyBackup(call, *dest.value()));
    auto copy = take(SqliteConnection::open(path, {}, SqliteOpenMode::BackupRead));
    BOOST_REQUIRE(verifySqliteSchema(*copy));
    for (auto table : { "upload_deletions", "uploads", "invites", "contents" }) {
        auto sql = std::string("SELECT count(*) FROM ") + table;
        BOOST_CHECK_EQUAL(scalar(*copy, sql), 0);
        BOOST_CHECK_GT(scalar(*source, sql), 0);
    }
    BOOST_CHECK_EQUAL(scalar(*copy, "SELECT count(*) FROM browse_audit_events"), 2);
    BOOST_CHECK_EQUAL(scalar(*source, "SELECT reserved_bytes FROM storage_accounting"), 4);
}
}  // namespace anof::infrastructure::sqlite::testing
