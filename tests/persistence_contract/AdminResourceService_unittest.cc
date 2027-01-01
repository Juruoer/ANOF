// 通过共享后端检查管理员资源用例的授权与更新行为。

#include <anof/application/identity/AdminResourceService.h>
#include <anof/application/identity/IdentityService.h>
#include <tests/integration/UnknownCommitStore.h>
#include <tests/persistence_contract/TestAdminResourceBackend.h>
#include <tests/support/InviteHistoryFixture.h>

#include <boost/test/unit_test.hpp>
#include <functional>

namespace anof::testing {
namespace {
template <class T>
T checked(Result<T> result) {
    if (!result) BOOST_FAIL("unexpected error " << static_cast<int>(result.error().code));
    return std::move(result).value();
}

template <class T>
void rejected(Result<T> result, ErrorCode expected) {
    BOOST_REQUIRE(!result);
    BOOST_CHECK(result.error().code == expected);
}

struct SessionClock : Clock {
    UtcTime current{ std::chrono::seconds{ 1700000000 } };
    UtcTime expires = current + std::chrono::hours(1);
    mutable int ticksUntilExpiry = 0;
    UtcTime now() const override {
        if (ticksUntilExpiry && --ticksUntilExpiry == 0) return expires;
        return current;
    }
};

// 固定邀请摘要与测试种子配对，在注册打开事务前可控地插入另一个管理员的提交。
struct Registration : IdentityIdGenerator, CredentialIssuer, InviteTokenCodec {
    unsigned next = 0;
    std::function<void()> beforeWrite;
    template <class T>
    Result<T> generate() {
        return T::parse("00000000-0000-4000-8000-00000000000" + std::to_string(++next));
    }
    Result<UserId> nextUser() override { return generate<UserId>(); }
    Result<SpaceId> nextSpace() override { return generate<SpaceId>(); }
    Result<NodeId> nextNode() override { return generate<NodeId>(); }
    Result<InviteId> nextInvite() override { return ErrorCode::InternalError; }
    Result<InstanceId> nextInstance() override { return ErrorCode::InternalError; }
    Result<OperationId> nextOperation() override { return ErrorCode::InternalError; }
    Result<IssuedSessionToken> issueSession() override { return ErrorCode::InternalError; }
    Result<IssuedInviteToken> issueInvite() override { return ErrorCode::InternalError; }
    Result<InviteDigest> digest(const InviteTokenText&) override {
        if (beforeWrite) beforeWrite();
        return InviteSample{}.invitation().digest;
    }
};

struct Scenario {
    std::unique_ptr<TestAdminResourceBackend> backend = makeTestAdminResourceBackend();
    SessionClock clock;
    InstanceTransferLimits limits = checked(InstanceTransferLimits::from({}, {}));
    RequestContext admin = session(backend->administrator(), 1, CredentialMode::Bearer);
    RequestContext session(UserId owner, std::uint8_t key, CredentialMode mode) {
        auto store = backend->connect();
        auto tx = checked(store->beginWrite());
        SessionDigest digest(SessionDigest::Bytes{ key });
        BOOST_REQUIRE(tx->sessions().insert({ digest, owner, AuthEpoch{}, mode, clock.current, clock.expires, LoginOrigin{ AuthenticationSource::ipv4({ 192, 0, 2, 1 }), {} } }));
        BOOST_REQUIRE(tx->commit());
        return { { digest, mode }, InviteSample{}.request };
    }

    template <class C>
    auto run(const RequestContext& ctx, C command) {
        auto store = backend->connect();
        return AdminResourceService(*store, clock, limits).execute(ctx, command);
    }

    SetQuotaDefaults update() {
        auto before = checked(run(admin, GetQuotaDefaults{}));
        auto next = checked(QuotaDefaults::from({ ByteCount{}, checked(NodeCount::from(1)) },
                                                { checked(ByteCount::from(99)), checked(NodeCount::from(5)) }));
        return { before.tag, next };
    }

    QuotaDefaults quotas(UserId user) {
        auto store = backend->connect();
        auto read = checked(store->beginRead());
        auto spaces = checked(read->spaces().listAccessible(user));
        QuotaDelta privateSpace{}, contribution{};
        for (const auto& space : spaces) {
            if (space.kind == SpaceKind::Private)
                privateSpace = checked(read->quotas().get(SpaceQuota{ space.id })).state.limit;
            else
                contribution = checked(read->quotas().get(PublicContributionQuota{ space.id, user })).state.limit;
        }
        return checked(QuotaDefaults::from(privateSpace, contribution));
    }
};

// 新注册读取成对提交的默认值，既有成员额度不变。
BOOST_AUTO_TEST_CASE(registration_observes_committed_pair_and_existing_members_keep_their_limits) {
    Scenario s;
    auto cookie = s.session(s.backend->administrator(), 2, CredentialMode::Cookie);
    auto old = checked(s.run(cookie, GetQuotaDefaults{}));
    auto command = s.update();
    auto original = s.quotas(s.backend->administrator());
    {
        auto store = s.backend->connect();
        auto tx = checked(store->beginWrite());
        auto invite = InviteSample{}.invitation();
        invite.info.createdBy = s.backend->administrator();
        BOOST_REQUIRE(tx->invites().insert(invite));
        BOOST_REQUIRE(tx->commit());
    }
    Registration deps;
    auto registerMember = [&](const char* name) {
        auto store = s.backend->connect();
        IdentityService identity(*store, s.clock, deps, deps, deps, nullptr);
        RegisterCommand input{ checked(LoginName::parse(name)), checked(DisplayName::parse(name)),
                               checked(PasswordInput::parse("fixture-password-only")),
                               checked(InviteTokenText::parse("anof_invite_" + std::string(43, 'A'))),
                               AuthenticationSource::ipv4({ 127, 0, 0, 1 }) };
        auto hash = checked(EncodedPasswordHash::parse("$argon2id$v=19$m=8192,t=1,p=1$AAAAAAAAAAAAAAAAAAAAAA$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", { 8192, 1, 1 }));
        return checked(identity.registerUser(s.admin.requestId, input, std::move(hash))).id;
    };
    auto first = registerMember("member_one");
    deps.beforeWrite = [&] {
        auto saved = checked(s.run(cookie, command));
        BOOST_CHECK(saved.value == command.value);
        BOOST_CHECK(saved.tag.revision == checked(old.tag.revision.add(1)));
        rejected(s.run(s.admin, SetQuotaDefaults{ old.tag, old.value }), ErrorCode::PreconditionFailed);
        rejected(s.run(s.admin, command), ErrorCode::PreconditionFailed);
        auto noop = checked(s.run(s.admin, SetQuotaDefaults{ saved.tag, saved.value }));
        BOOST_CHECK(noop.tag == saved.tag);
    };
    auto second = registerMember("member_two");
    BOOST_CHECK(s.quotas(first) == old.value);
    BOOST_CHECK(s.quotas(second) == command.value);
    BOOST_CHECK(s.quotas(s.backend->administrator()) == original);
    auto member = s.session(first, 3, CredentialMode::Bearer);
    rejected(s.run(member, GetQuotaDefaults{}), ErrorCode::Forbidden);
    rejected(AdminResourceService(*s.backend->connect(), s.clock, s.limits).authorizeRuntime(member), ErrorCode::Forbidden);
    rejected(s.run(member, command), ErrorCode::Forbidden);
    auto events = s.backend->quotaDefaultsAudit();
    BOOST_REQUIRE_EQUAL(events.size(), 1U);
    BOOST_CHECK(events.front().requestId == cookie.requestId);
    BOOST_CHECK(std::get<QuotaDefaultsChanged>(events.front().action).actor == s.backend->administrator());
}

// 复查过期和审计失败时验证回滚，再通过重连核实提交结果。
BOOST_AUTO_TEST_CASE(recheck_expiry_and_audit_failure_roll_back_before_unknown_commit_reopen) {
    Scenario s;
    auto command = s.update();
    auto old = checked(s.run(s.admin, GetQuotaDefaults{}));
    auto invalid = s.admin;
    invalid.credential.mode = CredentialMode::Cookie;
    rejected(AdminResourceService(*s.backend->connect(), s.clock, s.limits).authorizeRuntime(invalid), ErrorCode::Unauthenticated);
    rejected(s.run(invalid, GetQuotaDefaults{}), ErrorCode::Unauthenticated);
    rejected(s.run(invalid, command), ErrorCode::Unauthenticated);
    s.clock.ticksUntilExpiry = 3;
    rejected(s.run(s.admin, command), ErrorCode::Unauthenticated);
    s.clock.ticksUntilExpiry = 2;
    rejected(s.run(s.admin, SetQuotaDefaults{ old.tag, old.value }), ErrorCode::Unauthenticated);
    s.backend->failNextQuotaDefaultsAudit();
    BOOST_REQUIRE(!s.run(s.admin, command));
    auto unchanged = checked(s.run(s.admin, GetQuotaDefaults{}));
    BOOST_CHECK(unchanged.value == old.value && unchanged.tag == old.tag);
    BOOST_CHECK(s.backend->quotaDefaultsAudit().empty());
    {
        UnknownStore store(s.backend->connect());
        AdminResourceService service(store, s.clock, s.limits);
        rejected(service.execute(s.admin, command), ErrorCode::CommitOutcomeUnknown);
    }
    auto saved = checked(s.run(s.admin, GetQuotaDefaults{}));
    BOOST_CHECK(saved.value == command.value);
    BOOST_CHECK_EQUAL(s.backend->quotaDefaultsAudit().size(), 1U);
    BOOST_REQUIRE(s.backend->setOfflineUserLimit(UserLimit::from(9999).value()));
    rejected(s.run(s.admin, SetQuotaDefaults{ saved.tag, saved.value }), ErrorCode::PreconditionFailed);
    BOOST_CHECK(checked(s.run(s.admin, GetQuotaDefaults{})).value == saved.value);
}
}  // namespace
}  // namespace anof::testing
