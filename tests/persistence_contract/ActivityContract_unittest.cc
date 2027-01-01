// 通过真实后端检查失败记录的版本复核、提交边界、账户隔离和保留期限。
#define BOOST_TEST_MODULE ActivityContract
#include <anof/application/identity/AccountService.h>
#include <anof/application/identity/ActivityService.h>
#include <anof/application/identity/IdentityService.h>
#include <tests/persistence_contract/ActivitySamples.h>
#include <tests/persistence_contract/TestMetadataBackend.h>
#include <tests/support/ActivityFixture.h>

#include <boost/test/unit_test.hpp>
#include <chrono>

namespace anof::testing {
// 验密后的账户变化须放弃记录，未提交的采样也不能在重开连接后出现。
BOOST_AUTO_TEST_CASE(failed_login_is_bound_to_the_original_account_and_transaction) {
    ActivityFixture f;
    auto backend = makeTestMetadataBackend();
    MetadataSeed seed;
    seed.users = { { { f.first, UserRole::Administrator, {} }, true }, { { f.second, UserRole::Member, {} }, true } };
    BOOST_REQUIRE(backend->reset(seed));
    auto store = backend->connect().value();
    FailedLoginSample sample{ f.second, {}, f.request, f.now(), { CredentialMode::Cookie, f.desktop } };
    {
        auto tx = store->beginWrite().value();
        auto& writer = dynamic_cast<FailedLoginRepository&>(tx->identityAudit());
        BOOST_REQUIRE(writer.appendIfCurrent(sample).value());
        // 故意不提交，下一次使用同一请求验证没有残留行。
    }
    {
        auto tx = store->beginWrite().value();
        auto& writer = dynamic_cast<FailedLoginRepository&>(tx->identityAudit());
        auto stale = sample;
        stale.expected.authEpoch = AuthEpoch::from(1).value();
        BOOST_CHECK(!writer.appendIfCurrent(stale).value());
        BOOST_REQUIRE(writer.appendIfCurrent(sample).value());
        BOOST_REQUIRE(tx->commit());
    }
    store.reset();
    store = backend->connect().value();
    auto snapshot = store->beginRead().value();
    auto& reader = dynamic_cast<ActivityReader&>(*snapshot);
    ActivityBinding binding{ f.instance, f.first, ActivityScope::Self, {}, {}, ActivityCategory::Session, ActivityType::LoginFailed, {}, {} };
    ActivityQuery query{ binding, {}, f.now(), {} };
    BOOST_CHECK(reader.securityEvents(query).value().items.empty());
    query.binding.scope = ActivityScope::Member;
    query.binding.target = f.second;
    auto page = reader.securityEvents(query).value();
    BOOST_REQUIRE_EQUAL(page.items.size(), 1U);
    BOOST_CHECK(!page.next);
    const auto& entry = page.items.front();
    BOOST_CHECK(entry.position.at == f.now());
    BOOST_CHECK(entry.type == ActivityType::LoginFailed);
    const auto& login = std::get<LoginDetail>(entry.details);
    BOOST_REQUIRE(login.origin);
    BOOST_CHECK(login.mode == CredentialMode::Cookie);
    BOOST_CHECK(login.origin->source == f.desktop.source);
    BOOST_REQUIRE(login.origin->client.name);
    BOOST_CHECK_EQUAL(login.origin->client.name->value(), "Desktop");
    BOOST_CHECK(login.origin->client.platform == ClientPlatform::Linux);
    query.cutoff += std::chrono::microseconds(1);
    BOOST_CHECK(reader.securityEvents(query).value().items.empty());
}
// 每页使用当前会话、实例和查询条件。管理员查看自己的成员路径也不能复用本人游标。
BOOST_AUTO_TEST_CASE(activity_authorization_cursor_and_retention_are_checked_together) {
    ActivityFixture f;
    auto backend = makeTestMetadataBackend();
    auto seed = sharedTreeSeed(f.first, f.second, f.now());
    RequestContext admin{ { SessionDigest({ 1 }), CredentialMode::Bearer }, f.request };
    RequestContext member{ { SessionDigest({ 2 }), CredentialMode::Bearer }, f.request };
    auto expires = f.now() + std::chrono::hours(24 * 10);
    seed.sessions = { { admin.credential.digest, f.first, {}, expires }, { member.credential.digest, f.second, {}, expires } };
    BOOST_REQUIRE(backend->reset(seed));
    auto store = backend->connect().value();
    auto days = AuditRetentionDays::from(7).value();
    ActivityService service(*store, f, days);
    auto sample = FailedLoginSample{ f.second, {}, f.request, f.now(), { CredentialMode::Bearer, f.desktop } };
    BOOST_REQUIRE(recordFailedLogin(*store, sample));
    BOOST_REQUIRE(recordFailedLogin(*store, sample));
    SecurityEventsCommand q{};
    q.filter.limit = PageSize::from(1).value();
    BOOST_CHECK(service.execute(f.invalid, q).error().code == ErrorCode::Unauthenticated);
    BOOST_CHECK(service.execute(admin, q).value().items.empty());
    BOOST_CHECK(service.execute(member, AuditEventsCommand{}).error().code == ErrorCode::Forbidden);
    BOOST_CHECK(service.execute(member, StorageStatisticsCommand{}).error().code == ErrorCode::Forbidden);
    QueryBudget small;
    small.candidates = 1;
    ActivityService restricted(*store, f, days, small);
    BOOST_CHECK(restricted.execute(member, q).error().code == ErrorCode::QueryLimitExceeded);
    auto first = service.execute(member, q).value();
    BOOST_REQUIRE(first.next);
    q.filter.cursor = first.next;
    auto second = service.execute(member, q).value();
    BOOST_CHECK(!second.next);
    BOOST_REQUIRE_EQUAL(second.items.size(), 1U);
    BOOST_CHECK(service.execute(admin, q).error().code == ErrorCode::InvalidArgument);
    q.target = f.second;
    BOOST_CHECK(service.execute(member, q).error().code == ErrorCode::Forbidden);
    BOOST_CHECK(service.execute(admin, q).error().code == ErrorCode::InvalidArgument);
    q.filter.cursor.reset();
    BOOST_REQUIRE(service.execute(admin, q).value().next);
    q.target = UserId::parse("00000000-0000-4000-8000-000000001111").value();
    BOOST_CHECK(service.execute(member, q).error().code == ErrorCode::Forbidden);
    BOOST_CHECK(service.execute(admin, q).error().code == ErrorCode::NotFound);
    q.target.reset();
    f.instant += std::chrono::hours(24 * 7);
    BOOST_REQUIRE(service.execute(member, q).value().next);
    f.instant += std::chrono::microseconds(1);
    BOOST_CHECK(service.execute(member, q).value().items.empty());
    f.instant -= std::chrono::seconds(1);
    BOOST_REQUIRE(service.execute(member, q).value().next);
    f.instant = expires;
    BOOST_CHECK(service.execute(member, q).error().code == ErrorCode::Unauthenticated);
}
namespace {
/// 仅签发不同摘要的测试会话，测试不经过 HTTP，也不使用真实秘密。
struct Credentials final : IdentityIdGenerator, CredentialIssuer, InviteTokenCodec {
    std::uint8_t serial = 0;
    Result<IssuedSessionToken> issueSession() override {
        return IssuedSessionToken{ SecretToken::session(std::string(43, 'A')).value(), SessionDigest({ ++serial }) };
    }
    Result<IssuedInviteToken> issueInvite() override { return ErrorCode::InternalError; }
    Result<InviteDigest> digest(const InviteTokenText&) override { return ErrorCode::InternalError; }
    Result<UserId> nextUser() override { return ErrorCode::InternalError; }
    Result<SpaceId> nextSpace() override { return ErrorCode::InternalError; }
    Result<NodeId> nextNode() override { return ErrorCode::InternalError; }
    Result<InviteId> nextInvite() override { return ErrorCode::InternalError; }
    Result<InstanceId> nextInstance() override { return ErrorCode::InternalError; }
    Result<OperationId> nextOperation() override { return ErrorCode::InternalError; }
};
}  // namespace
// 同一份来源写入会话与事件，单撤和批撤按真实影响条数区分，旧凭据无法翻页。
BOOST_AUTO_TEST_CASE(issued_origin_and_revocation_facts_match_live_sessions) {
    ActivityFixture f;
    auto backend = makeTestMetadataBackend();
    auto seed = sharedTreeSeed(f.first, f.second, f.now());
    BOOST_REQUIRE(backend->reset(seed));
    auto store = backend->connect().value();
    Credentials credentials;
    IdentityService identity(*store, f, credentials, credentials, credentials, nullptr);
    ActivityService service(*store, f, AuditRetentionDays::from(90).value());
    auto view = store->beginRead().value();
    auto password = view->users().findPasswordById(f.first).value();
    auto login = view->users().find(f.first).value()->login;
    view.reset();
    LoginCommand cmd{ login, PasswordInput::parse("fixture-password-only").value(), CredentialMode::Cookie, f.desktop.source, f.desktop.client };
    for (int i = 0; i < 4; ++i) BOOST_REQUIRE(identity.completeLogin(f.request, cmd, password, true));
    RequestContext ctx{ { SessionDigest({ 1 }), cmd.mode }, f.request };
    auto active = identity.execute(ctx, ListSessionsCommand{}).value();
    BOOST_REQUIRE_EQUAL(active.items.size(), 4U);
    for (auto& item : active.items) {
        BOOST_REQUIRE(item.origin);
        BOOST_CHECK(item.origin->source == cmd.source);
        BOOST_CHECK(item.origin->client.platform == cmd.client.platform);
    }
    auto target = active.items[active.items.front().current ? 1 : 0].id;
    BOOST_REQUIRE(identity.execute(ctx, RevokeSessionCommand{ target }));
    BOOST_REQUIRE(identity.execute(ctx, RevokeOtherSessionsCommand{}));
    BOOST_REQUIRE(identity.execute(ctx, RevokeOtherSessionsCommand{}));
    SecurityEventsCommand q{};
    auto events = service.execute(ctx, q).value();
    BOOST_REQUIRE_EQUAL(events.items.size(), 6U);
    BOOST_CHECK(events.items[0].type == ActivityType::OtherSessionsRevoked);
    BOOST_CHECK_EQUAL(std::get<SessionCount>(events.items[0].details).value(), 2);
    BOOST_CHECK(events.items[1].type == ActivityType::SessionRevoked);
    BOOST_CHECK_EQUAL(std::get<SessionCount>(events.items[1].details).value(), 1);
    auto& detail = std::get<LoginDetail>(events.items[2].details);
    BOOST_REQUIRE(detail.origin && detail.origin->client.name);
    BOOST_CHECK_EQUAL(detail.origin->client.name->value(), "Desktop");
    BOOST_CHECK(detail.mode == cmd.mode);
    BOOST_CHECK(service.execute(ctx, AuditEventsCommand{}).value().items.empty());
    AccountService accounts(*store, f);
    for (auto scope : { QuotaScope{ SpaceQuota{ seed.spaces[1].id } }, QuotaScope{ PublicContributionQuota{ seed.spaces[2].id, f.second } }, QuotaScope{ SpaceQuota{ seed.spaces[2].id } } }) {
        auto before = accounts.execute(ctx, GetQuotaCommand{ scope }).value().quota;
        auto limit = before.state.limit;
        limit.bytes = limit.bytes.add(5).value();
        auto changed = accounts.execute(ctx, SetQuotaLimitCommand{ scope, QuotaCondition{ scope, before.revision }, limit }).value();
        BOOST_REQUIRE(accounts.execute(ctx, SetQuotaLimitCommand{ scope, QuotaCondition{ scope, changed.quota.revision }, limit }));
    }
    auto changes = service.execute(ctx, AuditEventsCommand{}).value();
    BOOST_REQUIRE_EQUAL(changes.items.size(), 3U);
    BOOST_CHECK(!changes.items[0].subjectId);
    BOOST_CHECK(changes.items[1].subjectId == f.second);
    BOOST_CHECK(changes.items[2].subjectId == f.second);
    for (auto& item : changes.items) {
        auto delta = std::get<QuotaChangeDetail>(item.details);
        BOOST_CHECK_EQUAL(delta.after.bytes.value() - delta.before.bytes.value(), 5);
    }
    BOOST_CHECK_EQUAL(service.execute(ctx, SecurityEventsCommand{ {}, f.second }).value().items.size(), 2U);
    q.filter.limit = PageSize::from(1).value();
    q.filter.cursor = service.execute(ctx, q).value().next;
    BOOST_REQUIRE(identity.execute(ctx, LogoutCommand{}));
    BOOST_CHECK(service.execute(ctx, q).error().code == ErrorCode::Unauthenticated);
}
}  // namespace anof::testing
