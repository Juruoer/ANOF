// 用真实后端验证本人会话的有效范围、稳定标识和同一事务内的选择性撤销。
#define BOOST_TEST_MODULE SessionManagementContract
#include <anof/application/ports/SessionManagementRepository.h>
#include <tests/persistence_contract/TestMetadataBackend.h>

#include <boost/test/unit_test.hpp>
#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

namespace anof::testing {
namespace {
/// 两名用户持有两种模式的登录，读写各用独立的事务作用域。
struct Scenario {
    UserId owner = UserId::parse("00000000-0000-4000-8000-000000000001").value();
    UserId other = UserId::parse("00000000-0000-4000-8000-000000000002").value();
    UtcTime now{ std::chrono::seconds{ 1700000000 } };
    SessionCredential current{ SessionDigest({ 1 }), CredentialMode::Cookie };
    SessionCredential foreign{ SessionDigest({ 4 }), CredentialMode::Bearer };
    std::unique_ptr<TestMetadataBackend> backend = makeTestMetadataBackend();
    std::unique_ptr<MetadataStore> store;

    Scenario() {
        MetadataSeed seed;
        seed.users = { { { owner, UserRole::Administrator, AuthEpoch{} }, true }, { { other, UserRole::Member, AuthEpoch{} }, true } };
        BOOST_REQUIRE(backend->reset(seed));
        store = backend->connect().value();
        auto tx = store->beginWrite().value();
        for (std::uint8_t i = 1; i <= 5; ++i) {
            // 第 2、3 条同一时刻创建，第 5 条恰好到期。
            auto created = now - std::chrono::seconds(i == 1 ? 1 : 2);
            const auto mode = i == 1 ? CredentialMode::Cookie : CredentialMode::Bearer;
            const auto expiry = i == 5 ? now : now + std::chrono::hours(1);
            const NewSession row{ SessionDigest({ i }), i == 4 ? other : owner, AuthEpoch{}, mode, created, expiry, LoginOrigin{ AuthenticationSource::ipv4({ 192, 0, 2, 1 }), {} } };
            BOOST_REQUIRE(tx->sessions().insert(row));
        }
        BOOST_REQUIRE(tx->commit());
    }

    /// 每次重开快照核对列表与名额计数是否一致。
    std::vector<ActiveSession> list(UserId user, SessionCredential cred) {
        auto snap = store->beginRead().value();
        auto& repo = dynamic_cast<SessionManagementReader&>(snap->sessions());
        auto rows = repo.listActive(user, cred, now).value();
        BOOST_CHECK_EQUAL(snap->sessions().countActive(user, now).value().value(), static_cast<std::int64_t>(rows.size()));
        return rows;
    }
};
}  // namespace

// 在重开连接后仍用同一公开标识定位，撤销发生回滚时不得改变列表。
BOOST_FIXTURE_TEST_CASE(stable_order_and_single_revoke, Scenario) {
    auto rows = list(owner, current);
    BOOST_REQUIRE_EQUAL(rows.size(), 3U);
    BOOST_CHECK(rows[0].current && !rows[1].current && !rows[2].current);
    BOOST_CHECK(rows[1].id < rows[2].id);
    BOOST_CHECK(rows[0].mode == CredentialMode::Cookie && rows[1].mode == CredentialMode::Bearer);
    store.reset();
    store = backend->connect().value();
    for (bool commit : { false, true }) {
        auto tx = store->beginWrite().value();
        auto& repo = dynamic_cast<SessionManagementRepository&>(tx->sessions());
        BOOST_REQUIRE(repo.revokeOther(owner, current, rows[1].id, now));
        if (commit) BOOST_REQUIRE(tx->commit());
    }
    auto remaining = list(owner, current);
    BOOST_REQUIRE_EQUAL(remaining.size(), 2U);
    BOOST_CHECK(remaining[0].id == rows[0].id && remaining[1].id == rows[2].id);
    auto tx = store->beginWrite().value();
    auto& repo = dynamic_cast<SessionManagementRepository&>(tx->sessions());
    BOOST_CHECK(repo.revokeOther(owner, current, rows[1].id, now).error().code == ErrorCode::NotFound);
}

// 不能撤销自身或他人。错误模式不能充当当前凭据批量退出登录。
BOOST_FIXTURE_TEST_CASE(scope_mode_and_revoke_others, Scenario) {
    const auto self = list(owner, current).at(0).id;
    const auto outsider = list(other, foreign).at(0).id;
    for (auto id : { self, outsider }) {
        auto tx = store->beginWrite().value();
        auto& repo = dynamic_cast<SessionManagementRepository&>(tx->sessions());
        BOOST_CHECK(repo.revokeOther(owner, current, id, now).error().code == (id == self ? ErrorCode::InvalidArgument : ErrorCode::NotFound));
    }
    {
        auto tx = store->beginWrite().value();
        auto& repo = dynamic_cast<SessionManagementRepository&>(tx->sessions());
        BOOST_CHECK(repo.revokeOthers(owner, { current.digest, CredentialMode::Bearer }, now).error().code == ErrorCode::Unauthenticated);
    }
    for (int expected : { 2, 0 }) {
        auto tx = store->beginWrite().value();
        auto& repo = dynamic_cast<SessionManagementRepository&>(tx->sessions());
        BOOST_CHECK_EQUAL(repo.revokeOthers(owner, current, now).value().value(), expected);
        BOOST_REQUIRE(tx->commit());
    }
    BOOST_CHECK_EQUAL(list(owner, current).size(), 1U);
    BOOST_CHECK(list(other, foreign).at(0).id == outsider);
}
// 不能用另一个账户、已过期或已撤销的凭据列出有效会话。
BOOST_FIXTURE_TEST_CASE(invalid_current_cannot_list, Scenario) {
    const SessionCredential expired{ SessionDigest({ 5 }), CredentialMode::Bearer };
    const SessionCredential revoked{ SessionDigest({ 2 }), CredentialMode::Bearer };
    {
        auto tx = store->beginWrite().value();
        BOOST_REQUIRE(tx->sessions().revoke(revoked, owner, now).value());
        BOOST_REQUIRE(tx->commit());
    }
    for (const auto& credential : { foreign, expired, revoked }) {
        auto snap = store->beginRead().value();
        auto& repo = dynamic_cast<SessionManagementReader&>(snap->sessions());
        const auto result = repo.listActive(owner, credential, now);
        BOOST_REQUIRE(!result);
        BOOST_CHECK(result.error().code == ErrorCode::Unauthenticated);
    }
}
}  // namespace anof::testing
