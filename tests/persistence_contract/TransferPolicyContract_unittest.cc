// 验证用户传输设置的版本约束和失败后可见性。

#define BOOST_TEST_MODULE AnofTransferPolicyContract
#include <tests/persistence_contract/TestTransferPolicyBackend.h>

#include <boost/test/unit_test.hpp>

using namespace anof;
using namespace anof::testing;

// 清除覆盖后保留修订号，未知提交可回读。
BOOST_AUTO_TEST_CASE(clear_retains_revision_and_unknown_commit_can_be_read_back) {
    auto backend = makeTestTransferPolicyBackend();
    const auto user = backend->member();
    auto store = backend->connect();
    auto tx = store->beginDriveWrite().value();
    auto& policies = dynamic_cast<TransferPolicyRepository&>(*tx);
    auto initial = policies.uploadLimit(user).value();
    BOOST_REQUIRE(!initial.value);
    auto overrideValue = TransferCount::from(10).value();
    auto changed = policies.setUploadLimit(user, initial.revision, overrideValue, backend->actor()).value();
    BOOST_REQUIRE(changed.revision != initial.revision);
    BOOST_REQUIRE(tx->commit());
    tx.reset();
    tx = store->beginDriveWrite().value();
    auto& next = dynamic_cast<TransferPolicyRepository&>(*tx);
    auto noop = next.setUploadLimit(user, changed.revision, overrideValue, backend->actor()).value();
    BOOST_REQUIRE(noop.revision == changed.revision);
    auto cleared = next.setUploadLimit(user, changed.revision, {}, backend->actor()).value();
    BOOST_REQUIRE(cleared.revision != changed.revision);
    backend->loseNextCommitAcknowledgement();
    auto commit = tx->commit();
    BOOST_REQUIRE(!commit);
    BOOST_CHECK(commit.error().code == ErrorCode::CommitOutcomeUnknown);
    tx.reset();
    store = backend->connect();
    auto read = store->beginDriveRead().value();
    auto persisted = dynamic_cast<TransferPolicyReader&>(*read).uploadLimit(user).value();
    BOOST_CHECK(!persisted.value);
    BOOST_CHECK(persisted.revision == cleared.revision);
    read.reset();
    const auto events = backend->policyAudit();
    BOOST_REQUIRE_EQUAL(events.size(), 2U);
    const auto& reset = std::get<UploadConcurrencyChanged>(events.back().change);
    BOOST_CHECK(reset.target == user);
    BOOST_CHECK(reset.previous.value == overrideValue);
    BOOST_CHECK(!reset.current.value);
    BOOST_CHECK(reset.current.revision == cleared.revision);
    tx = store->beginDriveWrite().value();
    auto stale = dynamic_cast<TransferPolicyRepository&>(*tx).setUploadLimit(user, initial.revision, {}, backend->actor());
    BOOST_REQUIRE(!stale);
    BOOST_CHECK(stale.error().code == ErrorCode::PreconditionFailed);
}

// 复制中断不留下目标成员或审计。
BOOST_AUTO_TEST_CASE(interrupted_copy_leaves_no_destination_members_or_audit) {
    auto backend = makeTestTransferPolicyBackend();
    auto plan = backend->copyPlan();
    BOOST_REQUIRE_GE(plan.mapping.size(), 2U);
    auto store = backend->connect();
    auto tx = store->beginDriveWrite().value();
    BOOST_REQUIRE(validateDirectoryCopyPlan(plan));
    // Exercise the identical plan without injection first; rollback the control transaction.
    BOOST_REQUIRE(dynamic_cast<DirectoryCopyRepository&>(*tx).copyDirectory(plan, backend->actor().request));
    tx.reset();
    tx = store->beginDriveWrite().value();
    backend->failCopyAfterFirstInsert();
    auto interrupted = dynamic_cast<DirectoryCopyRepository&>(*tx).copyDirectory(plan, backend->actor().request);
    BOOST_REQUIRE(!interrupted);
    BOOST_CHECK(interrupted.error().code == ErrorCode::StorageFull);
    tx.reset();
    store = backend->connect();
    auto read = store->beginDriveRead().value();
    for (const auto& mapped : plan.mapping) {
        BOOST_CHECK(!read->nodes().find(mapped.destination).value());
        BOOST_CHECK(read->nodes().find(mapped.source).value());
    }
    BOOST_CHECK_EQUAL(backend->copyAuditCount(), 0U);
}

// 同一事务内实例与账户速率各自持久化。
BOOST_AUTO_TEST_CASE(online_and_account_rates_persist_independently_on_the_same_transaction) {
    auto backend = makeTestTransferPolicyBackend();
    auto store = backend->connect();
    auto tx = store->beginDriveWrite().value();
    auto& writer = dynamic_cast<TransferPolicyRepository&>(*tx);
    const auto user = backend->member();
    const auto defaults = writer.instanceRates().value();
    const auto account = writer.userRates(user).value();
    BOOST_REQUIRE(!defaults.value.upload && !defaults.value.download);
    BOOST_REQUIRE(!account.value.upload && !account.value.download);
    const auto limited = TransferRate::from(25).value();
    const auto admin = writer.setInstanceRates(defaults.revision, { limited, {} }, backend->actor()).value();
    const auto member = writer.setUserRates(user, account.revision, { TransferRate{}, {} }, backend->actor()).value();
    BOOST_REQUIRE(tx->commit());
    tx.reset();
    store = backend->connect();
    auto snapshot = store->beginDriveRead().value();
    auto& reader = dynamic_cast<TransferPolicyReader&>(*snapshot);
    auto inherited = reader.instanceRates().value();
    auto overrideValue = reader.userRates(user).value();
    BOOST_CHECK(inherited.revision == admin.revision);
    BOOST_CHECK(inherited.value.upload == limited);
    BOOST_CHECK(overrideValue.revision == member.revision);
    BOOST_CHECK(overrideValue.value.upload == TransferRate{});
    BOOST_CHECK(!overrideValue.value.download);
    snapshot.reset();
    const auto audit = backend->policyAudit();
    BOOST_REQUIRE_EQUAL(audit.size(), 2U);
    BOOST_CHECK(std::holds_alternative<RateDefaultsChanged>(audit.front().change));
    BOOST_CHECK(std::get<UserRatesChanged>(audit.back().change).target == user);
}
