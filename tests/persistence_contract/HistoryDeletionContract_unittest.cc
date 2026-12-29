// 验证真实上传和邀请事务删除、回滚、防重及清理责任的可见性。
#define BOOST_TEST_MODULE AnofHistoryDeletionContract
#include <anof/application/ports/ContentStore.h>
#include <anof/application/ports/HistoryDeletion.h>
#include <anof/application/ports/UploadCapacityRepository.h>
#include <tests/persistence_contract/TestTransferBackend.h>
#include <tests/support/InviteHistoryFixture.h>
#include <tests/support/SharingFixture.h>

#include <boost/test/unit_test.hpp>
using namespace anof;
using namespace anof::testing;

// 删除有效邀请和注册资格一起生效，未提交时两者均不得丢失。
BOOST_FIXTURE_TEST_CASE(delete_valid_invite_atomically, InviteSample) {
    auto backend = makeTestMetadataBackend();
    MetadataSeed seed;
    seed.users.push_back({ { admin, UserRole::Administrator, AuthEpoch{} }, true });
    BOOST_REQUIRE(backend->reset(seed));
    auto store = backend->connect().value();
    auto tx = store->beginWrite().value();
    auto row = invitation();
    BOOST_REQUIRE(tx->invites().insert(row));
    BOOST_REQUIRE(tx->identityAudit().append({ request, clock.now(), InviteCreated{ admin, id } }));
    BOOST_REQUIRE(tx->commit());
    tx.reset();
    auto erase = [&]() {
        return dynamic_cast<InviteDeletionRepository&>(tx->invites()).deleteInvite(admin, id, sharingId<RequestId>('7'), clock.now());
    };
    for (bool commit : { false, true }) {
        tx = store->beginWrite().value();
        BOOST_REQUIRE(tx->invites().find(id).value());
        BOOST_REQUIRE(erase());
        if (commit) BOOST_REQUIRE(tx->commit());
        tx.reset();
    }
    tx = store->beginWrite().value();
    BOOST_CHECK(!tx->invites().find(id).value());
    auto again = erase();
    BOOST_REQUIRE(!again);
    BOOST_CHECK(again.error().code == ErrorCode::NotFound);
    tx.reset();
    tx = store->beginWrite().value();
    BOOST_CHECK(!tx->invites().consume(row.digest, clock.now()));
}

// 清理未完也要释放两层记录名额，删除回滚则两者都不释放。
BOOST_AUTO_TEST_CASE(delete_pending_upload_releases_capacity_but_protects_key) {
    auto backend = makeTestTransferBackend();
    auto user = sharingId<UserId>('1');
    auto space = sharingId<SpaceId>('2');
    auto root = sharingId<NodeId>('3');
    auto now = SharingClock{}.now();
    TransferSeed seed{};
    seed.metadata.users.push_back({ { user, UserRole::Administrator, AuthEpoch{} }, true });
    seed.metadata.spaces.push_back({ space, SpaceKind::Public, {}, root });
    seed.metadata.nodes.push_back({ { root, space, {}, "", user, Revision{}, now, now }, {}, false });
    BOOST_REQUIRE(backend->reset(seed));
    auto store = backend->connect().value();
    auto tx = store->beginTransferWrite().value();
    auto capacity = [&]() -> UploadCapacityRepository& { return dynamic_cast<UploadCapacityRepository&>(tx->uploads()); };
    auto history = [&]() -> UploadDeletionRepository& { return dynamic_cast<UploadDeletionRepository&>(tx->uploads()); };
    UploadCapacityLimits limits;
    limits.recordsUser = limits.recordsInstance = UploadRecordLimit::from(1).value();
    UploadTarget target{ root, "sample" };
    Upload u{ sharingId<UploadId>('4'), user, sharingId<OperationId>('5'), { space, target, {}, {} }, target, {}, UploadState::Creating, {}, {}, {}, StagingLocation::Temporary, {}, now, now, {}, {}, {} };
    u.deadline = makeUploadDeadline(now, {}).value();
    u.expiresAt = uploadExpiry(now, now, *u.deadline).value();
    auto next = u;
    next.id = sharingId<UploadId>('6');
    next.clientUploadId = sharingId<OperationId>('7');
    BOOST_REQUIRE(capacity().insertWithLimits(u, limits));
    BOOST_REQUIRE(dynamic_cast<ContentRepository&>(*tx).registerContent(u.id, { sharingId<ContentId>('4'), ContentFormat::Plain, u.original.length }));
    UploadMatch match{ u.state, u.generation, u.durableOffset };
    u.state = UploadState::Cancelled;
    u.terminalAt = now;
    u.forgetAfter = earliestForgetTime(now, UploadDays{}).value();
    u.cleanupPending = true;
    u.generation = u.generation.add(1).value();
    BOOST_REQUIRE(tx->uploads().replace(u.id, match, u));
    BOOST_REQUIRE(tx->commit());
    tx.reset();
    auto erase = [&]() { return history().deleteHistory(user, u.id, sharingId<RequestId>('8'), now); };
    for (bool commit : { false, true }) {
        tx = store->beginTransferWrite().value();
        BOOST_REQUIRE_EQUAL(capacity().userCounts(user).value().records, 1U);
        BOOST_CHECK(!history().deletionByKey(user, u.clientUploadId).value());
        BOOST_REQUIRE(erase());
        if (commit) BOOST_REQUIRE(tx->commit());
        tx.reset();
    }
    tx = store->beginTransferWrite().value();
    BOOST_REQUIRE_EQUAL(capacity().userCounts(user).value().records, 0U);
    auto evidence = history().deletionByKey(user, u.clientUploadId).value();
    BOOST_REQUIRE(evidence);
    BOOST_CHECK(evidence->forgetAfter == *u.forgetAfter);
    BOOST_CHECK(!evidence->mayPrune(*u.forgetAfter, true));
    BOOST_REQUIRE(history().pruneDeleted(*u.forgetAfter, PageSize{}));
    BOOST_REQUIRE(history().deletionById(user, u.id).value());
    BOOST_REQUIRE(capacity().insertWithLimits(next, limits));
    tx.reset();
    tx = store->beginTransferWrite().value();
    auto again = erase();
    BOOST_REQUIRE(!again);
    BOOST_CHECK(again.error().code == ErrorCode::NotFound);
}
