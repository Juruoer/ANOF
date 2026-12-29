// 验证邀请码回看、删除及审计的持久化语义。

#define BOOST_TEST_MODULE AnofInviteHistoryContract
#include <anof/application/ports/HistoryDeletion.h>
#include <tests/persistence_contract/TestMetadataBackend.h>
#include <tests/support/InviteHistoryFixture.h>

#include <boost/test/unit_test.hpp>

namespace anof::testing {
namespace {
struct Scenario : InviteSample {
    std::unique_ptr<TestMetadataBackend> backend = makeTestMetadataBackend();
    std::unique_ptr<MetadataStore> store;
    NewInvite row = invitation();

    Scenario() {
        BOOST_REQUIRE(backend);
        MetadataSeed seed;
        seed.users.push_back({ { admin, UserRole::Administrator, AuthEpoch{} }, true });
        BOOST_REQUIRE(backend->reset(seed));
        auto opened = backend->connect();
        BOOST_REQUIRE(opened);
        store = std::move(opened).value();
        auto tx = write();
        BOOST_REQUIRE(tx->invites().insert(row));
        BOOST_REQUIRE(tx->identityAudit().append({ request, clock.now(), InviteCreated{ admin, id } }));
        BOOST_REQUIRE(tx->commit());
    }

    std::unique_ptr<MetadataTransaction> write() {
        auto result = store->beginWrite();
        BOOST_REQUIRE(result);
        return std::move(result).value();
    }
    InviteHistoryRepository& repository(MetadataTransaction& tx) {
        return dynamic_cast<InviteHistoryRepository&>(tx.invites());
    }
    InviteHistoryRecord read() {
        auto snapshot = store->beginRead();
        BOOST_REQUIRE(snapshot);
        auto& reader = dynamic_cast<InviteHistoryReader&>(snapshot.value()->invites());
        auto result = reader.history(id);
        BOOST_REQUIRE(result && result.value());
        return *result.value();
    }
    Result<void> erase(MetadataTransaction& tx, UtcTime now) {
        return dynamic_cast<InviteDeletionRepository&>(tx.invites()).deleteInvite(admin, id, request, now);
    }
    void removeAndVerify(UtcTime now) {
        {
            auto tx = write();
            BOOST_REQUIRE(erase(*tx, now));
            BOOST_REQUIRE(tx->commit());
        }
        auto tx = write();
        auto absent = repository(*tx).history(id);
        BOOST_REQUIRE(absent && !absent.value());
        auto retry = erase(*tx, now);
        BOOST_REQUIRE(!retry && retry.error().code == ErrorCode::NotFound);
    }
};
}  // namespace

// 到期邀请删除回滚时密文不变，提交后不能再消费或撤销。
BOOST_FIXTURE_TEST_CASE(expired_invite_deletion_rolls_back_then_removes_history, Scenario) {
    const auto when = row.info.expiresAt;
    {
        auto tx = write();
        BOOST_REQUIRE(erase(*tx, when));
    }
    BOOST_REQUIRE(read().sealed.bytes() == payload().bytes());
    removeAndVerify(when);
    {
        auto tx = write();
        auto used = tx->invites().consume(row.digest, clock.now());
        BOOST_REQUIRE(!used);
        BOOST_CHECK(used.error().code == ErrorCode::InviteUnavailable);
    }
    {
        auto tx = write();
        auto revoked = tx->invites().revoke(id, clock.now());
        BOOST_REQUIRE(!revoked);
        BOOST_CHECK(revoked.error().code == ErrorCode::NotFound);
    }
}

// 未使用和部分使用的邀请均允许删除，回滚后仍可继续使用。
BOOST_FIXTURE_TEST_CASE(deletion_accepts_valid_and_exhausted_invites, Scenario) {
    for (int i = 0; i < 2; ++i) {
        {
            auto tx = write();
            BOOST_REQUIRE(erase(*tx, clock.now()));
        }
        auto tx = write();
        BOOST_REQUIRE(tx->invites().consume(row.digest, clock.now()));
        BOOST_REQUIRE(tx->commit());
    }
    BOOST_CHECK_EQUAL(read().info.usedCount.value(), 2);
    removeAndVerify(clock.now());
}

// 回看审计不消耗次数，已撤销记录也允许删除。
BOOST_FIXTURE_TEST_CASE(reveal_audit_does_not_consume_and_revoked_invites_can_be_deleted, Scenario) {
    {
        auto tx = write();
        BOOST_REQUIRE(repository(*tx).appendAccess({ request, clock.now(), admin, id }));
        BOOST_REQUIRE(tx->commit());
    }
    BOOST_CHECK_EQUAL(read().info.usedCount.value(), 0);
    {
        auto tx = write();
        BOOST_REQUIRE(tx->invites().revoke(id, clock.now()));
        BOOST_REQUIRE(tx->commit());
    }
    BOOST_CHECK(read().info.revokedAt == clock.now());
    removeAndVerify(clock.now());
}
}  // namespace anof::testing
