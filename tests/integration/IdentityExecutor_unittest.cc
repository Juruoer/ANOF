// 控制口令计算和元数据阶段，验证身份任务的取消与资源回收。

#include <tests/support/EventLoopWait.h>
#define BOOST_TEST_MODULE IdentityExecutorIntegration
#include <anof/infrastructure/crypto/SodiumSessionTokenCodec.h>
#include <anof/runtime/AdminResourceExecutor.h>
#include <anof/runtime/InstanceIdentity.h>
#include <anof/runtime/UploadExecutor.h>
#include <muduox/net/EventLoop.h>
#include <tests/integration/InitializedInstance.h>
#include <tests/integration/UnknownCommitStore.h>
#include <unistd.h>

#include <atomic>
#include <boost/test/unit_test.hpp>
#include <condition_variable>
#include <mutex>
#include <typeinfo>
using namespace anof;
using namespace anof::runtime;
namespace {
bool drive(muduox::net::EventLoop& loop, const std::function<bool()>& done,
           const char* file = __builtin_FILE(), int line = __builtin_LINE()) {
    return anof::test::waitFor(loop, done, 4, file, line);
}

/// 将密码工作暂停到测试放行，期间可以独立推进元数据操作。
struct Gate {
    std::mutex mutex;
    std::condition_variable cv;
    std::atomic<unsigned> calls{ 0 }, hashes{ 0 }, verified{ 0 };
    bool block = false, released = false;
    void release() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            released = true;
        }
        cv.notify_all();
    }
};

/// 在口令计算边界等待测试信号，便于插入禁用、改密或取消请求。
struct GatedHasher : PasswordHasher {
    std::unique_ptr<PasswordHasher> inner;
    Gate& gate;
    GatedHasher(std::unique_ptr<PasswordHasher> value, Gate& g) : inner(std::move(value)), gate(g) {}
    Result<EncodedPasswordHash> hash(const PasswordInput& input) override {
        ++gate.hashes;
        return inner->hash(input);
    }
    Result<bool> verify(const PasswordInput& input, const EncodedPasswordHash& hash) override {
        ++gate.calls;
        std::unique_lock<std::mutex> lock(gate.mutex);
        if (gate.block && !gate.cv.wait_for(lock, std::chrono::seconds(3), [&] { return gate.released; })) return ErrorCode::InternalError;
        lock.unlock();
        auto result = inner->verify(input, hash);
        ++gate.verified;
        return result;
    }
};
RequestId request() { return RequestId::parse("12345678-1234-4234-8234-123456789abc").value(); }
LoginCommand command(std::string name = "administrator") {
    return { LoginName::parse(name).value(), PasswordInput::parse("fixture-password-only").value(),
             CredentialMode::Bearer, AuthenticationSource::ipv4({ 127, 0, 0, 1 }) };
}
struct Fixture {
    std::filesystem::path root;
    std::unique_ptr<InstanceLease> lease;
    muduox::net::EventLoop loop;
    MetadataExecutor metadata{ loop, { 8, 32 } };
    IdentityExecutor identity;
    Gate gate;
    explicit Fixture(SessionSettings settings = {}, std::size_t passwordRequests = 1) : identity(loop, metadata, { 4, passwordRequests, settings }) {
        char pattern[] = "/tmp/anof-identity-executor-XXXXXX";
        auto* path = ::mkdtemp(pattern);
        BOOST_REQUIRE(path);
        root = path;
        BOOST_REQUIRE(anof::testing::initializeTestInstance(root));
        auto locked = anof::testing::acquireTestLease(root);
        BOOST_REQUIRE(locked);
        lease = std::move(locked).value();
        bool ready = false;
        BOOST_REQUIRE(metadata.start([this] { return makeInstanceMetadataResources(*lease); },
                                     [&](Result<void> result) { BOOST_REQUIRE(result); ready = true; }));
        BOOST_REQUIRE(drive(loop, [&] { return ready; }));
    }
    void start() {
        bool ready = false;
        BOOST_REQUIRE(identity.start([this]() -> Result<PasswordWorkerResources> {
            auto result = makeInstancePasswordResources();
            if (!result) return result.error();
            result.value().hasher = std::make_unique<GatedHasher>(std::move(result.value().hasher), gate);
            return std::move(result).value(); }, [&](Result<void> result) { BOOST_REQUIRE(result); ready = true; }));
        BOOST_REQUIRE(drive(loop, [&] { return ready; }));
    }
    ~Fixture() {
        gate.release();
        identity.requestStop();
        if (!drive(loop, [&] { return identity.stopped(); })) std::terminate();
        metadata.requestStop();
        if (!drive(loop, [&] { return metadata.snapshot().state == MetadataExecutorState::Stopped; })) std::terminate();
        std::error_code ec;
        lease.reset();
        std::filesystem::remove_all(root, ec);
    }
    template <class T, class Context, class Command>
    Result<T> execute(Context context, Command value) {
        auto result = std::make_shared<std::optional<Result<T>>>();
        Completion<T> callback = [this, result](TaskCompletion<T> completed) {
            loop.assertInLoopThread();
            if (auto outcome = std::get_if<Result<T>>(&completed.outcome))
                result->emplace(std::move(*outcome));
            else
                result->emplace(ErrorCode::Retryable);
        };
        auto submitted = identity.submit(context, std::move(value), std::move(callback));
        BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(submitted));
        BOOST_CHECK(!*result);
        const bool done = drive(loop, [&] { return result->has_value(); });
        const auto state = metadata.snapshot();
        BOOST_REQUIRE_MESSAGE(done, "Missing completion for " << typeid(Command).name()
                                                              << ", verifies=" << gate.calls.load() << ", hashes=" << gate.hashes.load() << ", verified=" << gate.verified.load()
                                                              << ", metadata pending=" << state.pending << ", running=" << state.running
                                                              << ", completed=" << state.completed << ", outstanding=" << state.outstanding);
        return std::move(**result);
    }
};
}  // namespace

// 密码校验期间元数据仍可用，取消登录后不得签发会话。
BOOST_AUTO_TEST_CASE(password_work_does_not_hold_metadata_and_cancel_prevents_session) {
    Fixture f;
    f.gate.block = true;
    f.start();
    bool completed = false;
    auto submitted = f.identity.submit(request(), command(), [&](TaskCompletion<LoginResult> result) {
        f.loop.assertInLoopThread();
        BOOST_CHECK(std::holds_alternative<CancelledBeforeStart>(result.outcome));
        auto reentrant = f.identity.submit(request(), command(), [](auto) {});
        BOOST_CHECK(std::get<SubmitError>(reentrant) == SubmitError::Stopping);
        completed = true;
    });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(submitted));
    BOOST_REQUIRE(drive(f.loop, [&] { return f.gate.calls.load() == 1; }));
    auto full = f.identity.submit(request(), command(), [](auto) {});
    BOOST_REQUIRE(std::holds_alternative<SubmitError>(full));
    BOOST_CHECK(std::get<SubmitError>(full) == SubmitError::QueueFull);
    bool metadataRan = false;
    auto other = f.metadata.submitOperation(
        [](MetadataWorkerResources& resources) -> Result<void> {
            auto tx = resources.metadata->beginWrite();
            if (!tx) return tx.error();
            return tx.value()->commit();
        },
        [&](TaskCompletion<void> result) {
            BOOST_REQUIRE(std::get<Result<void>>(result.outcome));
            metadataRan = true;
        });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(other));
    BOOST_REQUIRE(drive(f.loop, [&] { return metadataRan; }));
    BOOST_CHECK(std::get<AcceptedTask>(submitted).handle->cancelBeforeStart() == CancelBeforeStartResult::Cancelled);
    f.identity.requestStop();
    BOOST_CHECK(!f.identity.stopped());
    BOOST_CHECK(!completed);
    f.gate.release();
    BOOST_REQUIRE(drive(f.loop, [&] { return f.identity.stopped(); }));
    BOOST_CHECK(completed);
    BOOST_CHECK(std::get<AcceptedTask>(submitted).handle->cancelBeforeStart() == CancelBeforeStartResult::AlreadyTerminal);
    bool checked = false;
    f.metadata.submitOperation([](MetadataWorkerResources& resources) -> Result<void> {
        auto tx = resources.metadata->beginRead(); if (!tx) return tx.error();
        auto user = tx.value()->users().findPassword(LoginName::parse("administrator").value());
        if (!user || !user.value()) return ErrorCode::InternalError;
        auto count = tx.value()->sessions().countActive(user.value()->userId, resources.clock->now());
        BOOST_REQUIRE(count); BOOST_CHECK_EQUAL(count.value().value(), 0); return {}; }, [&](auto) { checked = true; });
    BOOST_REQUIRE(drive(f.loop, [&] { return checked; }));
}

// 用真实口令跑通邀请、注册和查询，并验证未知用户也执行占位校验。
BOOST_AUTO_TEST_CASE(real_login_invite_register_read_and_dummy_verify) {
    Fixture f;
    f.start();
    auto login = f.execute<LoginResult>(request(), command());
    BOOST_REQUIRE(login);
    auto codec = infrastructure::crypto::makeSodiumSessionTokenCodec();
    BOOST_REQUIRE(codec);
    auto digest = codec.value()->digestBearer(login.value().accessToken.view());
    BOOST_REQUIRE(digest);
    RequestContext context{ { digest.value(), CredentialMode::Bearer }, request() };
    auto me = f.execute<CurrentUserView>(context, GetMeCommand{});
    BOOST_REQUIRE(me);
    BOOST_CHECK(me.value().user.id == login.value().user.id);
    auto invite = f.execute<CreatedInvite>(context, CreateInviteCommand{ InviteUseLimit::from(1).value(), InviteLifetimeSeconds::from(3600).value() });
    BOOST_REQUIRE(invite);
    auto member = f.execute<UserProfile>(request(), RegisterCommand{ LoginName::parse("new_member").value(), DisplayName::parse("Member").value(),
                                                                     PasswordInput::parse("fixture-password-only").value(), InviteTokenText::parse(invite.value().token.view()).value(),
                                                                     AuthenticationSource::ipv4({ 127, 0, 0, 2 }) });
    BOOST_REQUIRE(member);
    BOOST_CHECK(member.value().role == UserRole::Member);
    for (int i = 0; i < 3; ++i) {
        auto unknown = f.execute<LoginResult>(request(), command("missing_user"));
        BOOST_REQUIRE(!unknown);
        BOOST_CHECK(unknown.error().code == ErrorCode::InvalidCredentials);
    }
    BOOST_CHECK_EQUAL(f.gate.calls.load(), 4);
    auto limited = f.identity.submit(request(), command("missing_user"), [](auto) { BOOST_FAIL("Rejected work completed"); });
    BOOST_REQUIRE(std::holds_alternative<SubmitError>(limited));
    BOOST_CHECK(std::get<SubmitError>(limited) == SubmitError::RateLimited);
    BOOST_REQUIRE(f.execute<void>(context, LogoutCommand{}));
}

// 密码服务启动失败应单独上报，元数据服务仍能独立停机。
BOOST_AUTO_TEST_CASE(password_factory_failure_is_reported_and_stops_without_stopping_metadata) {
    Fixture f;
    bool reported = false, stopped = false;
    BOOST_REQUIRE(f.identity.start([]() -> Result<PasswordWorkerResources> { return ErrorCode::InternalError; },
                                   [&](Result<void> result) { BOOST_CHECK(!result); reported = true; }, [&] { stopped = true; }));
    BOOST_REQUIRE(drive(f.loop, [&] { return stopped; }));
    BOOST_CHECK(reported);
    BOOST_CHECK(f.metadata.snapshot().state == MetadataExecutorState::Ready);
}

// 回调结束前保留密码名额，回调抛错也不能拖住后续任务。
BOOST_AUTO_TEST_CASE(completion_retains_password_slot_and_callback_exception_is_isolated) {
    Fixture f;
    f.start();
    bool completed = false;
    auto submission = f.identity.submit(request(), command(), [&](TaskCompletion<LoginResult> result) {
        BOOST_REQUIRE(std::get<Result<LoginResult>>(result.outcome));
        auto nested = f.identity.submit(request(), command(), [](auto) {});
        BOOST_REQUIRE(std::holds_alternative<SubmitError>(nested));
        BOOST_CHECK(std::get<SubmitError>(nested) == SubmitError::QueueFull);
        completed = true;
        throw std::runtime_error("test completion failure");
    });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(submission));
    BOOST_REQUIRE(drive(f.loop, [&] { return completed; }));
    BOOST_REQUIRE(f.execute<LoginResult>(request(), command()));
}
namespace {
RequestContext accountContext(const LoginResult& login) {
    auto codec = infrastructure::crypto::makeSodiumSessionTokenCodec();
    BOOST_REQUIRE(codec);
    auto digest = codec.value()->digestBearer(login.accessToken.view());
    BOOST_REQUIRE(digest);
    return { { digest.value(), CredentialMode::Bearer }, request() };
}
ChangePasswordCommand changeCommand(const UserProfile& user, bool correct = true, unsigned char address = 1) {
    return { UserCondition{ user.id, user.revision }, PasswordInput::parse(correct ? "fixture-password-only" : "incorrect-password-only").value(),
             PasswordInput::parse("replacement-password-only").value(), AuthenticationSource::ipv4({ 127, 0, 0, address }) };
}
}  // namespace

// 账户操作和改密复用已启动的工作线程。
BOOST_AUTO_TEST_CASE(account_dispatch_and_password_change_use_existing_workers) {
    Fixture f;
    f.start();
    auto login = f.execute<LoginResult>(request(), command());
    BOOST_REQUIRE(login);
    auto context = accountContext(login.value());
    auto user = f.execute<AdminUserView>(context, GetUserCommand{ login.value().user.id });
    BOOST_REQUIRE(user);
    auto enabled = f.execute<AdminUserView>(context, SetUserEnabledCommand{ user.value().user.id, UserCondition{ user.value().user.id, user.value().user.revision }, true });
    BOOST_REQUIRE(enabled);
    auto quota = f.execute<ManagedQuota>(context, GetQuotaCommand{ SpaceQuota{ user.value().privateSpaceId } });
    BOOST_REQUIRE(quota);
    BOOST_REQUIRE(f.execute<ManagedQuota>(context, SetQuotaLimitCommand{ quota.value().scope,
                                                                         QuotaCondition{ quota.value().scope, quota.value().quota.revision }, quota.value().quota.state.limit }));
    auto renamed = f.execute<UserProfile>(context, UpdateDisplayNameCommand{ UserCondition{ user.value().user.id, user.value().user.revision }, DisplayName::parse("Renamed").value() });
    BOOST_REQUIRE(renamed);
    BOOST_REQUIRE(f.execute<void>(context, changeCommand(renamed.value())));
    BOOST_CHECK_EQUAL(f.gate.hashes.load(), 1);
    auto stale = f.execute<CurrentUserView>(context, GetMeCommand{});
    BOOST_REQUIRE(!stale);
    BOOST_CHECK(stale.error().code == ErrorCode::Unauthenticated);
    auto next = command();
    next.password = PasswordInput::parse("replacement-password-only").value();
    auto loggedIn = f.execute<LoginResult>(request(), std::move(next));
    BOOST_REQUIRE(loggedIn);
    BOOST_CHECK_EQUAL(loggedIn.value().user.revision.value(), 3);
}

// 已认证用户输错旧密码也要受队列和尝试频率限制。
BOOST_AUTO_TEST_CASE(password_change_wrong_password_is_bounded_and_rate_limited_after_authentication) {
    Fixture f;
    f.start();
    auto login = f.execute<LoginResult>(request(), command());
    BOOST_REQUIRE(login);
    auto context = accountContext(login.value());
    for (unsigned n = 0; n != 2; ++n) {
        auto result = f.execute<void>(context, changeCommand(login.value().user, false));
        BOOST_REQUIRE(!result);
        BOOST_CHECK(result.error().code == ErrorCode::Forbidden);
    }
    // 与同来源/登录名的登录共享三个突发令牌；此时任务已接纳，限流作为延后 Result 返回。
    auto limited = f.execute<void>(context, changeCommand(login.value().user, false));
    BOOST_REQUIRE(!limited);
    BOOST_CHECK(limited.error().code == ErrorCode::RateLimited);
    BOOST_CHECK_EQUAL(f.gate.calls.load(), 3);
    BOOST_CHECK_EQUAL(f.gate.hashes.load(), 0);
    BOOST_REQUIRE(f.execute<CurrentUserView>(context, GetMeCommand{}));
    auto invalid = context;
    invalid.credential.digest = SessionDigest{ SessionDigest::Bytes{ 7 } };
    auto rejected = f.execute<void>(invalid, changeCommand(login.value().user, false));
    BOOST_REQUIRE(!rejected);
    BOOST_CHECK(rejected.error().code == ErrorCode::Unauthenticated);
    BOOST_CHECK_EQUAL(f.gate.calls.load(), 3);
}

// 改密期间允许其他写入，恢复执行后拒绝过期快照。
BOOST_AUTO_TEST_CASE(password_change_gate_allows_metadata_and_rejects_stale_revision) {
    Fixture f;
    f.start();
    auto login = f.execute<LoginResult>(request(), command());
    BOOST_REQUIRE(login);
    auto context = accountContext(login.value());
    f.gate.block = true;
    std::optional<Result<void>> completed;
    auto task = f.identity.submit(context, changeCommand(login.value().user), [&](TaskCompletion<void> result) {
        f.loop.assertInLoopThread();
        completed.emplace(std::move(std::get<Result<void>>(result.outcome)));
    });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(task));
    BOOST_REQUIRE(drive(f.loop, [&] { return f.gate.calls.load() == 2; }));
    auto full = f.identity.submit(context, changeCommand(login.value().user), [](auto) { BOOST_FAIL("Rejected task completed"); });
    BOOST_REQUIRE(std::holds_alternative<SubmitError>(full));
    BOOST_CHECK(std::get<SubmitError>(full) == SubmitError::QueueFull);
    auto renamed = f.execute<UserProfile>(
        context, UpdateDisplayNameCommand{ UserCondition{ login.value().user.id, login.value().user.revision },
                                           DisplayName::parse("Concurrent rename").value() });
    BOOST_REQUIRE(renamed);
    BOOST_CHECK(!completed);
    f.gate.release();
    BOOST_REQUIRE(drive(f.loop, [&] { return completed.has_value(); }));
    BOOST_REQUIRE(!*completed);
    BOOST_CHECK(completed->error().code == ErrorCode::PreconditionFailed);
    BOOST_REQUIRE(f.execute<CurrentUserView>(context, GetMeCommand{}));
}

// 取消改密并停机时仍要等密码线程退出。
BOOST_AUTO_TEST_CASE(password_change_cancel_and_shutdown_wait_for_password_worker) {
    Fixture f;
    f.start();
    auto login = f.execute<LoginResult>(request(), command());
    BOOST_REQUIRE(login);
    auto context = accountContext(login.value());
    f.gate.block = true;
    unsigned completed = 0;
    auto task = f.identity.submit(context, changeCommand(login.value().user), [&](TaskCompletion<void> result) {
        f.loop.assertInLoopThread();
        BOOST_CHECK(std::holds_alternative<CancelledBeforeStart>(result.outcome));
        ++completed;
    });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(task));
    BOOST_REQUIRE(drive(f.loop, [&] { return f.gate.calls.load() == 2; }));
    BOOST_CHECK(std::get<AcceptedTask>(task).handle->cancelBeforeStart() == CancelBeforeStartResult::Cancelled);
    f.identity.requestStop();
    BOOST_CHECK(!f.identity.stopped());
    BOOST_CHECK_EQUAL(completed, 0);
    f.gate.release();
    BOOST_REQUIRE(drive(f.loop, [&] { return f.identity.stopped(); }));
    BOOST_CHECK_EQUAL(completed, 1);
    BOOST_CHECK_EQUAL(f.gate.hashes.load(), 0);
    bool checked = false;
    auto verification = f.metadata.submitOperation(
        [&](MetadataWorkerResources& resources) -> Result<void> {
            auto read = resources.metadata->beginRead();
            if (!read) return read.error();
            auto active =
                read.value()->authorization().requireActiveSession(context.credential, resources.clock->now());
            if (!active) return active.error();
            auto user = read.value()->users().find(login.value().user.id);
            if (!user) return user.error();
            BOOST_REQUIRE(user.value());
            BOOST_CHECK_EQUAL(user.value()->revision.value(), 1);
            return {};
        },
        [&](TaskCompletion<void> result) {
            BOOST_REQUIRE(std::get<Result<void>>(result.outcome));
            checked = true;
        });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(verification));
    BOOST_REQUIRE(drive(f.loop, [&] { return checked; }));
}

// 通过现有有界队列完成 Cookie 登录和当前用户查询。
BOOST_AUTO_TEST_CASE(cookie_login_and_current_user_use_the_existing_bounded_workers) {
    Fixture f;
    f.start();
    auto cmd = command();
    cmd.mode = CredentialMode::Cookie;
    auto login = f.execute<LoginResult>(request(), std::move(cmd));
    BOOST_REQUIRE(login);
    auto codec = infrastructure::crypto::makeSodiumSessionTokenCodec();
    BOOST_REQUIRE(codec);
    auto digest = codec.value()->digestBearer(login.value().accessToken.view());
    BOOST_REQUIRE(digest);
    RequestContext context{ { digest.value(), CredentialMode::Cookie }, request() };
    auto me = f.execute<CurrentUserView>(context, GetMeCommand{});
    BOOST_REQUIRE(me);
    BOOST_CHECK(me.value().user.id == login.value().user.id);
    context.credential.mode = CredentialMode::Bearer;
    auto mismatch = f.execute<CurrentUserView>(context, GetMeCommand{});
    BOOST_REQUIRE(!mismatch);
    BOOST_CHECK(mismatch.error().code == ErrorCode::Unauthenticated);
    context.credential.mode = CredentialMode::Cookie;
    BOOST_REQUIRE(f.execute<void>(context, LogoutCommand{}));
    BOOST_CHECK(!f.execute<CurrentUserView>(context, GetMeCommand{}));
}

// 管理员代办注销时验证操作者密码，保留管理员会话。
BOOST_AUTO_TEST_CASE(administrator_deletion_verifies_callers_password_and_keeps_admin_session) {
    Fixture f;
    f.start();
    auto admin = f.execute<LoginResult>(request(), command());
    BOOST_REQUIRE(admin);
    auto codec = infrastructure::crypto::makeSodiumSessionTokenCodec();
    BOOST_REQUIRE(codec);
    auto digest = codec.value()->digestBearer(admin.value().accessToken.view());
    BOOST_REQUIRE(digest);
    RequestContext ctx{ { digest.value(), CredentialMode::Bearer }, request() };
    auto invite = f.execute<CreatedInvite>(ctx, CreateInviteCommand{ InviteUseLimit{}, InviteLifetimeSeconds::from(3600).value() });
    BOOST_REQUIRE(invite);
    auto source = AuthenticationSource::ipv4({ 127, 0, 0, 3 });
    auto member = f.execute<UserProfile>(request(), RegisterCommand{ LoginName::parse("remove_member").value(),
                                                                     DisplayName::parse("Member").value(), PasswordInput::parse("member-only-password").value(),
                                                                     InviteTokenText::parse(invite.value().token.view()).value(), source });
    BOOST_REQUIRE(member);
    auto id = member.value().id;
    auto remove = [&](const char* password) {
        return f.execute<AccountDeletionStatus>(ctx, RequestAccountDeletion{ DeleteManagedAccount{ id },
                                                                             UserCondition{ id, member.value().revision }, PasswordInput::parse(password).value(), source });
    };
    auto denied = remove("member-only-password");
    BOOST_REQUIRE(!denied);
    BOOST_CHECK(denied.error().code == ErrorCode::Forbidden);
    BOOST_REQUIRE(remove("fixture-password-only"));
    auto status = f.execute<AccountDeletionStatus>(ctx, GetAccountDeletion{ id });
    BOOST_REQUIRE(status);
    BOOST_CHECK(std::holds_alternative<ProcessingDeletion>(status.value().progress));
    auto replay = remove("fixture-password-only");
    BOOST_REQUIRE(!replay);
    BOOST_CHECK(replay.error().code == ErrorCode::PreconditionFailed);
}

// 提交结果不明时后续任务必须等新连接就绪。
BOOST_AUTO_TEST_CASE(metadata_jobs_wait_for_a_fresh_connection_after_an_unknown_commit) {
    Fixture f;
    f.start();
    bool armed = false;
    auto submitted = f.metadata.submitOperation([](MetadataWorkerResources& resources) -> Result<void> {
        auto open = std::move(resources.reopenTransfer);
        resources.reopenTransfer = [open = std::move(open), failOnce = true]() mutable
            -> Result<std::unique_ptr<TransferMetadataStore>> {
            if (failOnce) {
                failOnce = false;
                return ErrorCode::Retryable;
            }
            return open();
        };
        resources.needsFreshConnection = true;
        return ErrorCode::CommitOutcomeUnknown; }, [&](auto completion) {
        BOOST_CHECK(std::get<Result<void>>(completion.outcome).error().code == ErrorCode::CommitOutcomeUnknown);
        armed = true; });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(submitted));
    BOOST_REQUIRE(drive(f.loop, [&] { return armed; }));
    auto unavailable = f.execute<LoginResult>(request(), command());
    BOOST_REQUIRE(!unavailable);
    BOOST_CHECK(unavailable.error().code == ErrorCode::Retryable);
    BOOST_CHECK_EQUAL(f.gate.calls.load(), 0U);
    BOOST_REQUIRE(f.execute<LoginResult>(request(), command()));
    BOOST_CHECK_EQUAL(f.gate.calls.load(), 1U);
}

namespace {
UserProfile batchMember(Fixture& f, const RequestContext& ctx, const char* name, unsigned char address) {
    auto invite = f.execute<CreatedInvite>(ctx, CreateInviteCommand{ {}, InviteLifetimeSeconds::from(3600).value() });
    BOOST_REQUIRE(invite);
    auto user = f.execute<UserProfile>(request(), RegisterCommand{ LoginName::parse(name).value(), DisplayName::parse(name).value(),
                                                                   PasswordInput::parse("fixture-password-only").value(), InviteTokenText::parse(invite.value().token.view()).value(),
                                                                   AuthenticationSource::ipv4({ 127, 0, 0, address }) });
    BOOST_REQUIRE(user);
    return user.value();
}
UserTargets batchUsers(std::initializer_list<UserProfile> users) {
    std::vector<ConditionalTarget<UserId, AccountCondition>> items;
    for (const auto& user : users) items.push_back({ user.id, UserCondition{ user.id, user.revision } });
    return UserTargets::from(std::move(items)).value();
}
}  // namespace

// 批量管理只验一次密码，保留逐项结果并可查询任务。
BOOST_AUTO_TEST_CASE(managed_batch_once_only_password_partial_results_and_task_listing) {
    Fixture f;
    f.start();
    auto login = f.execute<LoginResult>(request(), command()).value();
    const auto ctx = accountContext(login);
    auto first = batchMember(f, ctx, "batch_first", 2);
    auto second = batchMember(f, ctx, "batch_second", 3);
    const auto stale = second;
    auto disabled = f.execute<BatchReply<UserId>>(ctx, DisableUsersBatch{ batchUsers({ second, login.user }), {} });
    BOOST_REQUIRE(disabled);
    BOOST_REQUIRE(std::holds_alternative<std::monostate>(disabled.value()[0].outcome));
    BOOST_CHECK(std::get<BatchRejected>(disabled.value()[1].outcome).code == ErrorCode::Forbidden);
    second = f.execute<AdminUserView>(ctx, GetUserCommand{ second.id }).value().user;
    const auto source = AuthenticationSource::ipv4({ 127, 0, 0, 4 });
    auto remove = [&](UserTargets targets, const char* password) {
        return f.execute<BatchReply<UserId, AccountDeletionStatus>>(ctx,
                                                                    DeleteUsersBatch{ std::move(targets), PasswordInput::parse(password).value(), source, {} });
    };
    auto before = f.gate.calls.load();
    auto wrong = remove(batchUsers({ first, second }), "incorrect-password");
    BOOST_REQUIRE(!wrong);
    BOOST_CHECK(wrong.error().code == ErrorCode::Forbidden);
    ListDeletions list{ {}, PageSize::from(1).value(), {} };
    BOOST_CHECK(f.execute<BoundDeletionPage>(ctx, list).value().items.empty());
    auto mixed = remove(batchUsers({ first, login.user, stale }), "fixture-password-only");
    BOOST_REQUIRE(mixed);
    BOOST_REQUIRE_EQUAL(mixed.value().size(), 3U);
    BOOST_CHECK(std::get<AccountDeletionStatus>(mixed.value()[0].outcome).userId == first.id);
    BOOST_CHECK(std::get<BatchRejected>(mixed.value()[1].outcome).code == ErrorCode::Forbidden);
    BOOST_CHECK(std::get<BatchRejected>(mixed.value()[2].outcome).code == ErrorCode::PreconditionFailed);
    BOOST_CHECK_EQUAL(f.gate.calls.load(), before + 2);
    auto wrongAgain = remove(batchUsers({ second }), "incorrect-password");
    BOOST_REQUIRE(!wrongAgain);
    auto limited = remove(batchUsers({ second }), "fixture-password-only");
    BOOST_REQUIRE(!limited);
    BOOST_CHECK(limited.error().code == ErrorCode::RateLimited);
    BOOST_CHECK_EQUAL(f.gate.calls.load(), before + 3);
    auto remaining = f.execute<AdminUserView>(ctx, GetUserCommand{ second.id });
    BOOST_REQUIRE(remaining);
    BOOST_CHECK(!remaining.value().user.enabled);
    auto finish = f.execute<BatchReply<UserId, AccountDeletionStatus>>(ctx,
                                                                       DeleteUsersBatch{ batchUsers({ second }), PasswordInput::parse("fixture-password-only").value(), AuthenticationSource::ipv4({ 127, 0, 0, 5 }), {} });
    BOOST_REQUIRE(finish);
    BOOST_CHECK(std::holds_alternative<AccountDeletionStatus>(finish.value()[0].outcome));
    auto page = f.execute<BoundDeletionPage>(ctx, list).value();
    BOOST_REQUIRE(page.next);
    list.after = page.next;
    auto next = f.execute<BoundDeletionPage>(ctx, list).value();
    BOOST_REQUIRE_EQUAL(next.items.size(), 1U);
    BOOST_CHECK(page.items.front().status.userId != next.items.front().status.userId);
    BOOST_CHECK(!next.next);
    list.state = DeletionState::Blocked;
    auto invalid = f.execute<BoundDeletionPage>(ctx, list);
    BOOST_REQUIRE(!invalid);
    BOOST_CHECK(invalid.error().code == ErrorCode::InvalidArgument);
}

// 批量撤销保留各项结果且要求管理员权限。
BOOST_AUTO_TEST_CASE(revocation_batch_preserves_results_and_admin_authorization) {
    Fixture f;
    f.start();
    auto login = f.execute<LoginResult>(request(), command()).value();
    const auto ctx = accountContext(login);
    const auto member = batchMember(f, ctx, "batch_reader", 2);
    const auto memberLogin = f.execute<LoginResult>(request(), command(member.login.value())).value();
    const auto denied = f.execute<BoundDeletionPage>(accountContext(memberLogin), ListDeletions{ {}, {}, {} });
    BOOST_REQUIRE(!denied);
    BOOST_CHECK(denied.error().code == ErrorCode::Forbidden);
    const auto created = f.execute<CreatedInvite>(ctx, CreateInviteCommand{ {}, InviteLifetimeSeconds::from(3600).value() }).value().invite.id;
    const auto absent = InviteId::parse(request().toString()).value();
    auto revoke = RevokeInvitesBatch{ BatchItems<InviteTarget>::from({ { absent }, { created } }).value(), {} };
    auto refused = f.execute<BatchReply<InviteId>>(accountContext(memberLogin), revoke);
    BOOST_REQUIRE(!refused);
    BOOST_CHECK(refused.error().code == ErrorCode::Forbidden);
    for (int i = 0; i != 2; ++i) {
        auto result = f.execute<BatchReply<InviteId>>(ctx, revoke);
        BOOST_REQUIRE(result);
        BOOST_CHECK(std::get<BatchRejected>(result.value()[0].outcome).code == ErrorCode::NotFound);
        BOOST_CHECK(std::holds_alternative<std::monostate>(result.value()[1].outcome));
    }
}

// 连续提交注销任务时逐项复核操作者身份。
BOOST_AUTO_TEST_CASE(deletion_batch_rechecks_caller_between_commits) {
    Fixture f;
    f.start();
    auto login = f.execute<LoginResult>(request(), command()).value();
    const auto ctx = accountContext(login);
    auto first = batchMember(f, ctx, "batch_one", 2);
    auto second = batchMember(f, ctx, "batch_two", 3);
    bool changed = false;
    // The notification runs on the loop before scheduling the next target.
    f.identity.setUserDisabledObserver([&](UserId id, bool confirmed) {
        BOOST_CHECK(id == first.id && confirmed);
        auto update = f.identity.submit(ctx, UpdateDisplayNameCommand{ UserCondition{ login.user.id, login.user.revision }, DisplayName::parse("Changed administrator").value() }, [&](TaskCompletion<UserProfile> done) {
            changed = bool(std::get<Result<UserProfile>>(done.outcome));
        });
        BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(update));
    });
    auto result = f.execute<BatchReply<UserId, AccountDeletionStatus>>(ctx,
                                                                       DeleteUsersBatch{ batchUsers({ first, second, login.user }), PasswordInput::parse("fixture-password-only").value(), AuthenticationSource::ipv4({ 127, 0, 0, 4 }), {} });
    BOOST_REQUIRE(result);
    BOOST_CHECK(std::holds_alternative<AccountDeletionStatus>(result.value()[0].outcome));
    BOOST_CHECK(std::get<BatchRejected>(result.value()[1].outcome).code == ErrorCode::Unauthenticated);
    BOOST_CHECK(std::get<BatchUnexecuted>(result.value()[2].outcome).reason == BatchStop::AuthorizationChanged);
    BOOST_REQUIRE(drive(f.loop, [&] { return changed; }));
    BOOST_REQUIRE(f.execute<AdminUserView>(ctx, GetUserCommand{ second.id }));
}

// 批量禁用失去提交回执后停止处理余项。
BOOST_AUTO_TEST_CASE(disable_batch_stops_on_lost_commit_acknowledgement) {
    Fixture f;
    f.start();
    auto ctx = accountContext(f.execute<LoginResult>(request(), command()).value());
    auto first = batchMember(f, ctx, "unknown_first", 2);
    auto second = batchMember(f, ctx, "unknown_second", 3);
    auto last = batchMember(f, ctx, "not_started", 4);
    std::vector<std::pair<UserId, bool>> notices;
    f.identity.setUserDisabledObserver([&](UserId id, bool confirmed) {
        notices.emplace_back(id, confirmed);
        if (id != first.id) return;
        auto arm = f.metadata.submitOperation([](MetadataWorkerResources& resources) -> Result<void> {
            resources.metadata = std::make_unique<testing::UnknownStore>(std::move(resources.metadata));
            return {}; }, [](auto done) { BOOST_CHECK(std::get<Result<void>>(done.outcome)); });
        BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(arm));
    });
    auto result = f.execute<BatchReply<UserId>>(ctx, DisableUsersBatch{ batchUsers({ first, second, last }), {} });
    BOOST_REQUIRE(result);
    BOOST_REQUIRE_EQUAL(result.value().size(), 3U);
    BOOST_CHECK(std::holds_alternative<std::monostate>(result.value()[0].outcome));
    BOOST_CHECK(std::holds_alternative<BatchCommitUnknown>(result.value()[1].outcome));
    BOOST_CHECK(std::get<BatchUnexecuted>(result.value()[2].outcome).reason == BatchStop::CommitUnknown);
    BOOST_REQUIRE_EQUAL(notices.size(), 2U);
    BOOST_CHECK(notices[0] == std::make_pair(first.id, true));
    BOOST_CHECK(notices[1] == std::make_pair(second.id, false));
    // The injected store cannot open a deletion listing. Success also proves the worker reopened it.
    BOOST_REQUIRE(f.execute<BoundDeletionPage>(ctx, ListDeletions{}));
    BOOST_CHECK(!f.execute<AdminUserView>(ctx, GetUserCommand{ second.id }).value().user.enabled);
    BOOST_CHECK(f.execute<AdminUserView>(ctx, GetUserCommand{ last.id }).value().user.enabled);
}

// 删除邀请按输入顺序返回，重复操作报告未找到。
BOOST_AUTO_TEST_CASE(invite_history_dispatch_preserves_batch_order_and_repeat_visibility) {
    Fixture f;
    f.start();
    auto login = f.execute<LoginResult>(request(), command()).value();
    auto ctx = accountContext(login);
    auto member = batchMember(f, ctx, "history_reader", 2);
    auto other = f.execute<LoginResult>(request(), command(member.login.value())).value();
    auto create = [&] {
        return f.execute<CreatedInvite>(ctx, CreateInviteCommand{ {}, InviteLifetimeSeconds::from(3600).value() }).value();
    };
    auto first = create();
    auto valid = create();
    auto last = create();
    auto id = first.invite.id;
    const auto absent = InviteId::parse(request().toString()).value();
    auto denied = f.execute<RevealedInvite>(accountContext(other), RevealInviteCommand{ absent });
    BOOST_REQUIRE(!denied);
    BOOST_CHECK(denied.error().code == ErrorCode::Forbidden);
    BOOST_REQUIRE(f.execute<void>(ctx, RevokeInviteCommand{ id }));
    BOOST_REQUIRE(f.execute<void>(ctx, RevokeInviteCommand{ last.invite.id }));
    auto visible = f.execute<RevealedInvite>(ctx, RevealInviteCommand{ id });
    BOOST_REQUIRE(visible);
    BOOST_CHECK(visible.value().token.view() == first.token.view());
    auto targets = BatchItems<InviteTarget>::from({ { id }, { valid.invite.id }, { absent }, { last.invite.id } }).value();
    auto refused = f.execute<BatchReply<InviteId>>(accountContext(other), DeleteInvitesBatch{ targets, {} });
    BOOST_REQUIRE(!refused);
    BOOST_CHECK(refused.error().code == ErrorCode::Forbidden);
    DeleteInvitesBatch cancelled{ targets, {} };
    cancelled.stop.requestStop();
    auto skipped = f.execute<BatchReply<InviteId>>(ctx, std::move(cancelled));
    BOOST_REQUIRE(skipped);
    BOOST_REQUIRE_EQUAL(skipped.value().size(), 4U);
    for (const auto& item : skipped.value())
        BOOST_CHECK(std::get<BatchUnexecuted>(item.outcome).reason == BatchStop::ServiceUnavailable);
    BOOST_REQUIRE(f.execute<RevealedInvite>(ctx, RevealInviteCommand{ id }));
    auto single = f.execute<void>(ctx, DeleteInviteCommand{ id });
    BOOST_REQUIRE(single);
    auto batch = f.execute<BatchReply<InviteId>>(ctx, DeleteInvitesBatch{ targets, {} });
    BOOST_REQUIRE(batch);
    BOOST_REQUIRE_EQUAL(batch.value().size(), 4U);
    BOOST_CHECK(std::get<BatchRejected>(batch.value()[0].outcome).code == ErrorCode::NotFound);
    BOOST_CHECK(std::holds_alternative<std::monostate>(batch.value()[1].outcome));
    BOOST_CHECK(std::get<BatchRejected>(batch.value()[2].outcome).code == ErrorCode::NotFound);
    BOOST_CHECK(std::holds_alternative<std::monostate>(batch.value()[3].outcome));
    auto retry = f.execute<void>(ctx, DeleteInviteCommand{ id });
    BOOST_REQUIRE(!retry && retry.error().code == ErrorCode::NotFound);
    auto hidden = f.execute<RevealedInvite>(ctx, RevealInviteCommand{ last.invite.id });
    BOOST_REQUIRE(!hidden);
    BOOST_CHECK(hidden.error().code == ErrorCode::NotFound);
}

// 邀请操作提交结果不明时换连接并终止本批。
BOOST_AUTO_TEST_CASE(invite_unknown_commit_reopens_connection_and_stops_the_batch) {
    Fixture f;
    f.start();
    auto ctx = accountContext(f.execute<LoginResult>(request(), command()).value());
    auto revoked = [&] {
        auto item = f.execute<CreatedInvite>(ctx, CreateInviteCommand{ {}, InviteLifetimeSeconds::from(3600).value() });
        BOOST_REQUIRE(item);
        auto id = item.value().invite.id;
        BOOST_REQUIRE(f.execute<void>(ctx, RevokeInviteCommand{ id }));
        return id;
    };
    auto first = revoked();
    auto last = revoked();
    auto arm = [&] {
        bool ready = false;
        auto job = f.metadata.submitOperation([](MetadataWorkerResources& resources) -> Result<void> {
            resources.metadata = std::make_unique<testing::UnknownStore>(std::move(resources.metadata));
            return {}; }, [&](auto done) { ready = bool(std::get<Result<void>>(done.outcome)); });
        BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(job));
        BOOST_REQUIRE(drive(f.loop, [&] { return ready; }));
    };
    arm();
    auto uncertain = f.execute<RevealedInvite>(ctx, RevealInviteCommand{ first });
    BOOST_REQUIRE(!uncertain);
    BOOST_CHECK(uncertain.error().code == ErrorCode::CommitOutcomeUnknown);
    BOOST_REQUIRE(f.execute<RevealedInvite>(ctx, RevealInviteCommand{ first }));
    arm();
    auto batch = f.execute<BatchReply<InviteId>>(ctx, DeleteInvitesBatch{
                                                          BatchItems<InviteTarget>::from({ { first }, { last } }).value(),
                                                          {} });
    BOOST_REQUIRE(batch);
    BOOST_REQUIRE_EQUAL(batch.value().size(), 2U);
    BOOST_CHECK(std::holds_alternative<BatchCommitUnknown>(batch.value()[0].outcome));
    BOOST_CHECK(std::get<BatchUnexecuted>(batch.value()[1].outcome).reason == BatchStop::CommitUnknown);
    auto hidden = f.execute<RevealedInvite>(ctx, RevealInviteCommand{ first });
    BOOST_REQUIRE(!hidden);
    BOOST_CHECK(hidden.error().code == ErrorCode::NotFound);
    BOOST_REQUIRE(f.execute<RevealedInvite>(ctx, RevealInviteCommand{ last }));
}

// 验密期间禁用账户，直到下次密码正确才允许告知禁用状态。
BOOST_AUTO_TEST_CASE(disabling_during_password_verification_does_not_disclose_state_until_next_correct_login) {
    Fixture f;
    f.start();
    auto ctx = accountContext(f.execute<LoginResult>(request(), command()).value());
    auto user = batchMember(f, ctx, "login_gate", 2);
    f.gate.block = true;
    std::optional<Result<LoginResult>> result;
    auto job = f.identity.submit(request(), command(user.login.value()), [&](TaskCompletion<LoginResult> done) {
        result.emplace(std::move(std::get<Result<LoginResult>>(done.outcome)));
    });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(job));
    BOOST_REQUIRE(drive(f.loop, [&] { return f.gate.calls.load() == 2; }));
    BOOST_REQUIRE(f.execute<AdminUserView>(ctx, SetUserEnabledCommand{ user.id, UserCondition{ user.id, user.revision }, false }));
    BOOST_CHECK(!result);
    f.gate.release();
    BOOST_REQUIRE(drive(f.loop, [&] { return result.has_value(); }));
    BOOST_REQUIRE(!*result);
    BOOST_CHECK(result->error().code == ErrorCode::InvalidCredentials);
    auto wrong = command(user.login.value());
    wrong.password = PasswordInput::parse("incorrect-password").value();
    auto invalid = f.execute<LoginResult>(request(), std::move(wrong));
    BOOST_REQUIRE(!invalid);
    BOOST_CHECK(invalid.error().code == ErrorCode::InvalidCredentials);
    auto cookie = command(user.login.value());
    cookie.mode = CredentialMode::Cookie;
    auto disabled = f.execute<LoginResult>(request(), std::move(cookie));
    BOOST_REQUIRE(!disabled);
    BOOST_CHECK(disabled.error().code == ErrorCode::AccountDisabled);
    BOOST_CHECK_EQUAL(f.gate.verified.load(), 4U);
}

// 管理查询与其他命令共用容量，停机时等已受理任务退出。
BOOST_AUTO_TEST_CASE(admin_resource_commands_share_bounded_queue_and_retire_after_stop) {
    Fixture f;
    f.start();
    const auto ctx = accountContext(f.execute<LoginResult>(request(), command()).value());
    DiskExecutor disk(f.loop);
    UploadExecutor transfers(f.loop, f.metadata, disk, {});
    AdminResourceExecutor executor(f.loop, f.metadata, InstanceTransferLimits::from({}, {}).value(), &transfers);
    std::optional<QuotaDefaultsView> initial;
    auto get = executor.submit(ctx, GetQuotaDefaults{}, [&](TaskCompletion<QuotaDefaultsView> completed) {
        initial = std::get<Result<QuotaDefaultsView>>(completed.outcome).value();
    });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(get));
    BOOST_REQUIRE(drive(f.loop, [&] { return initial.has_value(); }));
    const SetQuotaDefaults same{ initial->tag, initial->value };
    // 占住唯一 worker，不打开数据库事务。此后接纳的八个任务都留在队列中。
    auto block = f.metadata.submitOperation([&](auto&) -> Result<void> {
        std::unique_lock<std::mutex> lock(f.gate.mutex);
        ++f.gate.calls;
        if (!f.gate.cv.wait_for(lock, std::chrono::seconds(3), [&] { return f.gate.released; })) return ErrorCode::InternalError;
        return {}; }, [](auto result) { BOOST_CHECK(std::get<Result<void>>(result.outcome)); });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(block));
    BOOST_REQUIRE(drive(f.loop, [&] { return f.metadata.snapshot().running; }));
    unsigned cancelled = 0, completed = 0;
    auto queued = executor.submit(ctx, SecurityEventsCommand{}, [&](auto result) {
        BOOST_CHECK(std::holds_alternative<CancelledBeforeStart>(result.outcome));
        ++cancelled;
    });
    auto& handle = std::get<AcceptedTask>(queued).handle;
    BOOST_CHECK(handle->cancelBeforeStart() == CancelBeforeStartResult::Cancelled);
    auto submit = [&] {
        return executor.runtimeUsage(ctx, [&](auto result) {
            f.loop.assertInLoopThread();
            auto& value = std::get<Result<RuntimeUsage>>(result.outcome);
            BOOST_CHECK(value && value.value().valid());
            ++completed;
        });
    };
    for (int i = 0; i < 7; ++i) BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(submit()));
    BOOST_CHECK(std::get<SubmitError>(submit()) == SubmitError::QueueFull);
    auto rejected = [](auto) { BOOST_FAIL("unexpected activity completion"); };
    BOOST_CHECK(std::get<SubmitError>(executor.submit(ctx, AuditEventsCommand{}, rejected)) == SubmitError::QueueFull);
    executor.requestStop();
    BOOST_CHECK(std::get<SubmitError>(executor.submit(ctx, StorageStatisticsCommand{}, rejected)) == SubmitError::Stopping);
    auto denied = executor.submit(ctx, same, [](auto) { BOOST_FAIL("stopped write callback"); });
    BOOST_CHECK(std::get<SubmitError>(denied) == SubmitError::Stopping);

    BOOST_CHECK(std::get<SubmitError>(submit()) == SubmitError::Stopping);
    BOOST_CHECK_EQUAL(completed + cancelled, 0U);
    f.gate.release();
    BOOST_REQUIRE(drive(f.loop, [&] { return f.metadata.snapshot().outstanding == 0; }));
    BOOST_CHECK_EQUAL(cancelled, 1U);
    BOOST_CHECK_EQUAL(completed, 7U);
}

// 管理写入结果不明时换连接读取，禁止自动重放。
BOOST_AUTO_TEST_CASE(admin_resource_unknown_write_forces_fresh_read_without_replay) {
    Fixture f;
    f.start();
    const auto ctx = accountContext(f.execute<LoginResult>(request(), command()).value());
    AdminResourceExecutor executor(f.loop, f.metadata, InstanceTransferLimits::from({}, {}).value());
    auto run = [&](auto cmd) {
        std::optional<Result<QuotaDefaultsView>> reply;
        auto task = executor.submit(ctx, cmd, [&](auto result) {
            reply = std::get<Result<QuotaDefaultsView>>(result.outcome);
        });
        BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(task));
        BOOST_CHECK(!reply);
        BOOST_REQUIRE(drive(f.loop, [&] { return reply.has_value(); }));
        return *reply;
    };
    auto initial = run(GetQuotaDefaults{}).value();
    auto reopens = std::make_shared<std::atomic<unsigned>>(0);
    auto install = f.metadata.submitOperation([reopens](MetadataWorkerResources& r) -> Result<void> {
        r.metadata = std::make_unique<testing::UnknownStore>(std::move(r.metadata));
        r.reopenTransfer = [open = std::move(r.reopenTransfer), reopens] {
            ++*reopens;
            return open();
        };
        return {}; }, [](auto result) { BOOST_REQUIRE(std::get<Result<void>>(result.outcome)); });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(install));
    // 同值仍提交读过条件的事务，不向生产格式写候选审计事件。
    auto unknown = run(SetQuotaDefaults{ initial.tag, initial.value });
    BOOST_REQUIRE(!unknown);
    BOOST_CHECK(unknown.error().code == ErrorCode::CommitOutcomeUnknown);
    auto latest = run(GetQuotaDefaults{});
    BOOST_REQUIRE(latest);
    BOOST_CHECK(latest.value().tag == initial.tag);
    BOOST_CHECK_EQUAL(reopens->load(), 1U);
    executor.requestStop();
}

// 磁盘执行器根本未启动，轻量刷新依然必须鉴权并在所属循环返回真实计数。
BOOST_AUTO_TEST_CASE(runtime_sampling_does_not_require_disk_workers) {
    Fixture f;
    f.start();
    auto ctx = accountContext(f.execute<LoginResult>(request(), command()).value());
    DiskExecutor disk(f.loop);
    UploadExecutor transfers(f.loop, f.metadata, disk, {});
    AdminResourceExecutor executor(f.loop, f.metadata, InstanceTransferLimits::from({}, {}).value(), &transfers);
    std::optional<Result<RuntimeUsage>> reply;
    auto job = executor.runtimeUsage(ctx, [&](TaskCompletion<RuntimeUsage> done) { reply.emplace(std::get<Result<RuntimeUsage>>(done.outcome)); });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(job));
    BOOST_REQUIRE(!reply);
    BOOST_REQUIRE(drive(f.loop, [&] { return bool(reply); }));
    BOOST_REQUIRE(*reply);
    auto& value = reply->value();
    BOOST_CHECK(value.valid() && !value.concurrentUploads && !value.concurrentDownloads && !value.anonymousDownloads);
    BOOST_CHECK(!disk.snapshot().ready && !disk.snapshot().outstanding);
    executor.requestStop();
    auto rejected = executor.runtimeUsage(ctx, [](TaskCompletion<RuntimeUsage>) { BOOST_FAIL("rejected task delivered"); });
    BOOST_CHECK(std::get<SubmitError>(rejected) == SubmitError::Stopping);
}

// 两种模式共享最后一个登录名额。单撤和批撤都必须保留请求方，失效凭据不能再查列表。
BOOST_AUTO_TEST_CASE(session_policy_and_revocation_share_identity_queue) {
    Fixture f({ SessionLifetimeDays::from(3).value(), ActiveSessionLimit::from(2).value() });
    f.start();
    auto login = f.execute<LoginResult>(request(), command()).value();
    auto ctx = accountContext(login);
    auto cookie = command();
    cookie.mode = CredentialMode::Cookie;
    BOOST_REQUIRE(f.execute<LoginResult>(request(), std::move(cookie)));
    auto list = f.execute<ActiveSessionList>(ctx, ListSessionsCommand{}).value();
    BOOST_CHECK_EQUAL(list.maxActiveSessions.value(), 2);
    BOOST_REQUIRE_EQUAL(list.items.size(), 2);
    for (const auto& item : list.items) {
        BOOST_CHECK(item.expiresAt - item.createdAt == std::chrono::hours(72));
        BOOST_CHECK(item.current == (item.mode == CredentialMode::Bearer));
        if (item.current) BOOST_CHECK(item.expiresAt == login.expiresAt);
    }
    auto full = f.execute<LoginResult>(request(), command());
    BOOST_REQUIRE(!full && full.error().code == ErrorCode::SessionLimitReached);
    const auto current = list.items[0].current ? 0U : 1U;
    auto self = f.execute<void>(ctx, RevokeSessionCommand{ list.items[current].id });
    BOOST_CHECK(!self && self.error().code == ErrorCode::InvalidArgument);
    auto other = RevokeSessionCommand{ list.items[1 - current].id };
    BOOST_REQUIRE(f.execute<void>(ctx, other));
    auto again = f.execute<void>(ctx, other);
    BOOST_CHECK(!again && again.error().code == ErrorCode::NotFound);
    // 同一来源与登录名仅允许连续三次验密。下一台设备使用独立来源。
    auto next = command();
    next.source = AuthenticationSource::ipv4({ 127, 0, 0, 2 });
    auto device = accountContext(f.execute<LoginResult>(request(), std::move(next)).value());
    BOOST_REQUIRE(f.execute<void>(ctx, RevokeOtherSessionsCommand{}));
    BOOST_REQUIRE(f.execute<void>(ctx, RevokeOtherSessionsCommand{}));
    auto denied = f.execute<ActiveSessionList>(device, ListSessionsCommand{});
    BOOST_CHECK(!denied && denied.error().code == ErrorCode::Unauthenticated);
    BOOST_CHECK_EQUAL(f.execute<ActiveSessionList>(ctx, ListSessionsCommand{}).value().items.size(), 1);
}

// 批撤已经提交但回执丢失。换连接读取实际状态，随后新登录不受影响。
BOOST_AUTO_TEST_CASE(session_unknown_commit_does_not_repeat_revocation) {
    Fixture f;
    f.start();
    auto ctx = accountContext(f.execute<LoginResult>(request(), command()).value());
    BOOST_REQUIRE(f.execute<LoginResult>(request(), command()));
    bool ready = false;
    auto job = f.metadata.submitOperation([](MetadataWorkerResources& resources) -> Result<void> {
        resources.metadata = std::make_unique<testing::UnknownStore>(std::move(resources.metadata));
        return {}; }, [&](auto done) { ready = bool(std::get<Result<void>>(done.outcome)); });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(job));
    BOOST_REQUIRE(drive(f.loop, [&] { return ready; }));
    auto result = f.execute<void>(ctx, RevokeOtherSessionsCommand{});
    BOOST_CHECK(!result && result.error().code == ErrorCode::CommitOutcomeUnknown);
    BOOST_CHECK_EQUAL(f.execute<ActiveSessionList>(ctx, ListSessionsCommand{}).value().items.size(), 1);
    BOOST_REQUIRE(f.execute<LoginResult>(request(), command()));
    BOOST_CHECK_EQUAL(f.execute<ActiveSessionList>(ctx, ListSessionsCommand{}).value().items.size(), 2);
}

// 一个登录仍在验密时退出其他会话。写事务之后签发的登录必须保留。
BOOST_AUTO_TEST_CASE(revocation_during_verification_only_removes_committed_sessions) {
    Fixture f({ SessionLifetimeDays::from(1).value(), ActiveSessionLimit::from(2).value() });
    f.start();
    auto ctx = accountContext(f.execute<LoginResult>(request(), command()).value());
    auto old = accountContext(f.execute<LoginResult>(request(), command()).value());
    {
        std::lock_guard<std::mutex> lock(f.gate.mutex);
        f.gate.block = true;
    }
    std::optional<Result<LoginResult>> issued;
    auto task = f.identity.submit(request(), command(), [&](TaskCompletion<LoginResult> result) {
        issued.emplace(std::move(std::get<Result<LoginResult>>(result.outcome)));
    });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(task));
    BOOST_REQUIRE(drive(f.loop, [&] { return f.gate.calls.load() == 3; }));
    BOOST_REQUIRE(f.execute<void>(ctx, RevokeOtherSessionsCommand{}));
    f.gate.release();
    BOOST_REQUIRE(drive(f.loop, [&] { return issued.has_value(); }));
    BOOST_REQUIRE(*issued);
    auto invalid = f.execute<ActiveSessionList>(old, ListSessionsCommand{});
    BOOST_CHECK(!invalid && invalid.error().code == ErrorCode::Unauthenticated);
    auto fresh = accountContext(issued->value());
    BOOST_CHECK_EQUAL(f.execute<ActiveSessionList>(fresh, ListSessionsCommand{}).value().items.size(), 2);
}

// 两个登录都已接纳，只有最终写事务能决定最后一个名额归属。
BOOST_AUTO_TEST_CASE(competing_logins_share_last_slot) {
    Fixture f({ SessionLifetimeDays::from(3).value(), ActiveSessionLimit::from(1).value() }, 2);
    f.gate.block = true;
    f.start();
    unsigned accepted = 0, full = 0, done = 0;
    auto callback = [&](TaskCompletion<LoginResult> result) {
        auto& value = std::get<Result<LoginResult>>(result.outcome);
        if (value)
            ++accepted;
        else if (value.error().code == ErrorCode::SessionLimitReached)
            ++full;
        ++done;
    };
    auto cookie = command();
    cookie.mode = CredentialMode::Cookie;
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(f.identity.submit(request(), command(), callback)));
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(f.identity.submit(request(), std::move(cookie), callback)));
    BOOST_REQUIRE(drive(f.loop, [&] { return f.gate.calls.load() == 1; }));
    f.gate.release();
    BOOST_REQUIRE(drive(f.loop, [&] { return done == 2; }));
    BOOST_CHECK_EQUAL(accepted, 1U);
    BOOST_CHECK_EQUAL(full, 1U);
}

// 明细查询在元数据线程执行，所属循环只接收自有结果，过期凭据不能复用上次授权。
BOOST_AUTO_TEST_CASE(storage_statistics_uses_current_authorization_and_completes_once) {
    Fixture f;
    f.start();
    auto ctx = accountContext(f.execute<LoginResult>(request(), command()).value());
    AdminResourceExecutor executor(f.loop, f.metadata, InstanceTransferLimits::from({}, {}).value());
    auto run = [&] {
        std::optional<Result<StorageComposition>> result;
        auto task = executor.submit(ctx, StorageStatisticsCommand{}, [&](TaskCompletion<StorageComposition> done) {
            f.loop.assertInLoopThread();
            BOOST_CHECK(!result);
            result = std::get<Result<StorageComposition>>(done.outcome);
        });
        BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(task));
        BOOST_CHECK(!result);
        BOOST_REQUIRE(drive(f.loop, [&] { return result.has_value(); }));
        return *result;
    };
    auto stats = run();
    BOOST_REQUIRE(stats);
    BOOST_CHECK_EQUAL(stats.value().live.directories.value(), 0);
    BOOST_REQUIRE(f.execute<void>(ctx, LogoutCommand{}));
    BOOST_CHECK(run().error().code == ErrorCode::Unauthenticated);
}

// 原凭据读回失败样本。重复错误合并，未知账户不生成，停止身份执行器后写入已排空。
BOOST_AUTO_TEST_CASE(failed_login_sampling_drains_before_identity_stops) {
    Fixture f;
    f.start();
    auto ctx = accountContext(f.execute<LoginResult>(request(), command()).value());
    for (int i = 0; i < 4; ++i) {
        auto wrong = command(i == 3 ? "unknown_account" : "administrator");
        wrong.password = PasswordInput::parse("wrong-password-sample").value();
        wrong.source = AuthenticationSource::ipv4({ 192, 0, 2, static_cast<std::uint8_t>(i < 2 ? 1 : 2) });
        wrong.client.name = ClientName::parse("Desktop").value();
        wrong.client.platform = ClientPlatform::Linux;
        auto result = f.execute<LoginResult>(request(), std::move(wrong));
        BOOST_REQUIRE(!result);
        BOOST_CHECK(result.error().code == ErrorCode::InvalidCredentials);
    }
    f.identity.requestStop();
    BOOST_REQUIRE(drive(f.loop, [&] { return f.identity.stopped(); }));
    AdminResourceExecutor executor(f.loop, f.metadata, InstanceTransferLimits::from({}, {}).value());
    SecurityEventsCommand q{};
    q.filter.type = ActivityType::LoginFailed;
    std::optional<Result<SecurityEventPage>> reply;
    auto task = executor.submit(ctx, q, [&](TaskCompletion<SecurityEventPage> value) {
        reply = std::get<Result<SecurityEventPage>>(std::move(value.outcome));
    });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(task));
    BOOST_REQUIRE(drive(f.loop, [&] { return reply.has_value(); }));
    BOOST_REQUIRE(*reply);
    const auto& items = reply->value().items;
    BOOST_REQUIRE_EQUAL(items.size(), 2U);
    for (auto& item : items) {
        auto& origin = std::get<LoginDetail>(item.details).origin;
        BOOST_REQUIRE(origin && origin->client.name);
        BOOST_CHECK_EQUAL(origin->client.name->value(), "Desktop");
        BOOST_CHECK(origin->client.platform == ClientPlatform::Linux);
    }
    BOOST_CHECK(!(std::get<LoginDetail>(items[0].details).origin->source == std::get<LoginDetail>(items[1].details).origin->source));
}
