// 核对管理员资源仓储的默认额度、版本与审计约束。

#define BOOST_TEST_MODULE AnofAdminResourceContract
#include <tests/persistence_contract/TestAdminResourceBackend.h>

#include <boost/test/unit_test.hpp>
#include <limits>

namespace anof::testing {
namespace {
template <class T>
T take(Result<T> result) {
    BOOST_REQUIRE(result);
    return std::move(result).value();
}

InstanceSettings read(TestAdminResourceBackend& backend) {
    auto store = backend.connect();
    BOOST_REQUIRE(store);
    auto snapshot = take(store->beginRead());
    auto row = take(snapshot->settings().get());
    BOOST_REQUIRE(row);
    return *row;
}

QuotaDefaults replacement(const InstanceSettings& row) {
    auto change = [](QuotaDelta value) {
        return QuotaDelta{ ByteCount::from(value.bytes.value() == 0 ? 42 : 0).value(),
                           NodeCount::from(value.nodes.value() == 1 ? 9 : 1).value() };
    };
    return take(QuotaDefaults::from(change(row.defaultPrivate), change(row.defaultContribution)));
}

void checkRow(TestAdminResourceBackend& backend, const InstanceSettings& before, const QuotaDefaultsView& expected) {
    auto row = read(backend);
    BOOST_CHECK(row.instanceId == before.instanceId);
    BOOST_CHECK(row.bootstrapOperationId == before.bootstrapOperationId);
    BOOST_CHECK(row.initializedAt == before.initializedAt);
    BOOST_CHECK(row.maxUsers == before.maxUsers);
    auto actual = take(quotaDefaultsView(row));
    BOOST_CHECK(actual.tag == expected.tag);
    BOOST_CHECK(actual.value == expected.value);
}

IdentityEvent event(TestAdminResourceBackend& backend, const InstanceSettings& row) {
    return { RequestId::parse("00000000-0000-4000-8000-000000000123").value(), row.initializedAt,
             QuotaDefaultsChanged{ backend.administrator(), row.instanceId, SettingChange<QuotaDefaults>{ take(quotaDefaultsView(row)).value, replacement(row) } } };
}

void reject(MetadataStore& store, QuotaDefaultsTag tag, const QuotaDefaults& value, ErrorCode error) {
    auto tx = take(store.beginWrite());
    auto result = tx->settings().replaceQuotaDefaults(tag, value);
    BOOST_REQUIRE(!result);
    BOOST_CHECK(result.error().code == error);
}

// 两个连接持同一版本时只能有一个改写默认值。
BOOST_AUTO_TEST_CASE(two_connections_using_one_version_cannot_both_change_defaults) {
    auto backend = makeTestAdminResourceBackend();
    BOOST_REQUIRE(backend);
    const auto row = read(*backend);
    const auto old = take(quotaDefaultsView(row));
    const auto next = replacement(row);
    const auto audit = event(*backend, row);
    const QuotaDefaultsView expected{ { row.instanceId, take(row.revision.add(1)) }, next };
    {
        auto first = backend->connect();
        auto second = backend->connect();
        BOOST_REQUIRE(first && second);
        auto tx = take(first->beginWrite());
        auto result = take(tx->settings().replaceQuotaDefaults(old.tag, next));
        BOOST_REQUIRE(result.changed);
        BOOST_CHECK(result.current.tag == expected.tag);
        BOOST_CHECK(result.current.value == next);
        auto staged = take(tx->settings().get());
        BOOST_REQUIRE(staged);
        BOOST_CHECK(take(quotaDefaultsView(*staged)).value == next);
        BOOST_REQUIRE(tx->identityAudit().append(audit));
        BOOST_REQUIRE(tx->commit());
        tx.reset();

        reject(*second, old.tag, old.value, ErrorCode::PreconditionFailed);
        reject(*second, old.tag, next, ErrorCode::PreconditionFailed);
        auto foreign = expected.tag;
        auto otherId = row.instanceId.toString();
        otherId[0] = otherId[0] == '1' ? '2' : '1';
        foreign.instance = take(InstanceId::parse(otherId));
        reject(*second, foreign, next, ErrorCode::PreconditionFailed);
        tx = take(second->beginWrite());
        auto same = take(tx->settings().replaceQuotaDefaults(expected.tag, next));
        BOOST_CHECK(!same.changed);
        BOOST_CHECK(same.current.tag == expected.tag);
        BOOST_CHECK(same.current.value == next);
        BOOST_REQUIRE(tx->commit());
    }
    checkRow(*backend, row, expected);
    const auto events = backend->quotaDefaultsAudit();
    BOOST_REQUIRE_EQUAL(events.size(), 1U);
    BOOST_CHECK(events.front().requestId == audit.requestId);
    BOOST_CHECK(events.front().occurredAt == audit.occurredAt);
    const auto* action = std::get_if<QuotaDefaultsChanged>(&events.front().action);
    BOOST_REQUIRE(action);
    BOOST_CHECK(action->actor == backend->administrator());
    BOOST_CHECK(action->instance == row.instanceId);
}

// 审计失败和放弃写入在重连后都不留下变更。
BOOST_AUTO_TEST_CASE(audit_failure_and_abandoned_write_both_roll_back_after_reopen) {
    auto backend = makeTestAdminResourceBackend();
    BOOST_REQUIRE(backend);
    const auto row = read(*backend);
    const auto old = take(quotaDefaultsView(row));
    for (bool fail : { false, true }) {
        if (fail) backend->failNextQuotaDefaultsAudit();
        {
            auto store = backend->connect();
            BOOST_REQUIRE(store);
            auto tx = take(store->beginWrite());
            auto result = take(tx->settings().replaceQuotaDefaults(old.tag, replacement(row)));
            BOOST_REQUIRE(result.changed);
            auto appended = tx->identityAudit().append(event(*backend, row));
            BOOST_REQUIRE_EQUAL(appended.hasValue(), !fail);
        }
        checkRow(*backend, row, old);
        BOOST_CHECK(backend->quotaDefaultsAudit().empty());
    }
}

// 离线用户限制与默认配额共用修订号但不相互覆盖。
BOOST_AUTO_TEST_CASE(offline_limit_and_quota_defaults_share_one_revision_but_not_fields) {
    auto backend = makeTestAdminResourceBackend();
    BOOST_REQUIRE(backend);
    const auto row = read(*backend);
    const auto old = take(quotaDefaultsView(row));
    const auto limit = UserLimit::from(row.maxUsers.value() == 10000 ? 9999 : 10000).value();
    BOOST_REQUIRE(backend->setOfflineUserLimit(limit));
    const auto after = read(*backend);
    BOOST_CHECK(after.maxUsers == limit);
    BOOST_CHECK(after.revision == take(row.revision.add(1)));
    const auto fresh = take(quotaDefaultsView(after));
    BOOST_CHECK(fresh.value == old.value);
    const auto next = replacement(row);
    {
        auto store = backend->connect();
        BOOST_REQUIRE(store);
        reject(*store, old.tag, next, ErrorCode::PreconditionFailed);
        auto tx = take(store->beginWrite());
        BOOST_REQUIRE(take(tx->settings().replaceQuotaDefaults(fresh.tag, next)).changed);
        BOOST_REQUIRE(tx->identityAudit().append(event(*backend, row)));
        BOOST_REQUIRE(tx->commit());
    }
    const QuotaDefaultsView expected{ { row.instanceId, take(row.revision.add(2)) }, next };
    checkRow(*backend, after, expected);
    BOOST_REQUIRE(backend->setOfflineUserLimit(row.maxUsers));
    checkRow(*backend, row, { { row.instanceId, take(row.revision.add(3)) }, next });
    BOOST_CHECK_EQUAL(backend->quotaDefaultsAudit().size(), 1U);
}

// 版本耗尽时只接受条件匹配且无变化的请求。
BOOST_AUTO_TEST_CASE(exhausted_revision_permits_only_matching_noop) {
    const auto max = Revision::from(std::numeric_limits<std::int64_t>::max()).value();
    auto backend = makeTestAdminResourceBackend(max);
    BOOST_REQUIRE(backend);
    const auto row = read(*backend);
    BOOST_REQUIRE(row.revision == max);
    const auto old = take(quotaDefaultsView(row));
    {
        auto store = backend->connect();
        BOOST_REQUIRE(store);
        auto tx = take(store->beginWrite());
        auto same = take(tx->settings().replaceQuotaDefaults(old.tag, old.value));
        BOOST_CHECK(!same.changed);
        BOOST_CHECK(same.current.tag == old.tag);
        BOOST_REQUIRE(tx->commit());
        tx.reset();
        reject(*store, old.tag, replacement(row), ErrorCode::IntegrityError);
    }
    checkRow(*backend, row, old);
    BOOST_CHECK(backend->quotaDefaultsAudit().empty());
}
}  // namespace
}  // namespace anof::testing
