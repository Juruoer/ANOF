// 覆盖事件过滤、签名载荷、分视角投影和存储计量边界。

#define BOOST_TEST_MODULE ActivityProtocol
#include <anof/transport/http/internal/ActivityHandler.h>
#include <anof/transport/http/internal/CursorJson.h>

#include "HttpTestSupport.h"

using namespace anof;
using namespace anof::http::testing;
namespace wire = anof::http::internal;
using Json = nlohmann::json;

BOOST_AUTO_TEST_CASE(filterMatchesEveryVisibleType) {
    CursorFixture auth;
    std::optional<UserId> related;
    for (auto rule : kActivityRules) {
        const auto query = "category=" + std::string(wire::activityName(rule.category)) +
                           "&type=" + std::string(wire::activityName(rule.type));
        for (auto scope : { ActivityScope::Self, ActivityScope::Member, ActivityScope::Admin }) {
            auto filter = wire::activityFilter(query, scope, related, auth);
            BOOST_CHECK_EQUAL(bool(filter), scope == ActivityScope::Admin ? rule.administrative : rule.personal);
            if (filter) BOOST_CHECK(filter.value().type == rule.type && filter.value().category == rule.category);
        }
    }
    BOOST_CHECK(wire::activityFilter("from=0001-01-01T00:00:00.000000Z&to=9999-12-31T23:59:59.999999Z&limit=200",
                                     ActivityScope::Self, related, auth));
    BOOST_CHECK(wire::activityFilter("from=2000-02-29T23:59:59.999999Z", ActivityScope::Self, related, auth));
    BOOST_CHECK(!wire::activityFilter("from=1900-02-29T23:59:59.999999Z", ActivityScope::Self, related, auth));
}

BOOST_AUTO_TEST_CASE(signedCursorStillRequiresCanonicalFields) {
    anof::testing::ActivityFixture a;
    CursorFixture auth;
    ActivityBinding binding{ a.instance, a.first, ActivityScope::Admin, {}, a.second, ActivityCategory::Account, ActivityType::UserEnabled, {}, {}, PageSize::from(1).value() };
    ActivityCursor cursor{ binding, { a.instant, ActivitySource::Identity, ActivitySequence::from(7).value() } };
    auto token = wire::activityToken(cursor, auth);
    BOOST_REQUIRE(token);
    std::optional<UserId> related;
    auto read = [&](const std::string& value) {
        return wire::activityFilter("cursor=" + value, ActivityScope::Admin, related, auth);
    };
    auto parsed = read(token.value());
    BOOST_REQUIRE(parsed && parsed.value().cursor);
    BOOST_CHECK(parsed.value().cursor->matches(binding));
    auto original = Json::parse(auth.tags.begin()->first);
    const Json invalid{ { "v", 2 }, { "scope", "self" }, { "sequence", "01" }, { "at", "yesterday" }, { "target", a.first.toString() }, { "category", "session" }, { "source", 6 }, { "limit", 1.5 }, { "type", "login_failed" }, { "unexpected", nullptr } };
    for (auto i = invalid.begin(); i != invalid.end(); ++i) {
        auto changed = original;
        changed[i.key()] = i.value();
        auto signedValue = wire::signCursor(changed, auth);
        BOOST_REQUIRE(signedValue);
        BOOST_CHECK_MESSAGE(!read(signedValue.value()), i.key());
    }
    auth.error = ErrorCode::InternalError;
    BOOST_CHECK(!wire::activityToken(cursor, auth));
    BOOST_CHECK(read(token.value()).error().code == ErrorCode::InternalError);
}

BOOST_AUTO_TEST_CASE(eventProjectionChecksOrderAndPreservesInheritedRates) {
    anof::testing::ActivityFixture a;
    CursorFixture auth;
    ActivityPosition identity{ a.instant, ActivitySource::Identity, {} };
    ActivityPosition policy{ a.instant, ActivitySource::Policy, {} };
    SecurityEventPage page{ { { identity, ActivityType::OtherSessionsRevoked, SessionCount::from(3).value() },
                              { policy, ActivityType::RatesChanged, RateChangeDetail{ {}, { TransferRate::from(0).value(), {} } } } },
                            {} };
    auto encode = [&] { return wire::securityResponse(page, {}, a.request, auth); };
    auto result = encode();
    BOOST_REQUIRE(result);
    auto items = Json::parse(result.value().body).at("items");
    BOOST_CHECK(items[0]["details"]["count"] == 3);
    BOOST_CHECK(items[1]["details"]["before"]["upload"].is_null());
    BOOST_CHECK(items[1]["details"]["after"]["upload"] == "0");
    std::swap(page.items[0], page.items[1]);
    BOOST_CHECK(!encode());
    page.items.resize(1);
    page.items[0].details = SessionCount::from(1).value();
    BOOST_CHECK(!encode());
    AdminAuditPage audit{ { { { a.instant, ActivitySource::Maintenance, {} }, ActivityType::PlanCompleted, ActivityActor::LocalOperator, {}, {}, RepairOutcome::Unknown } }, {} };
    auto response = wire::auditResponse(audit, {}, a.request, auth);
    BOOST_REQUIRE(response);
    BOOST_CHECK(Json::parse(response.value().body)["items"][0]["details"] == Json({ { "outcome", "unknown" } }));
    audit.items[0].actorId = a.first;
    BOOST_CHECK(!wire::auditResponse(audit, {}, a.request, auth));
}

BOOST_AUTO_TEST_CASE(sharedEncryptedContentAndUploadUseDistinctAccounting) {
    anof::testing::ActivityFixture a;
    auto bytes = [](int n) { return ByteCount::from(n).value(); };
    auto nodes = [](int n) { return NodeCount::from(n).value(); };
    StorageComposition value{};
    value.sampledAt = a.instant;
    value.live = { nodes(3), nodes(1), bytes(65538) };
    value.trash = { nodes(2), nodes(2), bytes(65538) };
    value.content = { nodes(3), nodes(1), bytes(65538), bytes(688), bytes(96) };
    value.uploads = { nodes(1), bytes(4), bytes(6) };
    value.ledger.retained = bytes(66322);
    value.ledger.reserved = bytes(299);
    auto result = wire::statisticsResponse(value, a.request);
    BOOST_REQUIRE(result);
    auto body = Json::parse(result.value().body);
    BOOST_CHECK_EQUAL(body.size(), 19U);
    BOOST_CHECK(body["extra_references"] == "2" && body["saved_bytes"] == "65538");
    BOOST_CHECK(body["envelope_bytes"] == "688" && body["index_bytes"] == "96");
    BOOST_CHECK(body["reserved_bytes"] == "299" && body["confirmed_upload_bytes"] == "4" && body["unwritten_bytes"] == "6");
    value.ledger.retained = bytes(66321);
    BOOST_CHECK(!wire::statisticsResponse(value, a.request));
}
