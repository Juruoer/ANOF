// 验证注册、会话和邀请在真实持久化事务中的可见结果。

#include <anof/application/browse/BrowseService.h>
#define BOOST_TEST_MODULE IdentityServiceIntegration
#include <anof/application/drive/CreateDirectory.h>
#include <anof/application/identity/IdentityService.h>
#include <anof/infrastructure/crypto/SodiumSessionTokenCodec.h>
#include <anof/runtime/InstanceIdentity.h>
#include <tests/integration/InitializedInstance.h>
#include <tests/support/InviteHistoryFixture.h>
#include <unistd.h>

#include <algorithm>
#include <boost/test/unit_test.hpp>
using namespace anof;
using namespace anof::runtime;
namespace {
RequestId request() { return RequestId::parse("12345678-1234-4234-8234-123456789abc").value(); }
AuthenticationSource source() { return AuthenticationSource::ipv4({ 127, 0, 0, 1 }); }
LoginCommand loginCommand(std::string name = "administrator") {
    return { LoginName::parse(name).value(), PasswordInput::parse("fixture-password-only").value(), CredentialMode::Bearer, source() };
}

/// 把真实事务的提交结果替换为未知，检查用例是否误发凭据。
struct UnknownTransaction final : MetadataTransaction {
    std::unique_ptr<MetadataTransaction> inner;
    explicit UnknownTransaction(std::unique_ptr<MetadataTransaction> value) : inner(std::move(value)) {}
    AuthorizationReader& authorization() override { return inner->authorization(); }
    UserRepository& users() override { return inner->users(); }
    SessionRepository& sessions() override { return inner->sessions(); }
    InviteRepository& invites() override { return inner->invites(); }
    SpaceRepository& spaces() override { return inner->spaces(); }
    NodeRepository& nodes() override { return inner->nodes(); }
    QuotaRepository& quotas() override { return inner->quotas(); }
    SettingsRepository& settings() override { return inner->settings(); }
    AuditRepository& directoryAudit() override { return inner->directoryAudit(); }
    IdentityAuditRepository& identityAudit() override { return inner->identityAudit(); }
    NodeAccountingRepository& nodeAccounting() override { return inner->nodeAccounting(); }
    Result<void> commit() override {
        auto result = inner->commit();
        return result ? Result<void>{ ErrorCode::CommitOutcomeUnknown } : result;
    }
};
struct UnknownStore final : MetadataStore {
    MetadataStore& inner;
    explicit UnknownStore(MetadataStore& value) : inner(value) {}
    Result<std::unique_ptr<MetadataReadSnapshot>> beginRead() override { return inner.beginRead(); }
    Result<std::unique_ptr<MetadataTransaction>> beginWrite() override {
        auto result = inner.beginWrite();
        if (!result) return result.error();
        return std::unique_ptr<MetadataTransaction>(new UnknownTransaction(std::move(result).value()));
    }
};
struct Fixture {
    BrowseService browse() { return { dynamic_cast<BrowseMetadataStore&>(*resources->metadata), *resources->clock, *resources->nodeIds }; }
    std::filesystem::path root;
    std::unique_ptr<InstanceLease> lease;
    std::optional<MetadataWorkerResources> resources;
    std::optional<PasswordWorkerResources> password;
    std::unique_ptr<IdentityService> service;
    Fixture() {
        char pattern[] = "/tmp/anof-identity-service-XXXXXX";
        auto* path = ::mkdtemp(pattern);
        BOOST_REQUIRE(path);
        root = path;
        BOOST_REQUIRE(anof::testing::initializeTestInstance(root));
        auto locked = anof::testing::acquireTestLease(root);
        BOOST_REQUIRE(locked);
        lease = std::move(locked).value();
        auto opened = makeInstanceMetadataResources(*lease);
        BOOST_REQUIRE(opened);
        resources.emplace(std::move(opened).value());
        auto crypto = makeInstancePasswordResources();
        BOOST_REQUIRE(crypto);
        password.emplace(std::move(crypto).value());
        service = std::make_unique<IdentityService>(*resources->metadata, *resources->clock, *resources->identity->ids,
                                                    *resources->identity->issuer, *resources->identity->invites, resources->identity->protection.get());
    }
    ~Fixture() {
        service.reset();
        resources.reset();
        password.reset();
        std::error_code ec;
        lease.reset();
        std::filesystem::remove_all(root, ec);
    }
    LoginResult login(std::string name = "administrator") {
        auto command = loginCommand(name);
        auto snapshot = service->prepareLogin(command.login);
        BOOST_REQUIRE(snapshot && snapshot.value());
        auto verified = password->hasher->verify(command.password, snapshot.value()->encodedHash);
        BOOST_REQUIRE(verified && verified.value());
        auto result = service->completeLogin(request(), command, snapshot.value(), verified.value());
        BOOST_REQUIRE(result);
        return std::move(result).value();
    }
    RequestContext context(const LoginResult& login) {
        auto codec = infrastructure::crypto::makeSodiumSessionTokenCodec();
        BOOST_REQUIRE(codec);
        auto digest = codec.value()->digestBearer(login.accessToken.view());
        BOOST_REQUIRE(digest);
        return { { digest.value(), CredentialMode::Bearer }, request() };
    }
    CreatedInvite invite(const RequestContext& admin, int uses = 3) {
        auto result = service->execute(admin, CreateInviteCommand{ InviteUseLimit::from(uses).value(), InviteLifetimeSeconds::from(3600).value() });
        BOOST_REQUIRE(result);
        return std::move(result).value();
    }
    Result<UserProfile> registerUser(std::string name, const CreatedInvite& invite) {
        RegisterCommand command{ LoginName::parse(name).value(), DisplayName::parse(name).value(),
                                 PasswordInput::parse("fixture-password-only").value(), InviteTokenText::parse(invite.token.view()).value(), source() };
        auto hash = password->hasher->hash(command.password);
        BOOST_REQUIRE(hash);
        return service->registerUser(request(), command, std::move(hash).value());
    }
};
}  // namespace

// 从注册到退出验证可见范围和分页。
BOOST_AUTO_TEST_CASE(registration_visibility_paging_and_logout) {
    Fixture f;
    auto admin = f.login();
    auto adminContext = f.context(admin);
    auto invite = f.invite(adminContext);
    auto member = f.registerUser("member_one", invite);
    BOOST_REQUIRE(member);
    BOOST_CHECK(member.value().role == UserRole::Member);
    auto login = f.login("member_one");
    auto context = f.context(login);
    auto me = f.service->execute(context, GetMeCommand{});
    BOOST_REQUIRE(me);
    BOOST_CHECK(me.value().user.id == member.value().id);
    auto spaces = f.service->execute(context, ListSpacesCommand{});
    BOOST_REQUIRE(spaces);
    BOOST_REQUIRE_EQUAL(spaces.value().size(), 2);
    auto own = spaces.value().front();
    for (const auto& space : spaces.value()) {
        if (space.space.kind == SpaceKind::Private)
            own = space;
        else {
            BOOST_REQUIRE(space.myContribution);
            BOOST_CHECK_EQUAL(space.myContribution->state.used.nodes.value(), 0);
        }
    }
    BOOST_CHECK_EQUAL(own.quota.state.used.nodes.value(), 1);
    auto hidden = f.service->execute(adminContext, GetNodeCommand{ own.space.rootNodeId });
    BOOST_REQUIRE(!hidden);
    BOOST_CHECK(hidden.error().code == ErrorCode::NotFound);
    auto denied = f.browse().execute(context, BrowseInvitesCommand{ kInviteOrder, PageSize::from(10).value(), {} });
    BOOST_REQUIRE(!denied);
    BOOST_CHECK(denied.error().code == ErrorCode::Forbidden);
    CreateDirectory mkdir(*f.resources->metadata, *f.resources->clock, *f.resources->nodeIds);
    BOOST_REQUIRE(mkdir.execute(context, { own.space.id, own.space.rootNodeId, "alpha" }));
    BOOST_REQUIRE(mkdir.execute(context, { own.space.id, own.space.rootNodeId, "beta" }));
    auto page = f.browse().execute(context, BrowseChildrenCommand{ { kNodeOrder, PageSize::from(1).value(), {} }, own.space.rootNodeId });
    BOOST_REQUIRE(page);
    BOOST_REQUIRE_EQUAL(page.value().items.size(), 1);
    BOOST_REQUIRE(page.value().next);
    auto next = f.browse().execute(context, BrowseChildrenCommand{ { kNodeOrder, PageSize::from(1).value(), page.value().next }, own.space.rootNodeId });
    BOOST_REQUIRE(next);
    BOOST_REQUIRE_EQUAL(next.value().items.size(), 1);
    BOOST_CHECK(page.value().items[0].metadata.id != next.value().items[0].metadata.id);
    page.value().next->binding.user = admin.user.id;
    auto wrongBinding = f.browse().execute(context, BrowseChildrenCommand{ { kNodeOrder, PageSize::from(1).value(), page.value().next }, own.space.rootNodeId });
    BOOST_REQUIRE(!wrongBinding);
    BOOST_CHECK(wrongBinding.error().code == ErrorCode::InvalidArgument);
    BOOST_REQUIRE(f.service->execute(context, LogoutCommand{}));
    BOOST_CHECK(!f.service->execute(context, GetMeCommand{}));
    BOOST_CHECK(!f.service->execute(context, LogoutCommand{}));
}

// 注册重名须回滚邀请消耗，撤销后不能再注册。
BOOST_AUTO_TEST_CASE(duplicate_registration_rolls_back_invite_consumption_and_revoke_is_effective) {
    Fixture f;
    auto login = f.login();
    auto context = f.context(login);
    auto invite = f.invite(context, 1);
    auto duplicate = f.registerUser("administrator", invite);
    BOOST_REQUIRE(!duplicate);
    BOOST_CHECK(duplicate.error().code == ErrorCode::LoginConflict);
    BOOST_REQUIRE(f.registerUser("member_two", invite));
    auto exhausted = f.registerUser("member_three", invite);
    BOOST_REQUIRE(!exhausted);
    BOOST_CHECK(exhausted.error().code == ErrorCode::InviteUnavailable);
    auto other = f.invite(context);
    BOOST_REQUIRE(f.service->execute(context, RevokeInviteCommand{ other.invite.id }));
    BOOST_REQUIRE(f.service->execute(context, RevokeInviteCommand{ other.invite.id }));
    auto revoked = f.registerUser("member_four", other);
    BOOST_REQUIRE(!revoked);
    BOOST_CHECK(revoked.error().code == ErrorCode::InviteUnavailable);
    auto list = f.browse().execute(context, BrowseInvitesCommand{ kInviteOrder, PageSize::from(1).value(), {} });
    BOOST_REQUIRE(list && list.value().page.next);
    auto second = f.browse().execute(context, BrowseInvitesCommand{ kInviteOrder, PageSize::from(1).value(), list.value().page.next });
    BOOST_REQUIRE(second);
    BOOST_CHECK_EQUAL(second.value().page.items.size(), 1);
}

// 签发会话前复核密码快照和会话上限。
BOOST_AUTO_TEST_CASE(password_snapshot_rechecked_and_session_cap_enforced) {
    Fixture f;
    auto command = loginCommand();
    auto snapshot = f.service->prepareLogin(command.login);
    BOOST_REQUIRE(snapshot && snapshot.value());
    // 读快照已经关闭，允许独立写事务；修改 revision 后旧的密码结果不能签发 Session。
    auto tx = f.resources->metadata->beginWrite();
    BOOST_REQUIRE(tx);
    auto changed = tx.value()->users().setDisplayName(snapshot.value()->userId, snapshot.value()->userRevision,
                                                      DisplayName::parse("Changed administrator").value(), f.resources->clock->now());
    BOOST_REQUIRE(changed);
    BOOST_REQUIRE(tx.value()->commit());
    tx.value().reset();
    auto stale = f.service->completeLogin(request(), command, snapshot.value(), true);
    BOOST_REQUIRE(!stale);
    BOOST_CHECK(stale.error().code == ErrorCode::InvalidCredentials);
    snapshot = f.service->prepareLogin(command.login);
    BOOST_REQUIRE(snapshot);
    for (int i = 0; i < 32; ++i) {
        command.mode = i % 2 ? CredentialMode::Cookie : CredentialMode::Bearer;
        BOOST_REQUIRE(f.service->completeLogin(request(), command, snapshot.value(), true));
    }
    auto capped = f.service->completeLogin(request(), command, snapshot.value(), true);
    BOOST_REQUIRE(!capped);
    BOOST_CHECK(capped.error().code == ErrorCode::SessionLimitReached);
    BOOST_REQUIRE(f.service->cleanupSessions());
    auto absent = f.service->prepareLogin(LoginName::parse("missing_user").value());
    BOOST_REQUIRE(absent && !absent.value());
    auto unknown = f.service->completeLogin(request(), command, absent.value(), true);
    BOOST_REQUIRE(!unknown);
    BOOST_CHECK(unknown.error().code == ErrorCode::InvalidCredentials);
}

// 提交结果不明时不交付凭据也不重试。
BOOST_AUTO_TEST_CASE(uncertain_commit_returns_no_secrets_and_does_not_retry) {
    Fixture f;
    auto login = f.login();
    auto context = f.context(login);
    UnknownStore store(*f.resources->metadata);
    IdentityService service(store, *f.resources->clock, *f.resources->identity->ids,
                            *f.resources->identity->issuer, *f.resources->identity->invites, f.resources->identity->protection.get());
    auto cmd = loginCommand();
    auto snapshot = service.prepareLogin(cmd.login);
    BOOST_REQUIRE(snapshot);
    for (const auto mode : { CredentialMode::Bearer, CredentialMode::Cookie }) {
        cmd.mode = mode;
        auto issued = service.completeLogin(request(), cmd, snapshot.value(), true);
        BOOST_REQUIRE(!issued);
        BOOST_CHECK(issued.error().code == ErrorCode::CommitOutcomeUnknown);
    }
    auto invitation = service.execute(context, CreateInviteCommand{ InviteUseLimit::from(1).value(), InviteLifetimeSeconds::from(3600).value() });
    BOOST_REQUIRE(!invitation);
    BOOST_CHECK(invitation.error().code == ErrorCode::CommitOutcomeUnknown);
    auto read = f.resources->metadata->beginRead();
    BOOST_REQUIRE(read);
    auto sessions = read.value()->sessions().countActive(login.user.id, f.resources->clock->now());
    BOOST_REQUIRE(sessions);
    BOOST_CHECK_EQUAL(sessions.value().value(), 3);
    read.value().reset();
    auto invites = f.browse().execute(context, BrowseInvitesCommand{ kInviteOrder, PageSize::from(200).value(), {} });
    BOOST_REQUIRE(invites);
    BOOST_CHECK_EQUAL(invites.value().page.items.size(), 1);
}

// 改密或禁用后先前取得的验密快照失效。
BOOST_AUTO_TEST_CASE(password_change_and_disable_invalidate_verification_snapshot) {
    Fixture f;
    auto login = f.login();
    auto context = f.context(login);
    auto invite = f.invite(context);
    auto member = f.registerUser("mutable_member", invite);
    BOOST_REQUIRE(member);
    auto command = loginCommand("mutable_member");
    auto snapshot = f.service->prepareLogin(command.login);
    BOOST_REQUIRE(snapshot && snapshot.value());
    auto hash = f.password->hasher->hash(command.password);
    BOOST_REQUIRE(hash);
    {
        auto tx = f.resources->metadata->beginWrite();
        BOOST_REQUIRE(tx);
        auto changed = tx.value()->users().replacePassword(member.value().id,
                                                           { snapshot.value()->passwordVersion, snapshot.value()->authEpoch, snapshot.value()->userRevision },
                                                           hash.value(), f.resources->clock->now());
        BOOST_REQUIRE(changed);
        BOOST_REQUIRE(tx.value()->commit());
    }
    auto stale = f.service->completeLogin(request(), command, snapshot.value(), true);
    BOOST_REQUIRE(!stale);
    BOOST_CHECK(stale.error().code == ErrorCode::InvalidCredentials);
    snapshot = f.service->prepareLogin(command.login);
    BOOST_REQUIRE(snapshot && snapshot.value());
    {
        auto tx = f.resources->metadata->beginWrite();
        BOOST_REQUIRE(tx);
        BOOST_REQUIRE(tx.value()->users().setEnabled(member.value().id, snapshot.value()->userRevision, false, f.resources->clock->now()));
        BOOST_REQUIRE(tx.value()->commit());
    }
    auto disabled = f.service->completeLogin(request(), command, snapshot.value(), true);
    BOOST_REQUIRE(!disabled);
    BOOST_CHECK(disabled.error().code == ErrorCode::InvalidCredentials);
    auto stable = f.service->prepareLogin(command.login);
    BOOST_REQUIRE(stable && stable.value() && !stable.value()->enabled);
    for (auto mode : { CredentialMode::Bearer, CredentialMode::Cookie }) {
        command.mode = mode;
        for (bool correct : { false, true }) {
            auto rejected = f.service->completeLogin(request(), command, stable.value(), correct);
            BOOST_REQUIRE(!rejected);
            BOOST_CHECK(rejected.error().code == (correct ? ErrorCode::AccountDisabled : ErrorCode::InvalidCredentials));
        }
    }
    auto read = f.resources->metadata->beginRead();
    BOOST_REQUIRE(read);
    auto count = read.value()->sessions().countActive(member.value().id, f.resources->clock->now());
    BOOST_REQUIRE(count);
    BOOST_CHECK_EQUAL(count.value().value(), 0);
}

// 翻页能看到页间提交的变化且必须重新验证会话。
BOOST_AUTO_TEST_CASE(child_cursor_observes_between_page_commits_and_rechecks_session) {
    Fixture f;
    auto login = f.login();
    const auto context = f.context(login);
    auto spaces = f.service->execute(context, ListSpacesCommand{});
    BOOST_REQUIRE(spaces);
    const auto found = std::find_if(spaces.value().begin(), spaces.value().end(),
                                    [](const auto& value) { return value.space.kind == SpaceKind::Private; });
    BOOST_REQUIRE(found != spaces.value().end());
    const auto own = *found;
    // 独立连接在两次读取之间提交，续页不持有上一页的快照。
    auto other = makeInstanceMetadataResources(f.root / ".anof/metadata.sqlite3");
    BOOST_REQUIRE(other);
    CreateDirectory mkdir(*other.value().metadata, *other.value().clock, *other.value().nodeIds);
    BOOST_REQUIRE(mkdir.execute(context, { own.space.id, own.space.rootNodeId, "bravo" }));
    BOOST_REQUIRE(mkdir.execute(context, { own.space.id, own.space.rootNodeId, "delta" }));
    auto first = f.browse().execute(context, BrowseChildrenCommand{ { kNodeOrder, PageSize::from(1).value(), {} }, own.space.rootNodeId });
    BOOST_REQUIRE(first && first.value().next);
    BOOST_REQUIRE_EQUAL(first.value().items.size(), 1);
    BOOST_CHECK_EQUAL(first.value().items.front().metadata.name, "bravo");
    BOOST_REQUIRE(mkdir.execute(context, { own.space.id, own.space.rootNodeId, "alpha" }));
    BOOST_REQUIRE(mkdir.execute(context, { own.space.id, own.space.rootNodeId, "charlie" }));
    auto next = f.browse().execute(context, BrowseChildrenCommand{ { kNodeOrder, PageSize::from(1).value(), first.value().next }, own.space.rootNodeId });
    BOOST_REQUIRE(next && next.value().next);
    BOOST_REQUIRE_EQUAL(next.value().items.size(), 1);
    BOOST_CHECK_EQUAL(next.value().items.front().metadata.name, "charlie");
    auto last = f.browse().execute(context, BrowseChildrenCommand{ { kNodeOrder, PageSize::from(1).value(), next.value().next }, own.space.rootNodeId });
    BOOST_REQUIRE(last);
    BOOST_REQUIRE_EQUAL(last.value().items.size(), 1);
    BOOST_CHECK_EQUAL(last.value().items.front().metadata.name, "delta");
    BOOST_CHECK(!last.value().next);
    BOOST_REQUIRE(f.service->execute(context, LogoutCommand{}));
    auto revoked = f.browse().execute(context, BrowseChildrenCommand{ { kNodeOrder, PageSize::from(1).value(), first.value().next }, own.space.rootNodeId });
    BOOST_REQUIRE(!revoked);
    BOOST_CHECK(revoked.error().code == ErrorCode::Unauthenticated);
}

// Cookie 会话不能跨认证方式使用，当前用户查询须返回实例身份。
BOOST_AUTO_TEST_CASE(cookie_sessions_are_mode_bound_and_me_reads_instance_identity) {
    Fixture f;
    auto bearer = f.login();
    auto command = loginCommand();
    command.mode = CredentialMode::Cookie;
    auto snapshot = f.service->prepareLogin(command.login);
    BOOST_REQUIRE(snapshot && snapshot.value());
    auto cookie = f.service->completeLogin(request(), command, snapshot.value(), true);
    BOOST_REQUIRE(cookie);
    auto context = f.context(cookie.value());
    auto mismatched = f.service->execute(context, GetMeCommand{});
    BOOST_REQUIRE(!mismatched);
    BOOST_CHECK(mismatched.error().code == ErrorCode::Unauthenticated);
    context.credential.mode = CredentialMode::Cookie;
    auto me = f.service->execute(context, GetMeCommand{});
    BOOST_REQUIRE(me);
    BOOST_CHECK(me.value().user.id == bearer.user.id);
    {
        auto read = f.resources->metadata->beginRead();
        BOOST_REQUIRE(read);
        auto settings = read.value()->settings().get();
        BOOST_REQUIRE(settings && settings.value());
        BOOST_CHECK(me.value().instanceId == settings.value()->instanceId);
    }
    auto wrongCookie = f.context(bearer);
    wrongCookie.credential.mode = CredentialMode::Cookie;
    BOOST_CHECK(!f.service->execute(wrongCookie, GetMeCommand{}));
    BOOST_REQUIRE(f.service->execute(context, LogoutCommand{}));
    BOOST_CHECK(!f.service->execute(context, GetMeCommand{}));
    BOOST_REQUIRE(f.service->execute(f.context(bearer), GetMeCommand{}));
}

// 解密后重查查看权限以及邀请是否仍为同一条可见记录。
BOOST_AUTO_TEST_CASE(invite_reveal_checks_current_authority_and_same_visible_record_after_decryption) {
    Fixture f;
    auto login = f.login();
    auto actor = f.context(login);
    auto created = f.invite(actor);
    auto id = created.invite.id;
    auto& r = *f.resources;
    auto& real = *r.identity->protection;
    anof::testing::InviteProtectionFixture gate;
    gate.owner = real.instance();
    gate.fingerprint = real.keyId();
    IdentityService service(*r.metadata, *r.clock, *r.identity->ids, *r.identity->issuer, *r.identity->invites, &gate);

    auto revealDuring = [&](auto action) {
        gate.onOpen = [&](InviteId target, const SealedInvite& sealed, const InviteDigest& digest) {
            auto token = real.open(target, sealed, digest);
            BOOST_REQUIRE(token);
            // 在同一连接执行其他事务，若仍持有首个快照则失败。
            action();
            return token;
        };
        auto result = service.execute(actor, RevealInviteCommand{ id });
        gate.onOpen = {};
        return result;
    };
    auto revoked = revealDuring([&] { BOOST_REQUIRE(f.service->execute(actor, RevokeInviteCommand{ id })); });
    BOOST_REQUIRE(revoked && revoked.value().invite.revokedAt);
    BOOST_CHECK(revoked.value().token.view() == created.token.view());
    auto hidden = revealDuring([&] { BOOST_REQUIRE(f.service->execute(actor, DeleteInviteCommand{ id })); });
    BOOST_REQUIRE(!hidden);
    BOOST_CHECK(hidden.error().code == ErrorCode::NotFound);
    auto second = f.invite(actor);
    id = second.invite.id;
    auto expired = revealDuring([&] { BOOST_REQUIRE(f.service->execute(actor, LogoutCommand{})); });
    BOOST_REQUIRE(!expired);
    BOOST_CHECK(expired.error().code == ErrorCode::Unauthenticated);
}

// 回看或删除邀请的提交结果不明时不得报告成功。
BOOST_AUTO_TEST_CASE(invite_disclosure_and_deletion_do_not_claim_success_after_uncertain_commit) {
    Fixture f;
    auto login = f.login();
    auto actor = f.context(login);
    auto created = f.invite(actor, 1);
    auto id = created.invite.id;
    BOOST_REQUIRE(f.registerUser("last_use", created));
    auto& r = *f.resources;
    UnknownStore store(*r.metadata);
    IdentityService uncertain(store, *r.clock, *r.identity->ids, *r.identity->issuer, *r.identity->invites,
                              r.identity->protection.get());
    auto reveal = uncertain.execute(actor, RevealInviteCommand{ id });
    BOOST_REQUIRE(!reveal);
    BOOST_CHECK(reveal.error().code == ErrorCode::CommitOutcomeUnknown);
    auto erased = uncertain.execute(actor, DeleteInviteCommand{ id });
    BOOST_REQUIRE(!erased);
    BOOST_CHECK(erased.error().code == ErrorCode::CommitOutcomeUnknown);
    auto repeated = f.service->execute(actor, DeleteInviteCommand{ id });
    BOOST_REQUIRE(!repeated && repeated.error().code == ErrorCode::NotFound);
    auto hidden = f.service->execute(actor, RevealInviteCommand{ id });
    BOOST_REQUIRE(!hidden);
    BOOST_CHECK(hidden.error().code == ErrorCode::NotFound);
}

// 到期仍可回看，删除后回拨时钟不会恢复凭据。
BOOST_AUTO_TEST_CASE(expired_invitation_can_be_revealed_until_deleted) {
    Fixture f;
    auto login = f.login();
    auto ctx = f.context(login);
    auto created = f.invite(ctx);
    auto id = created.invite.id;
    auto& r = *f.resources;
    anof::testing::InviteClock clock;
    IdentityService service(*r.metadata, clock, *r.identity->ids, *r.identity->issuer, *r.identity->invites,
                            r.identity->protection.get());
    clock.time = created.invite.expiresAt;
    auto expired = service.execute(ctx, RevealInviteCommand{ id });
    BOOST_REQUIRE(expired);
    BOOST_CHECK(expired.value().token.view() == created.token.view());
    auto hidden = service.execute(ctx, DeleteInviteCommand{ id });
    BOOST_REQUIRE(hidden);
    clock.time = created.invite.createdAt;
    auto repeated = service.execute(ctx, DeleteInviteCommand{ id });
    BOOST_REQUIRE(!repeated && repeated.error().code == ErrorCode::NotFound);
    auto lost = service.execute(ctx, RevealInviteCommand{ id });
    BOOST_REQUIRE(!lost);
    BOOST_CHECK(lost.error().code == ErrorCode::NotFound);
    auto registration = f.registerUser("hidden_member", created);
    BOOST_REQUIRE(!registration);
    BOOST_CHECK(registration.error().code == ErrorCode::InviteUnavailable);
}

// 下调签发上限不改变旧会话或其期限，清理只能移除已失效行。
BOOST_AUTO_TEST_CASE(lower_limit_keeps_existing_sessions) {
    Fixture f;
    const auto first = f.login();
    auto ctx = f.context(first);
    f.login();
    auto& r = *f.resources;
    IdentityService limited(*r.metadata, *r.clock, *r.identity->ids, *r.identity->issuer, *r.identity->invites,
                            r.identity->protection.get(), { SessionLifetimeDays::from(1).value(), ActiveSessionLimit::from(1).value() });
    BOOST_REQUIRE(limited.cleanupSessions());
    auto list = limited.execute(ctx, ListSessionsCommand{}).value();
    BOOST_CHECK_EQUAL(list.maxActiveSessions.value(), 1);
    BOOST_REQUIRE_EQUAL(list.items.size(), 2);
    for (const auto& row : list.items) BOOST_CHECK(row.expiresAt - row.createdAt == std::chrono::hours(168));
    auto login = loginCommand();
    auto snapshot = limited.prepareLogin(login.login).value();
    auto failed = limited.completeLogin(request(), login, snapshot, true);
    BOOST_CHECK(!failed && failed.error().code == ErrorCode::SessionLimitReached);
}
