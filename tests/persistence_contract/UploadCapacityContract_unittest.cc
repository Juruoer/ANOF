// 核对上传容量判定与过期历史裁剪的数据库行为。

#include <anof/application/ports/ContentStore.h>
#define BOOST_TEST_MODULE AnofUploadCapacityContract
#include <anof/application/ports/OfflineUserLimit.h>
#include <anof/application/ports/TransferPolicyDispatcher.h>
#include <anof/application/ports/UploadCapacityRepository.h>
#include <tests/persistence_contract/TestTransferBackend.h>
#include <tests/persistence_contract/TestTransferPolicyBackend.h>

#include <boost/test/unit_test.hpp>

using namespace anof;
using namespace anof::testing;

namespace {
template <class IdType>
IdType testId(char last) {
    std::string text = "11111111-1111-4111-8111-111111111110";
    text.back() = last;
    return IdType::parse(text).value();
}

struct CapacityFixture {
    UserId user = testId<UserId>('1');
    SpaceId space = testId<SpaceId>('2');
    NodeId root = testId<NodeId>('3');
    UtcTime created{ std::chrono::seconds(1) };
    std::unique_ptr<TestTransferBackend> backend = makeTestTransferBackend();

    CapacityFixture() {
        TransferSeed seed{};
        seed.metadata.users.push_back({ { user, UserRole::Administrator, AuthEpoch{} }, true });
        seed.metadata.spaces.push_back({ space, SpaceKind::Public, {}, root });
        seed.metadata.nodes.push_back({ { root, space, {}, "", user, Revision{}, created, created }, {}, false });
        BOOST_REQUIRE(backend->reset(seed));
    }

    Upload row(char key) const {
        UploadTarget target{ root, "sample" };
        Upload u{ testId<UploadId>(key), user, testId<OperationId>(key), { space, target, {}, {} }, target, {}, UploadState::Creating, {}, {}, {}, StagingLocation::Temporary, {}, created, created, {}, {}, {} };
        u.deadline = makeUploadDeadline(created, {}).value();
        u.expiresAt = uploadExpiry(created, created, *u.deadline).value();
        return u;
    }
};
}  // namespace

// 容量快照、分页与保留策略使用同一上传事务。
BOOST_FIXTURE_TEST_CASE(capacity_snapshot_pages_and_retention_share_the_upload_transaction, CapacityFixture) {
    auto store = backend->connect().value();
    auto tx = store->beginTransferWrite().value();
    auto writer = [&]() -> UploadCapacityRepository& { return dynamic_cast<UploadCapacityRepository&>(tx->uploads()); };
    auto first = row('4');
    auto second = row('5');
    UploadCapacityLimits limits;
    limits.activeUser = UserActiveLimit::from(2).value();
    BOOST_REQUIRE(writer().insertWithLimits(first, limits));
    tx.reset();
    tx = store->beginTransferWrite().value();
    BOOST_CHECK_EQUAL(writer().userCounts(user).value().records, 0U);
    BOOST_REQUIRE(writer().insertWithLimits(first, limits));
    BOOST_REQUIRE(writer().insertWithLimits(second, limits));
    for (const auto& u : { first, second })
        BOOST_REQUIRE(dynamic_cast<ContentRepository&>(*tx).registerContent(u.id,
                                                                            { ContentId::parse(u.id.toString()).value(), ContentFormat::Plain, u.original.length }));
    BOOST_REQUIRE(tx->commit());
    tx.reset();

    tx = store->beginTransferWrite().value();
    auto replay = tx->uploads().findByClientId(user, first.clientUploadId).value();
    BOOST_REQUIRE(replay);
    BOOST_CHECK(replay->original == first.original);
    BOOST_REQUIRE(replay->deadline);
    BOOST_CHECK(replay->deadline->absolute == first.deadline->absolute);
    auto rejected = writer().insertWithLimits(row('6'), limits);
    BOOST_REQUIRE(!rejected);
    BOOST_CHECK(rejected.error().code == ErrorCode::UserActiveUploadLimit);
    tx.reset();

    tx = store->beginTransferWrite().value();
    auto page = tx->uploads().scan(UploadScan::Active, created, PageSize{}, {}).value();
    BOOST_REQUIRE(page.next);
    BOOST_REQUIRE_EQUAL(page.items.size(), 1U);
    BOOST_CHECK(page.items.front().id == first.id);
    auto tail = tx->uploads().scan(UploadScan::Active, created, PageSize{}, page.next).value();
    BOOST_REQUIRE_EQUAL(tail.items.size(), 1U);
    BOOST_CHECK(tail.items.front().id == second.id);

    auto terminate = [&](Upload u) {
        const UploadMatch expected{ u.state, u.generation, u.durableOffset };
        u.state = UploadState::Cancelled;
        u.terminalAt = created;
        u.forgetAfter = earliestForgetTime(created, UploadDays{}).value();
        u.cleanupPending = true;
        u.generation = u.generation.add(1).value();
        BOOST_REQUIRE(tx->uploads().replace(u.id, expected, u));
        return u;
    };
    auto cancelled = terminate(first);
    terminate(second);
    const auto now = *cancelled.forgetAfter;
    BOOST_CHECK_EQUAL(writer().userCounts(user).value().active, 0U);
    BOOST_CHECK_EQUAL(writer().pruneExpiredHistory(now, PageSize{}, user).value(), 0U);
    const UploadMatch expected{ cancelled.state, cancelled.generation, cancelled.durableOffset };
    BOOST_REQUIRE(dynamic_cast<ContentRepository&>(*tx).releaseContent(cancelled.id, cancelled.generation));
    cancelled.generation = cancelled.generation.add(1).value();
    cancelled.cleanupPending = false;
    BOOST_REQUIRE(tx->uploads().replace(cancelled.id, expected, cancelled));
    BOOST_CHECK_EQUAL(writer().pruneExpiredHistory(now - std::chrono::microseconds(1), PageSize{}, {}).value(), 0U);
    BOOST_CHECK_EQUAL(writer().pruneExpiredHistory(now, PageSize{}, {}).value(), 1U);
    BOOST_REQUIRE(tx->commit());
    tx.reset();
    auto snapshot = store->beginTransferRead().value();
    BOOST_CHECK_EQUAL(dynamic_cast<UploadCapacityReader&>(snapshot->uploads()).userCounts(user).value().records, 1U);
    BOOST_CHECK(!snapshot->uploads().findByClientId(user, first.clientUploadId).value());
}

// 下载覆盖支持回滚和冲突检测且独立推进修订号。
BOOST_AUTO_TEST_CASE(download_override_rollback_conflict_and_independent_revision) {
    auto backend = makeTestTransferPolicyBackend();
    auto store = backend->connect();
    const auto user = backend->member();
    auto tx = store->beginDriveWrite().value();
    auto writer = [&]() -> DownloadConcurrencyRepository& { return dynamic_cast<DownloadConcurrencyRepository&>(*tx); };
    const auto initial = writer().downloadLimit(user).value();
    BOOST_CHECK(!initial.value);
    const auto limit = TransferCount::from(3).value();
    BOOST_REQUIRE(writer().setDownloadLimit(user, initial.revision, limit, backend->actor()));
    tx.reset();
    tx = store->beginDriveWrite().value();
    BOOST_CHECK(writer().downloadLimit(user).value().revision == initial.revision);
    auto changed = writer().setDownloadLimit(user, initial.revision, limit, backend->actor()).value();
    BOOST_CHECK(changed.value == limit);
    BOOST_CHECK(changed.revision != initial.revision);
    BOOST_REQUIRE(tx->commit());
    tx.reset();
    tx = store->beginDriveWrite().value();
    auto stale = writer().setDownloadLimit(user, initial.revision, limit, backend->actor());
    BOOST_REQUIRE(!stale);
    BOOST_CHECK(stale.error().code == ErrorCode::PreconditionFailed);
    tx.reset();
    tx = store->beginDriveWrite().value();
    BOOST_CHECK(writer().setDownloadLimit(user, changed.revision, limit, backend->actor()).value().revision == changed.revision);
    auto cleared = writer().setDownloadLimit(user, changed.revision, {}, backend->actor()).value();
    BOOST_CHECK(!cleared.value);
    BOOST_CHECK(cleared.revision != changed.revision);
    BOOST_CHECK(dynamic_cast<TransferPolicyReader&>(*tx).uploadLimit(user).value().revision == Revision{});
    BOOST_REQUIRE(tx->commit());
    tx.reset();
    const auto audit = backend->policyAudit();
    BOOST_REQUIRE_EQUAL(audit.size(), 2U);
    BOOST_CHECK(std::get<DownloadConcurrencyChanged>(audit.back().change).current.revision == cleared.revision);
}
