// 验证注销任务的阶段推进、重入和数据清理约束。

#define BOOST_TEST_MODULE AnofAccountDeletionContract
#include <tests/persistence_contract/TestAccountDeletionBackend.h>

#include <boost/test/unit_test.hpp>

using namespace anof;
using namespace anof::testing;

namespace {
AcceptAccountDeletion request(const DeletionFixtureAccounts& seed) {
    return { seed.member.id, seed.member.revision, seed.administrator,
             RequestId::parse("00000000-0000-4000-8000-000000000001").value(), seed.now };
}
template <class T>
T checked(Result<T> result) {
    BOOST_REQUIRE(result);
    return std::move(result).value();
}
}  // namespace

// 注销受理与会话撤销必须一起回滚。
BOOST_AUTO_TEST_CASE(acceptance_and_session_revocation_roll_back_together) {
    auto backend = makeTestAccountDeletionBackend();
    BOOST_REQUIRE(backend);
    const auto& seed = backend->accounts();
    auto store = checked(backend->connect());
    {
        auto tx = checked(store->beginDeletionWrite());
        BOOST_CHECK(!store->beginRead());
        auto task = checked(tx->deletions().accept(request(seed)));
        BOOST_CHECK(task.status.acceptedAt == task.status.updatedAt);
        BOOST_CHECK(task.actor == seed.administrator);
        BOOST_CHECK(std::get<ProcessingDeletion>(task.status.progress).phase == DeletionPhase::Transfers);
        BOOST_CHECK(!checked(tx->users().find(seed.member.id)));
        auto denied = tx->authorization().requireActiveSession(seed.memberSession, seed.now);
        BOOST_REQUIRE(!denied);
        BOOST_CHECK(denied.error().code == ErrorCode::Unauthenticated);
    }
    store.reset();
    store = checked(backend->connect());
    auto snapshot = checked(store->beginDeletionRead());
    BOOST_CHECK(checked(snapshot->deletions().lifecycle(seed.member.id)) == AccountLifecycle::Registered);
    BOOST_CHECK(!checked(snapshot->deletions().findTask(seed.member.id)));
    BOOST_CHECK(checked(snapshot->authorization().requireActiveSession(seed.memberSession, seed.now)).userId == seed.member.id);
    auto audit = checked(backend->auditCounts(seed.member.id, request(seed).request));
    BOOST_CHECK_EQUAL(audit.accepted, 0U);
    BOOST_CHECK_EQUAL(audit.completed, 0U);
}

// 受阻任务重连后仍存在，完成后保留历史身份。
BOOST_AUTO_TEST_CASE(blocked_task_survives_reopen_and_completion_keeps_historical_identity) {
    auto backend = makeTestAccountDeletionBackend();
    BOOST_REQUIRE(backend);
    const auto& seed = backend->accounts();
    auto store = checked(backend->connect());
    auto tx = checked(store->beginDeletionWrite());
    auto task = checked(tx->deletions().accept(request(seed)));
    BOOST_REQUIRE(tx->commit());
    tx = checked(store->beginDeletionWrite());
    auto duplicate = tx->deletions().accept(request(seed));
    BOOST_REQUIRE(!duplicate);
    BOOST_CHECK(duplicate.error().code == ErrorCode::PreconditionFailed);
    tx.reset();
    tx = checked(store->beginDeletionWrite());
    auto blocked = checked(tx->deletions().block({ seed.member.id, task.revision }, DeletionBlockReason::StorageUnavailable, seed.now));
    BOOST_REQUIRE(tx->commit());
    tx.reset();
    store.reset();

    store = checked(backend->connect());
    {
        auto read = checked(store->beginDeletionRead());
        auto tasks = checked(read->deletions().unfinished(PageSize{}, {}));
        BOOST_REQUIRE_EQUAL(tasks.items.size(), 1U);
        BOOST_CHECK(tasks.items.front().revision == blocked.revision);
        BOOST_CHECK(std::get<BlockedDeletion>(tasks.items.front().status.progress).reason == DeletionBlockReason::StorageUnavailable);
    }
    tx = checked(store->beginDeletionWrite());
    auto stale = tx->deletions().resume({ seed.member.id, task.revision }, seed.now);
    BOOST_REQUIRE(!stale);
    BOOST_CHECK(stale.error().code == ErrorCode::PreconditionFailed);
    tx.reset();
    tx = checked(store->beginDeletionWrite());
    task = checked(tx->deletions().resume({ seed.member.id, blocked.revision }, seed.now));
    task = checked(tx->deletions().finishTransfers({ seed.member.id, task.revision }, seed.now));
    task = checked(tx->deletions().purgePrivateBatch({ seed.member.id, task.revision }, seed.now));
    task = checked(tx->deletions().finalize({ seed.member.id, task.revision }, seed.now));
    BOOST_REQUIRE(tx->commit());
    auto snapshot = checked(store->beginDeletionRead());
    auto saved = checked(snapshot->deletions().findTask(seed.member.id));
    BOOST_REQUIRE(saved);
    BOOST_CHECK(std::holds_alternative<CompletedDeletion>(saved->status.progress));
    BOOST_CHECK(checked(snapshot->deletions().lifecycle(seed.member.id)) == AccountLifecycle::Deleted);
    BOOST_CHECK(!checked(snapshot->users().findPassword(seed.member.login)));
    BOOST_CHECK(!checked(snapshot->spaces().find(seed.privateSpace)));
    BOOST_CHECK(checked(snapshot->deletions().unfinished(PageSize{}, {})).items.empty());
    auto audit = checked(backend->auditCounts(seed.member.id, task.request));
    BOOST_CHECK_EQUAL(audit.accepted, 1U);
    BOOST_CHECK_EQUAL(audit.completed, 1U);
}

// 受理后继续占用登录名，复用时须分配新身份。
BOOST_AUTO_TEST_CASE(login_reservation_outlives_acceptance_and_reuse_requires_a_new_identity) {
    auto backend = makeTestAccountDeletionBackend();
    BOOST_REQUIRE(backend);
    const auto& seed = backend->accounts();
    auto store = checked(backend->connect());
    auto read = checked(store->beginDeletionRead());
    auto password = checked(read->users().findPasswordById(seed.member.id));
    BOOST_REQUIRE(password);
    auto count = checked(read->users().countUsers());
    read.reset();
    UserProfile profile = seed.member;
    profile.id = UserId::parse("cd34b223-f5de-4d73-b024-431771b01458").value();
    profile.authEpoch = {};
    profile.revision = {};
    profile.createdAt = profile.updatedAt = seed.now;
    NewUser replacement{ profile, std::move(password->encodedHash), {} };

    auto tx = checked(store->beginDeletionWrite());
    auto task = checked(tx->deletions().accept(request(seed)));
    BOOST_REQUIRE(tx->commit());
    tx = checked(store->beginDeletionWrite());
    BOOST_CHECK_EQUAL(checked(tx->users().countUsers()).value(), count.value() - 1);
    auto reserved = tx->users().insert(replacement);
    BOOST_REQUIRE(!reserved);
    BOOST_CHECK(reserved.error().code == ErrorCode::LoginConflict);
    tx.reset();

    tx = checked(store->beginDeletionWrite());
    task = checked(tx->deletions().finishTransfers({ seed.member.id, task.revision }, seed.now));
    task = checked(tx->deletions().purgePrivateBatch({ seed.member.id, task.revision }, seed.now));
    checked(tx->deletions().finalize({ seed.member.id, task.revision }, seed.now));
    BOOST_REQUIRE(tx->commit());

    tx = checked(store->beginDeletionWrite());
    replacement.profile.id = seed.member.id;
    BOOST_CHECK(!tx->users().insert(replacement));
    tx.reset();
    tx = checked(store->beginDeletionWrite());
    replacement.profile.id = profile.id;
    BOOST_REQUIRE(tx->users().insert(replacement));
    auto fresh = checked(tx->users().findPassword(profile.login));
    BOOST_REQUIRE(fresh);
    BOOST_CHECK(fresh->userId == profile.id);
    BOOST_CHECK(checked(tx->deletions().lifecycle(seed.member.id)) == AccountLifecycle::Deleted);
    // 只验证普通注册事务的身份插入原语；让未建立私有空间的测试写入回滚。
}
