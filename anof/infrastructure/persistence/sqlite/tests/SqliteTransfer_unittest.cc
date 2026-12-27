// 验证上传登记与遗忘、取消竞争、发布计量及提交不确定性。

#include "PlainContentFixture.h"
#include "PlainUploadFixture.h"
#define BOOST_TEST_MODULE SqliteTransfer
#include <anof/application/ports/UploadCapacityRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteConnection.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataTransaction.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSchema.h>
#include <anof/infrastructure/persistence/sqlite/SqliteStatement.h>
#include <anof/infrastructure/persistence/sqlite/tests/SqliteTestTransferBackend.h>
#include <sqlite3.h>

#include <boost/test/unit_test.hpp>
#include <cstdio>
namespace anof::infrastructure::sqlite::testing {
namespace {
template <class T>
T id(unsigned n = 1) {
    char text[37];
    std::snprintf(text, sizeof(text), "12345678-1234-4234-8234-%012x", n);
    return T::parse(text).value();
}
ByteCount bytes(std::int64_t n) { return ByteCount::from(n).value(); }
QuotaDelta amount(std::int64_t b, std::int64_t n) { return { bytes(b), NodeCount::from(n).value() }; }
UtcTime now{ std::chrono::microseconds{ 1000000 } };
/// 按用户和序号生成不同上传及创建键，保留完整登记期限。
Upload upload(unsigned n = 1, unsigned user = 1) {
    UploadTarget target{ id<NodeId>(), "file" };
    Upload u{ id<UploadId>(n),
              id<UserId>(user),
              id<OperationId>(n),
              { id<SpaceId>(), target, FileLength::from(16).value(), {} },
              target,
              {},
              UploadState::Creating,
              {},
              {},
              {},
              StagingLocation::Temporary,
              {},
              now,
              now,
              uploadExpiry(now, now).value(),
              {},
              {} };
    u.deadline = makeUploadDeadline(now, {}).value();
    return u;
}
anof::testing::TransferSeed seed() {
    QuotaScope scope = SpaceQuota{ id<SpaceId>() };
    return { { { { { id<UserId>(), UserRole::Administrator, {} }, true } },
               {},
               { { id<SpaceId>(), SpaceKind::Public, {}, id<NodeId>() } },
               {},
               { { { id<NodeId>(), id<SpaceId>(), {}, "", id<UserId>(), {}, now, now }, {}, false } },
               { { scope, { amount(100000, 10000), amount(0, 1), amount(0, 0) } },
                 { PublicContributionQuota{ id<SpaceId>(), id<UserId>() },
                   { amount(100000, 10000), amount(0, 1), amount(0, 0) } } } },
             { bytes(100000), bytes(0), bytes(0), {} },
             {} };
}
template <class T>
T take(Result<T> r) {
    BOOST_REQUIRE(r);
    return std::move(r).value();
}
template <class T>
void errorIs(const Result<T>& r, ErrorCode e) {
    BOOST_REQUIRE(!r);
    BOOST_CHECK(r.error().code == e);
}
/// 通过不同连接对比传输事务、读视图和底层持久证据。
struct Fixture {
    SqliteTestTransferBackend backend;
    std::unique_ptr<TransferMetadataStore> store;
    explicit Fixture(anof::testing::TransferSeed s = seed()) {
        BOOST_REQUIRE(backend.reset(s));
        store = take(backend.connect());
    }
    auto write() { return take(store->beginTransferWrite()); }
    auto read() { return take(store->beginTransferRead()); }
    auto raw() { return take(SqliteConnection::open(backend.databasePath(), { 0 }, SqliteOpenMode::Inspect)); }
};
/// 生成代次递增的候选状态，仍由生产仓储判断转换是否合法。
Upload advance(Upload u, UploadState state) {
    u.generation = u.generation.add(1).value();
    u.state = state;
    return u;
}
/// 同一事务内对齐上传进度和明文确认点，清理完成时一并解除归属。
void replace(TransferTransaction& tx, const Upload& before, const Upload& after) {
    auto& content = dynamic_cast<ContentRepository&>(tx);
    if (before.durableOffset != after.durableOffset)
        BOOST_REQUIRE(content.confirmPatch(
            before.id,
            { before.generation, before.durableOffset, after.durableOffset, TailSlot::None, { plainId(before), 0, {} } }));
    if (before.cleanupPending && !after.cleanupPending) BOOST_REQUIRE(content.releaseContent(before.id, before.generation));
    BOOST_REQUIRE(tx.uploads().replace(before.id, { before.state, before.generation, before.durableOffset }, after));
}
}  // namespace
// 基础端口与传输端口共用连接占用标记和快照寿命。
BOOST_AUTO_TEST_CASE(base_and_transfer_share_transaction_and_snapshot_lifetimes) {
    Fixture f;
    auto other = take(f.backend.connect());
    auto tx = f.write();
    errorIs(f.store->beginRead(), ErrorCode::InvalidArgument);
    errorIs(f.store->beginWrite(), ErrorCode::InvalidArgument);
    errorIs(f.store->beginTransferRead(), ErrorCode::InvalidArgument);
    errorIs(other->beginTransferWrite(), ErrorCode::Retryable);
    BOOST_REQUIRE(tx->uploads().insert(upload()));
    BOOST_REQUIRE(registerPlain(*tx, upload()));
    auto snapshot = take(other->beginTransferRead());
    BOOST_CHECK(!take(snapshot->uploads().find(id<UploadId>())));
    BOOST_CHECK(dynamic_cast<UploadRepository*>(&snapshot->uploads()) == nullptr);
    BOOST_REQUIRE(tx->commit());
    BOOST_CHECK(!take(snapshot->uploads().find(id<UploadId>())));
    snapshot.reset();
    snapshot = take(other->beginTransferRead());
    BOOST_REQUIRE(take(snapshot->uploads().find(id<UploadId>())));
    errorIs(tx->uploads().counts(id<UserId>()), ErrorCode::InvalidArgument);
}
namespace {
/// 显式设置本组容量边界，成功登记后在同一事务建立内容记录。
Result<void> registerUpload(TransferTransaction& tx, const Upload& u) {
    const UploadCapacityLimits limits{ UserActiveLimit::from(32).value(), InstanceActiveLimit::from(64).value(),
                                       UploadRecordLimit::from(512).value(), UploadRecordLimit::from(4096).value() };
    auto result = dynamic_cast<UploadCapacityRepository&>(tx.uploads()).insertWithLimits(u, limits);
    if (!result) return result.error();
    return registerPlain(tx, u);
}
}  // namespace
// 显式设置账户活动上限后检查满额、重复键、回滚和完整续页。
BOOST_AUTO_TEST_CASE(capacity_uniqueness_and_bounded_seek) {
    Fixture f;
    {
        auto tx = f.write();
        for (unsigned i = 1; i <= 32; ++i) BOOST_REQUIRE(registerUpload(*tx, upload(i)));
        BOOST_REQUIRE(tx->commit());
    }
    {
        auto tx = f.write();
        errorIs(registerUpload(*tx, upload(33)), ErrorCode::UserActiveUploadLimit);
        BOOST_CHECK(!tx->commit());
    }
    {
        auto tx = f.write();
        auto duplicate = upload(33);
        duplicate.clientUploadId = upload().clientUploadId;
        errorIs(registerUpload(*tx, duplicate), ErrorCode::Conflict);
        BOOST_CHECK(!tx->commit());
    }
    auto snapshot = f.read();
    auto counts = take(snapshot->uploads().counts(id<UserId>()));
    BOOST_CHECK_EQUAL(counts.activeUser, 32);
    std::optional<UploadPosition> after;
    BOOST_CHECK(!take(snapshot->uploads().find(id<UploadId>(33))));
    unsigned count = 0;
    do {
        auto page = take(snapshot->uploads().list(id<UserId>(), PageSize::from(3).value(), after));
        BOOST_REQUIRE(!page.items.empty());
        for (const auto& u : page.items) {
            BOOST_CHECK(u.id == id<UploadId>(++count));
        }
        after = page.next;
    } while (after && count <= 32);
    BOOST_CHECK_EQUAL(count, 32);
    BOOST_CHECK(!after);
    BOOST_CHECK_EQUAL(take(snapshot->uploads().unwrittenCommitment()).value(), 32 * 16);
}
// 多账户占满实例名额后仍有个人余量也应拒绝，转入终态后可再登记。
BOOST_AUTO_TEST_CASE(global_active_limit_and_registration_after_terminal_transition) {
    auto s = seed();
    for (unsigned user : { 2U, 3U }) s.metadata.users.push_back({ { id<UserId>(user), UserRole::Member, {} }, true });
    Fixture f(s);
    {
        auto tx = f.write();
        for (unsigned i = 1; i <= 63; ++i) BOOST_REQUIRE(registerUpload(*tx, upload(i, i <= 32 ? 1 : 2)));
        BOOST_REQUIRE(registerUpload(*tx, upload(64, 3)));
        BOOST_REQUIRE(tx->commit());
    }
    {
        auto tx = f.write();
        const auto counts = take(tx->uploads().counts(id<UserId>(3)));
        BOOST_CHECK_EQUAL(counts.activeGlobal, 64);
        BOOST_CHECK_EQUAL(counts.activeUser, 1);
        errorIs(registerUpload(*tx, upload(65, 3)), ErrorCode::InstanceActiveUploadLimit);
        BOOST_CHECK(!tx->commit());
    }
    {
        auto tx = f.write();
        BOOST_CHECK(!take(tx->uploads().find(id<UploadId>(65))));
        auto original = upload(1);
        auto cancelled = advance(original, UploadState::Cancelled);
        cancelled.terminalAt = now;
        cancelled.forgetAfter = earliestForgetTime(now, UploadLifetimePolicy{}.retention).value();
        cancelled.cleanupPending = true;
        replace(*tx, original, cancelled);
        BOOST_REQUIRE(registerUpload(*tx, upload(65, 1)));
        BOOST_REQUIRE(tx->commit());
    }
    auto read = f.read();
    const auto counts = take(read->uploads().counts(id<UserId>(1)));
    BOOST_CHECK_EQUAL(counts.activeUser, 32);
    BOOST_CHECK_EQUAL(counts.activeGlobal, 64);
    BOOST_CHECK_EQUAL(counts.retainedGlobal, 65);
    const auto history = take(read->uploads().find(id<UploadId>(1)));
    BOOST_REQUIRE(history);
    BOOST_CHECK(history->state == UploadState::Cancelled);
    const auto registered = take(read->uploads().find(id<UploadId>(65)));
    BOOST_REQUIRE(registered);
    BOOST_CHECK(registered->state == UploadState::Creating);
}
// 记录总数受限时不得为新上传主动驱逐已有历史。
BOOST_AUTO_TEST_CASE(retained_limits_do_not_evict_history) {
    for (const unsigned count : { 512U, 4096U }) {
        auto s = seed();
        const unsigned users = count == 512 ? 1 : 9;
        for (unsigned n = 2; n <= users; ++n) s.metadata.users.push_back({ { id<UserId>(n), UserRole::Member, {} }, true });
        for (unsigned i = 1; i <= count; ++i) {
            auto u = upload(i, (i - 1) / 512 + 1);
            u.state = UploadState::Cancelled;
            u.terminalAt = now;
            u.forgetAfter = earliestForgetTime(now, UploadLifetimePolicy{}.retention).value();
            s.uploads.push_back(u);
        }
        Fixture f(s);
        auto tx = f.write();
        errorIs(registerUpload(*tx, upload(count + 1, users)),
                count == 512 ? ErrorCode::UserUploadRecordLimit : ErrorCode::InstanceUploadRecordLimit);
        BOOST_CHECK(!tx->commit());
        auto read = f.read();
        BOOST_CHECK_EQUAL(take(read->uploads().counts(id<UserId>())).retainedGlobal, count);
    }
}
// 巡检、遗忘和名额统计在放弃事务及重开后应一致。
BOOST_AUTO_TEST_CASE(scans_prune_and_capacity_survive_rollback_and_reopen) {
    auto s = seed();
    s.metadata.users.push_back({ { id<UserId>(2), UserRole::Member, {} }, true });
    const auto retention = UploadDays::from(13).value();
    const auto forget = earliestForgetTime(now, retention).value();
    for (unsigned i = 1; i <= 6; ++i) {
        auto u = upload(i, i == 1 ? 2 : 1);
        u.state = i < 3 ? UploadState::Expired : i < 5 ? UploadState::Failed
                                                       : UploadState::Cancelled;
        u.terminalAt = now;
        u.forgetAfter = forget;
        u.cleanupPending = i >= 5;
        s.uploads.push_back(u);
    }
    Fixture f(s);
    BOOST_REQUIRE(f.raw()->execute("INSERT INTO upload_history_visibility VALUES('" + id<UploadId>(2).toString() + "',1000000)"));
    {
        auto tx = f.write();
        auto& repo = dynamic_cast<UploadCapacityRepository&>(tx->uploads());
        BOOST_CHECK_EQUAL(take(repo.userCounts(id<UserId>())).records, 5U);
        UploadCapacityLimits reduced;
        reduced.recordsUser = UploadRecordLimit::from(1).value();
        BOOST_REQUIRE(tx->storage().reserve(bytes(16)));
        errorIs(repo.insertWithLimits(upload(7), reduced), ErrorCode::UserUploadRecordLimit);
        BOOST_CHECK(!tx->commit());
    }
    {
        auto tx = f.write();
        BOOST_CHECK_EQUAL(take(tx->storage().get()).reserved.value(), 0);
        auto& repo = dynamic_cast<UploadCapacityRepository&>(tx->uploads());
        BOOST_CHECK_EQUAL(take(repo.pruneExpiredHistory(forget, PageSize{}, id<UserId>())), 1U);
        // 放弃事务模拟在有界清理提交前退出。
    }
    f.store = take(f.backend.connect());
    std::optional<UploadPosition> cursor;
    {
        auto tx = f.write();
        auto& repo = dynamic_cast<UploadCapacityRepository&>(tx->uploads());
        BOOST_REQUIRE(take(tx->uploads().find(id<UploadId>(2))));
        BOOST_CHECK_EQUAL(take(repo.pruneExpiredHistory(forget - std::chrono::microseconds(1), PageSize{}, {})), 0U);
        BOOST_CHECK_EQUAL(take(repo.pruneExpiredHistory(forget, PageSize{}, id<UserId>())), 1U);
        BOOST_CHECK(!take(tx->uploads().find(id<UploadId>(2))));
        BOOST_REQUIRE(take(tx->uploads().find(id<UploadId>(1))));
        auto page = take(tx->uploads().scan(UploadScan::CleanupPending, now, PageSize{}, {}));
        BOOST_REQUIRE(page.next);
        cursor = page.next;
        auto clean = advance(page.items.front(), page.items.front().state);
        clean.cleanupPending = false;
        replace(*tx, page.items.front(), clean);
        BOOST_REQUIRE(tx->commit());
    }
    f.store = take(f.backend.connect());
    auto tx = f.write();
    auto tail = take(tx->uploads().scan(UploadScan::CleanupPending, now, PageSize{}, cursor));
    BOOST_REQUIRE_EQUAL(tail.items.size(), 1U);
    BOOST_CHECK(tail.items.front().id == id<UploadId>(6));
    auto& repo = dynamic_cast<UploadCapacityRepository&>(tx->uploads());
    BOOST_CHECK_EQUAL(take(repo.pruneExpiredHistory(forget, PageSize::from(10).value(), {})), 4U);
    BOOST_CHECK_EQUAL(take(repo.userCounts(id<UserId>())).records, 1U);
    BOOST_REQUIRE(tx->commit());
}

// 登记时的绝对期限持久保留，进度刷新不能越过它。
BOOST_AUTO_TEST_CASE(registration_deadline_survives_reopen_and_caps_progress_expiry) {
    Fixture f;
    auto u = upload();
    UploadLifetimePolicy policy{ take(UploadDays::from(2)), take(UploadDays::from(5)), take(UploadDays::from(1)) };
    u.deadline = take(makeUploadDeadline(now, policy));
    u.expiresAt = take(uploadExpiry(now, now, *u.deadline));
    auto tx = f.write();
    BOOST_REQUIRE(dynamic_cast<UploadCapacityRepository&>(tx->uploads()).insertWithLimits(u, {}));
    BOOST_REQUIRE(registerPlain(*tx, u));
    auto open = advance(u, UploadState::Open);
    replace(*tx, u, open);
    BOOST_REQUIRE(tx->commit());
    tx.reset();
    f.store = take(f.backend.connect());
    tx = f.write();
    auto stored = take(tx->uploads().find(u.id));
    BOOST_REQUIRE(stored && stored->deadline);
    BOOST_CHECK(stored->deadline->idle == policy.idle && stored->deadline->absolute == now + std::chrono::hours(120));
    auto progress = advance(*stored, UploadState::Open);
    progress.lastProgressAt = now + std::chrono::hours(96);
    progress.expiresAt = take(uploadExpiry(now, progress.lastProgressAt, *stored->deadline));
    progress.durableOffset = take(UploadOffset::from(1));
    BOOST_CHECK(progress.expiresAt == stored->deadline->absolute);
    replace(*tx, *stored, progress);
    BOOST_REQUIRE(tx->commit());
    tx = f.write();
    auto changed = advance(progress, UploadState::Open);
    changed.deadline->idle = take(UploadDays::from(1));
    errorIs(tx->uploads().replace(u.id, { progress.state, progress.generation, progress.durableOffset }, changed), ErrorCode::IntegrityError);
    BOOST_CHECK(!tx->commit());
}
// 巡检续页和到期历史清理应命中相应索引。
BOOST_AUTO_TEST_CASE(indexes_support_queue_cursors_and_expiring_history) {
    Fixture f;
    auto db = f.raw();
    const std::pair<const char*, const char*> scans[] = {
        { "state<5 AND (created_at,id)>(?1,?2) ORDER BY created_at,id", "uploads_active_seek" },
        { "cleanup_pending=1 AND (created_at,id)>(?1,?2) ORDER BY created_at,id", "uploads_cleanup_seek" },
        { "state>=5 AND cleanup_pending=0 AND forget_after<=?1 ORDER BY forget_after,id", "uploads_prune" },
        { "state>=5 AND cleanup_pending=0 AND forget_after<=?1 AND user_id=?2 ORDER BY forget_after,id", "uploads_user_prune" }
    };
    for (const auto& [predicate, index] : scans) {
        auto q = take(SqliteStatement::prepare(*db, std::string("EXPLAIN QUERY PLAN SELECT id FROM uploads WHERE ") + predicate + " LIMIT 10"));
        std::string plan;
        while (take(q->step())) plan += take(q->text(3));
        BOOST_TEST_CONTEXT(plan) {
            BOOST_CHECK(plan.find(index) != std::string::npos);
            BOOST_CHECK(plan.find("TEMP B-TREE") == std::string::npos);
        }
    }
}

// 批量取消和状态改变后活动队列游标仍能继续。
BOOST_AUTO_TEST_CASE(active_cursor_survives_state_change_and_bulk_cancellation) {
    Fixture f;
    auto tx = f.write();
    auto& repo = dynamic_cast<UploadCapacityRepository&>(tx->uploads());
    for (unsigned i = 1; i <= 128; ++i) {
        auto u = upload(i);
        BOOST_REQUIRE(repo.insertWithLimits(u, {}));
        BOOST_REQUIRE(registerPlain(*tx, u));
    }
    auto first = take(tx->uploads().scan(UploadScan::Active, now, PageSize{}, {}));
    BOOST_REQUIRE(first.next);
    auto cancelled = advance(first.items.front(), UploadState::Cancelled);
    cancelled.terminalAt = now;
    cancelled.forgetAfter = earliestForgetTime(now, UploadDays{}).value();
    cancelled.cleanupPending = true;
    replace(*tx, first.items.front(), cancelled);
    BOOST_REQUIRE(repo.markUserCancellation(id<UserId>()));
    BOOST_REQUIRE(repo.markUserCancellation(id<UserId>()));
    auto tail = take(tx->uploads().scan(UploadScan::Active, now, PageSize::from(200).value(), first.next));
    BOOST_REQUIRE_EQUAL(tail.items.size(), 127U);
    for (unsigned i = 0; i < tail.items.size(); ++i) {
        BOOST_CHECK(tail.items[i].id == id<UploadId>(i + 2));
        BOOST_CHECK(tail.items[i].cancelRequested && tail.items[i].generation.value() == 2);
    }
    BOOST_REQUIRE(tx->commit());
}

// 验证过时代次、取消竞争与最早遗忘时刻。
BOOST_AUTO_TEST_CASE(generation_cancellation_and_retention_boundaries) {
    auto s = seed();
    auto committing = upload();
    committing.state = UploadState::Committing;
    committing.durableOffset = UploadOffset::from(16).value();
    committing.actualSha256 = Sha256({});
    committing.pendingBlobId = id<BlobId>();
    s.uploads = { committing };
    Fixture f(s);
    {
        auto tx = f.write();
        auto ids = take(tx->uploads().requestUserCancellation(id<UserId>()));
        BOOST_CHECK_EQUAL(ids.size(), 1);
        BOOST_CHECK(take(tx->uploads().requestUserCancellation(id<UserId>())).empty());
        BOOST_REQUIRE(tx->commit());
    }
    {
        auto read = f.read();
        auto row = take(read->uploads().find(committing.id));
        BOOST_REQUIRE(row);
        BOOST_CHECK(row->cancelRequested);
        BOOST_CHECK_EQUAL(row->generation.value(), 2);
        auto expired = take(read->uploads().scan(UploadScan::Expired, committing.expiresAt, PageSize{}, {}));
        BOOST_CHECK(expired.items.empty());
    }
    committing.cancelRequested = true;
    committing.generation = UploadGeneration::from(2).value();
    auto cancelled = advance(committing, UploadState::Cancelled);
    cancelled.terminalAt = now;
    cancelled.forgetAfter = earliestForgetTime(now, UploadLifetimePolicy{}.retention).value();
    cancelled.cleanupPending = true;
    {
        auto tx = f.write();
        replace(*tx, committing, cancelled);
        BOOST_REQUIRE(tx->commit());
    }
    auto later = now + std::chrono::hours(24 * 7);
    {
        auto tx = f.write();
        errorIs(tx->uploads().eraseTerminal(cancelled.id, cancelled.generation, later), ErrorCode::Conflict);
    }
    auto clean = advance(cancelled, UploadState::Cancelled);
    clean.cleanupPending = false;
    {
        auto tx = f.write();
        replace(*tx, cancelled, clean);
        BOOST_REQUIRE(tx->commit());
    }
    {
        auto tx = f.write();
        errorIs(tx->uploads().eraseTerminal(clean.id, clean.generation, later - std::chrono::microseconds(1)), ErrorCode::Conflict);
    }
    {
        auto read = f.read();
        BOOST_CHECK_EQUAL(take(read->uploads().scan(UploadScan::RetentionElapsed, later, PageSize{}, {})).items.size(), 1);
    }
    {
        auto tx = f.write();
        BOOST_REQUIRE(tx->uploads().eraseTerminal(clean.id, clean.generation, later));
        BOOST_REQUIRE(tx->commit());
    }
    BOOST_CHECK(!take(f.read()->uploads().find(clean.id)));
}
// 非法替换或代次溢出时整批取消标记都要撤销。
BOOST_AUTO_TEST_CASE(invalid_replacements_and_overflow_roll_back_all_cancellation_marks) {
    auto s = seed();
    s.uploads = { upload(1), upload(2) };
    s.uploads.back().generation = UploadGeneration::from(INT64_MAX).value();
    Fixture f(s);
    {
        auto tx = f.write();
        errorIs(tx->uploads().requestUserCancellation(id<UserId>()), ErrorCode::IntegrityError);
        BOOST_CHECK(!tx->commit());
    }
    {
        auto read = f.read();
        BOOST_CHECK(!take(read->uploads().find(id<UploadId>()))->cancelRequested);
    }
    auto changed = advance(upload(), UploadState::Open);
    changed.original.target.name = "different";
    {
        auto tx = f.write();
        errorIs(tx->uploads().replace(changed.id, { UploadState::Creating, {}, {} }, changed), ErrorCode::IntegrityError);
    }
    BOOST_REQUIRE(f.raw()->execute(
        "PRAGMA ignore_check_constraints=ON; UPDATE uploads SET state=99,generation=generation+1 WHERE generation=1"));
    {
        auto read = f.read();
        errorIs(read->uploads().find(id<UploadId>()), ErrorCode::IntegrityError);
    }
}
// 发布把预留转为实际占用，读回对象元数据不能被随意改写。
BOOST_AUTO_TEST_CASE(publication_moves_reservations_and_exposes_immutable_blob_metadata) {
    Fixture f;
    const QuotaScope space = SpaceQuota{ id<SpaceId>() };
    const QuotaScope contribution = PublicContributionQuota{ id<SpaceId>(), id<UserId>() };
    Blob blob{ id<BlobId>(), FileLength::from(16).value(), Sha256({}), ContentFormat::Plain, id<ContentId>(2) };
    {
        auto tx = f.write();
        for (const auto& scope : { space, contribution }) BOOST_REQUIRE(tx->quotas().reserve(scope, amount(16, 1)));
        BOOST_REQUIRE(tx->storage().reserve(bytes(16)));
        BOOST_REQUIRE(tx->commit());
    }
    {
        auto raw = f.raw();
        bool active = false;
        auto tx = std::make_unique<SqliteMetadataTransaction>(*raw, active, PasswordHashLimits{ 8192, 1, 1 });
        BOOST_REQUIRE(tx->begin());
        BOOST_REQUIRE(tx->blobs().insert({ blob, BlobState::Available, now, now, {}, {}, {}, ByteCount::from(blob.size.value()).value(), {} }));
        BOOST_REQUIRE(raw->execute(plainBlobOwners));
        BOOST_REQUIRE(tx->storage().publishReservation(bytes(16)));
        for (const auto& scope : { space, contribution }) BOOST_REQUIRE(tx->quotas().commitReservation(scope, amount(16, 1)));
        auto node = take(tx->nodes().insertFile({ { id<NodeId>(2), id<SpaceId>(), id<NodeId>(), "file", id<UserId>(), now }, blob.id }));
        BOOST_CHECK(std::holds_alternative<FileContentMetadata>(node.content));
        BOOST_REQUIRE(tx->nodes().advanceRevision(id<NodeId>(), Revision{}, now));
        BOOST_REQUIRE(tx->transferAudit().append({ TransferEventKind::Publish, id<RequestId>(), id<UserId>(), id<UploadId>(), now, {} }));
        BOOST_REQUIRE(tx->commit());
    }
    auto read = f.read();
    auto storage = take(read->storage().get());
    BOOST_CHECK_EQUAL(storage.retained.value(), 16);
    BOOST_CHECK_EQUAL(storage.reserved.value(), 0);
    BOOST_CHECK(take(read->blobs().hasNodeReference(blob.id)));
    BOOST_CHECK(!take(read->blobs().hasUploadReference(blob.id)));
    BOOST_REQUIRE(take(read->blobs().findByNode(id<NodeId>(2))));
    for (const auto& scope : { space, contribution }) {
        auto quota = take(read->quotas().get(scope));
        BOOST_CHECK_EQUAL(quota.state.used.nodes.value(), 2);
        BOOST_CHECK_EQUAL(quota.state.reserved.nodes.value(), 0);
    }
}
// 物理预算边界和溢出不得破坏清理时的归还规则。
BOOST_AUTO_TEST_CASE(storage_budget_overflow_and_cleanup_semantics) {
    auto s = seed();
    s.storage = { bytes(1), bytes(10), bytes(16), Revision{} };
    Fixture f(s);
    {
        auto tx = f.write();
        errorIs(tx->storage().reserve(bytes(0)), ErrorCode::StorageBudgetExceeded);
    }
    {
        auto tx = f.write();
        errorIs(tx->storage().setBudget(Revision::from(2).value(), bytes(100)), ErrorCode::PreconditionFailed);
    }
    {
        auto tx = f.write();
        errorIs(tx->storage().setBudget(Revision{}, bytes(25)), ErrorCode::StorageBudgetExceeded);
    }
    {
        auto tx = f.write();
        BOOST_REQUIRE(tx->storage().releaseReservation(bytes(0)));
        BOOST_CHECK_EQUAL(take(tx->storage().get()).revision.value(), 1);
        BOOST_REQUIRE(tx->storage().releaseReservation(bytes(16)));
        BOOST_REQUIRE(tx->commit());
    }
    {
        auto tx = f.write();
        errorIs(tx->storage().releaseReservation(bytes(1)), ErrorCode::IntegrityError);
    }
    BOOST_REQUIRE(f.raw()->execute("UPDATE storage_accounting SET revision=9223372036854775807"));
    {
        auto tx = f.write();
        errorIs(tx->storage().setBudget(Revision::from(INT64_MAX).value(), bytes(100)), ErrorCode::IntegrityError);
    }
    BOOST_CHECK_EQUAL(take(f.read()->storage().get()).budget.value(), 1);
}
// 审计失败同时回滚上传预留和文件节点发布。
BOOST_AUTO_TEST_CASE(audit_failure_rolls_back_reservation_and_file_publication) {
    Fixture f;
    auto tx = f.write();
    auto raw = f.raw();
    // 故障触发器在连接校验之后注入，所有修改仍走生产仓储。
    tx.reset();
    BOOST_REQUIRE(raw->execute(
        "CREATE TRIGGER fail_transfer_audit BEFORE INSERT ON transfer_audit_events BEGIN SELECT RAISE(ABORT,'injected'); END"));
    tx = f.write();
    BOOST_REQUIRE(tx->uploads().insert(upload()));
    BOOST_REQUIRE(registerPlain(*tx, upload()));
    BOOST_REQUIRE(tx->storage().reserve(bytes(16)));
    BOOST_REQUIRE(tx->quotas().reserve(SpaceQuota{ id<SpaceId>() }, amount(16, 1)));
    Blob blob{ id<BlobId>(), FileLength::from(16).value(), Sha256({}), ContentFormat::Plain, id<ContentId>(2) };
    BOOST_REQUIRE(tx->blobs().insert({ blob, BlobState::Available, now, now, {}, {}, {}, ByteCount::from(blob.size.value()).value(), {} }));
    BOOST_REQUIRE(tx->nodes().insertFile({ { id<NodeId>(2), id<SpaceId>(), id<NodeId>(), "file", id<UserId>(), now }, blob.id }));
    BOOST_REQUIRE(tx->nodes().advanceRevision(id<NodeId>(), Revision{}, now));
    BOOST_REQUIRE(tx->quotas().commitReservation(SpaceQuota{ id<SpaceId>() }, amount(16, 1)));
    BOOST_REQUIRE(tx->storage().publishReservation(bytes(16)));
    errorIs(
        tx->transferAudit().append({ TransferEventKind::Publish, id<RequestId>(), id<UserId>(), id<UploadId>(), now, {} }),
        ErrorCode::IntegrityError);
    BOOST_CHECK(!tx->commit());
    auto read = f.read();
    BOOST_CHECK(!take(read->uploads().find(id<UploadId>())));
    BOOST_CHECK_EQUAL(take(read->storage().get()).reserved.value(), 0);
    BOOST_CHECK_EQUAL(take(read->storage().get()).retained.value(), 0);
    BOOST_CHECK(!take(read->blobs().find(blob.id)));
    BOOST_CHECK(!take(read->blobs().findByNode(id<NodeId>(2))));
    BOOST_CHECK_EQUAL(take(read->quotas().get(SpaceQuota{ id<SpaceId>() })).state.used.nodes.value(), 1);
}
// 预留竞争须串行计算，修改预算时核对最新账本版本。
BOOST_AUTO_TEST_CASE(reservations_serialize_and_budget_changes_compare_current_revision) {
    auto s = seed();
    s.storage.budget = bytes(16);
    Fixture f(s);
    auto other = take(f.backend.connect());
    auto tx = f.write();
    BOOST_REQUIRE(tx->storage().reserve(bytes(16)));
    errorIs(other->beginTransferWrite(), ErrorCode::Retryable);
    BOOST_REQUIRE(tx->commit());
    auto next = take(other->beginTransferWrite());
    errorIs(next->storage().reserve(bytes(1)), ErrorCode::StorageBudgetExceeded);
    BOOST_CHECK(!next->commit());
    next = take(other->beginTransferWrite());
    errorIs(next->storage().setBudget(Revision{}, bytes(15)), ErrorCode::PreconditionFailed);
    BOOST_CHECK(!next->commit());
    next = take(other->beginTransferWrite());
    BOOST_REQUIRE(next->storage().releaseReservation(bytes(16)));
    BOOST_REQUIRE(next->storage().setBudget(Revision::from(3).value(), bytes(8)));
    BOOST_REQUIRE(next->commit());
    tx = f.write();
    errorIs(tx->storage().reserve(bytes(9)), ErrorCode::StorageBudgetExceeded);
    BOOST_CHECK(!tx->commit());
    tx = f.write();
    BOOST_REQUIRE(tx->quotas().reserve(SpaceQuota{ id<SpaceId>() }, amount(100000, 9999)));
    BOOST_REQUIRE(tx->commit());
    next = take(other->beginTransferWrite());
    errorIs(next->quotas().reserve(SpaceQuota{ id<SpaceId>() }, amount(0, 1)), ErrorCode::QuotaExceeded);
    BOOST_CHECK(!next->commit());
}
// 结果未知不能触发反向写入，须用新的仓储查询持久证据。
BOOST_AUTO_TEST_CASE(unknown_commit_never_permits_inverse_writes_and_fresh_store_reads_evidence) {
    Fixture f;
    auto raw = f.raw();
    bool active = false;
    {
        SqliteMetadataTransaction tx(*raw, active, { 8192, 1, 1 });
        BOOST_REQUIRE(tx.begin());
        BOOST_REQUIRE(tx.uploads().insert(upload()));
        BOOST_REQUIRE(registerPlain(tx, upload()));
        BOOST_REQUIRE(tx.storage().reserve(bytes(16)));
        BOOST_REQUIRE(tx.quotas().reserve(SpaceQuota{ id<SpaceId>() }, amount(16, 1)));
        BOOST_REQUIRE(tx.transferAudit().append({ TransferEventKind::Create, id<RequestId>(), id<UserId>(), id<UploadId>(), now, {} }));
        auto deny = [](void*, int operation, const char* first, const char*, const char*, const char*) {
            return operation == SQLITE_TRANSACTION && first && std::string_view(first) != "BEGIN" ? SQLITE_DENY : SQLITE_OK;
        };
        BOOST_REQUIRE_EQUAL(sqlite3_set_authorizer(raw->handle(), deny, nullptr), SQLITE_OK);
        auto result = tx.commit();
        BOOST_REQUIRE_EQUAL(sqlite3_set_authorizer(raw->handle(), nullptr, nullptr), SQLITE_OK);
        errorIs(result, ErrorCode::CommitOutcomeUnknown);
        BOOST_CHECK(!raw->usable() && !active);
        errorIs(tx.storage().releaseReservation(bytes(16)), ErrorCode::InvalidArgument);
        errorIs(tx.uploads().find(id<UploadId>()), ErrorCode::InvalidArgument);
    }
    raw.reset();
    auto fresh = take(f.backend.connect());
    auto read = take(fresh->beginTransferRead());
    BOOST_CHECK(!take(read->uploads().find(id<UploadId>())));
    BOOST_CHECK_EQUAL(take(read->storage().get()).reserved.value(), 0);
    BOOST_CHECK_EQUAL(take(read->quotas().get(SpaceQuota{ id<SpaceId>() })).state.reserved.nodes.value(), 0);
    BOOST_CHECK(take(f.backend.readTransferAudit()).empty());
}

}  // namespace anof::infrastructure::sqlite::testing
