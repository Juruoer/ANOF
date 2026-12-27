// 验证邀请码回看、隐藏及审计的持久化语义。

#define BOOST_TEST_MODULE AnofInviteHistoryContract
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
    void hide(UtcTime now) {
        auto tx = write();
        auto& repo = repository(*tx);
        auto result = repo.hide(id, now);
        BOOST_REQUIRE(result && result.value().changed);
        BOOST_REQUIRE(repo.appendAccess({ request, result.value().hiddenAt, admin, id, InviteAccessAction::Hidden }));
        BOOST_REQUIRE(tx->commit());
    }
};
}  // namespace

// 隐藏回滚后可重试，成功后只清除密文且重复操作幂等。
BOOST_FIXTURE_TEST_CASE(hide_rolls_back_then_erases_only_ciphertext_and_is_idempotent, Scenario) {
    const auto when = row.info.expiresAt;
    {
        auto tx = write();
        BOOST_REQUIRE(repository(*tx).hide(id, when));
        BOOST_REQUIRE(repository(*tx).appendAccess({ request, when, admin, id, InviteAccessAction::Hidden }));
        // No commit: history, payload and audit must roll back together.
    }
    auto visible = read();
    BOOST_REQUIRE(std::get<SealedInvite>(visible.history).bytes() == payload().bytes());
    hide(when);
    auto hidden = read();
    BOOST_CHECK(hidden.digest == row.digest);
    BOOST_CHECK(std::get<HiddenInvite>(hidden.history).hiddenAt == when);
    {
        auto tx = write();
        auto retry = repository(*tx).hide(id, clock.now());
        BOOST_REQUIRE(retry && !retry.value().changed);
        BOOST_CHECK(retry.value().hiddenAt == when);
        BOOST_REQUIRE(tx->commit());
    }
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

// 仅已耗尽或已撤销的邀请可提前隐藏。
BOOST_FIXTURE_TEST_CASE(only_final_consumption_or_revocation_allows_early_hide, Scenario) {
    for (int i = 0; i < 2; ++i) {
        {
            auto tx = write();
            auto denied = repository(*tx).hide(id, clock.now());
            BOOST_REQUIRE(!denied);
            BOOST_CHECK(denied.error().code == ErrorCode::InviteStillValid);
        }
        auto tx = write();
        BOOST_REQUIRE(tx->invites().consume(row.digest, clock.now()));
        BOOST_REQUIRE(tx->commit());
    }
    hide(clock.now());
    BOOST_CHECK_EQUAL(read().info.usedCount.value(), 2);
}

// 回看审计不消耗次数，隐藏后撤销保留原时间。
BOOST_FIXTURE_TEST_CASE(reveal_audit_does_not_consume_and_hidden_revocation_keeps_time, Scenario) {
    {
        auto tx = write();
        BOOST_REQUIRE(repository(*tx).appendAccess({ request, clock.now(), admin, id, InviteAccessAction::Revealed }));
        BOOST_REQUIRE(tx->commit());
    }
    BOOST_CHECK_EQUAL(read().info.usedCount.value(), 0);
    {
        auto tx = write();
        BOOST_REQUIRE(tx->invites().revoke(id, clock.now()));
        BOOST_REQUIRE(tx->commit());
    }
    hide(clock.now() + std::chrono::seconds(1));
    BOOST_CHECK(read().info.revokedAt == clock.now());
}
}  // namespace anof::testing
