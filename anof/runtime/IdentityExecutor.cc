#include <anof/application/batch/BatchProgress.h>
#include <anof/application/identity/AccountService.h>
#include <anof/application/identity/ActivityService.h>
#include <anof/application/identity/IdentityService.h>
#include <anof/application/sharing/SaveSharedBatch.h>
#include <anof/application/sharing/ShareService.h>
#include <anof/runtime/AuthenticationLimiter.h>
#include <anof/runtime/CompletionPump.h>
#include <anof/runtime/IdentityExecutor.h>
#include <anof/runtime/VisitLimiter.h>
#include <anof/runtime/internal/FailedLoginWindow.h>
#include <anof/runtime/internal/ShutdownTrace.h>
#include <muduox/net/EventLoop.h>

#include <atomic>
#include <condition_variable>
#include <future>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace anof::runtime {
namespace {
enum class State { Active,
                   Cancelled,
                   Running,
                   Terminal };
enum class Phase { Read,
                   Password,
                   Final };
struct Control {
    std::atomic<State> state{ State::Active };
    std::uint64_t id;
    explicit Control(std::uint64_t value) : id(value) {}
};
class Handle final : public TaskHandle {
public:
    explicit Handle(std::shared_ptr<Control> value) : control_(std::move(value)) {}
    CancelBeforeStartResult cancelBeforeStart() noexcept override {
        auto expected = State::Active;
        if (control_->state.compare_exchange_strong(expected, State::Cancelled)) return CancelBeforeStartResult::Cancelled;
        return expected == State::Running ? CancelBeforeStartResult::AlreadyRunning : CancelBeforeStartResult::AlreadyTerminal;
    }
    std::uint64_t id() const noexcept override { return control_->id; }

private:
    std::shared_ptr<Control> control_;
};
/// 一个请求可多次往返元数据与密码线程，直到最终回调退出才归还名额。
struct Job {
    std::shared_ptr<Control> control;
    Phase phase;
    bool passwordRequest;
    bool ready = false;  // mutex 保护；也是 worker 数据向 loop 的发布屏障。
    bool failed = false;
    Job(std::shared_ptr<Control> c, Phase p, bool password) : control(std::move(c)), phase(p), passwordRequest(password) {}
    virtual ~Job() = default;
    virtual ErrorCode exceptionCode() const noexcept {
        return phase == Phase::Read ? ErrorCode::InternalError : ErrorCode::CommitOutcomeUnknown;
    }
    virtual void requestStop() noexcept {}
    virtual bool continueAfterItem(const std::function<void(UserId, bool)>&) { return false; }
    virtual bool guardUncertainWrite() const noexcept { return false; }
    virtual bool uncertainWrite() const noexcept { return false; }
    virtual void metadata(IdentityService&, AccountService&, ShareService*, VisitorService*, MetadataWorkerResources&) = 0;
    virtual bool admitPassword(AuthenticationLimiter&) { return true; }
    virtual bool cleanupBeforeFinal() const noexcept { return passwordRequest; }
    virtual void password(PasswordWorkerResources&) {}
    virtual void fail(ErrorCode) noexcept = 0;
    virtual void deliver() = 0;
};

/// 将阶段结果保留到最终交付，工作线程不直接调用请求回调。
template <class T>
struct TypedJob : Job {
    Completion<T> callback;
    Result<T> result{ ErrorCode::InternalError };
    TypedJob(std::shared_ptr<Control> c, Phase p, bool password, Completion<T> cb)
        : Job(std::move(c), p, password), callback(std::move(cb)) {}
    bool guardUncertainWrite() const noexcept override {
        return this->phase == Phase::Final && this->exceptionCode() == ErrorCode::CommitOutcomeUnknown;
    }
    bool uncertainWrite() const noexcept override {
        return !result && result.error().code == ErrorCode::CommitOutcomeUnknown;
    }
    void fail(ErrorCode error) noexcept override {
        result = error;
        this->failed = true;
    }
    void deliver() override {
        const auto previous = this->control->state.exchange(State::Terminal);
        if (previous == State::Cancelled)
            callback({ this->control->id, CancelledBeforeStart{} });
        else
            callback({ this->control->id, std::move(result) });
    }
};

/// 无需密码计算的身份或账户操作直接使用元数据线程。
template <class C, class T, bool Account = false>
struct SimpleJob final : TypedJob<T> {
    RequestContext context;
    C command;
    SimpleJob(std::shared_ptr<Control> c, RequestContext ctx, C cmd, Completion<T> cb)
        : TypedJob<T>(std::move(c), Phase::Final, false, std::move(cb)), context(std::move(ctx)), command(std::move(cmd)) {}
    ErrorCode exceptionCode() const noexcept override {
        constexpr bool writes = std::is_same_v<C, RevokeSessionCommand> || std::is_same_v<C, RevokeOtherSessionsCommand> ||
                                std::is_same_v<C, LogoutCommand> || std::is_same_v<C, CreateInviteCommand> || std::is_same_v<C, RevokeInviteCommand> ||
                                std::is_same_v<C, RevealInviteCommand> ||
                                std::is_same_v<C, DeleteInviteCommand> ||
                                std::is_same_v<C, UpdateDisplayNameCommand> || std::is_same_v<C, SetUserEnabledCommand> || std::is_same_v<C, SetQuotaLimitCommand>;
        return writes ? ErrorCode::CommitOutcomeUnknown : ErrorCode::InternalError;
    }
    void metadata(IdentityService& service, AccountService& accounts, ShareService*, VisitorService*, MetadataWorkerResources&) override {
        if constexpr (Account)
            this->result = accounts.execute(context, std::move(command));
        else
            this->result = service.execute(context, std::move(command));
    }
};
/// 把密码校验移出事务，最后再按原快照核准登录。
struct LoginJob final : TypedJob<LoginResult> {
    RequestId request;
    LoginCommand command;
    std::optional<PasswordSnapshot> snapshot;
    bool verified = false;
    std::optional<UtcTime> rejectedAt;
    LoginJob(std::shared_ptr<Control> c, RequestId id, LoginCommand cmd, Completion<LoginResult> cb)
        : TypedJob(std::move(c), Phase::Read, true, std::move(cb)), request(id), command(std::move(cmd)) {}
    void metadata(IdentityService& service, AccountService&, ShareService*, VisitorService*, MetadataWorkerResources&) override {
        if (phase == Phase::Read) {
            auto read = service.prepareLogin(command.login);
            if (!read)
                fail(read.error().code);
            else
                snapshot = std::move(read).value();
        } else
            result = service.completeLogin(request, command, snapshot, verified);
    }
    void password(PasswordWorkerResources& resources) override {
        auto checked = resources.hasher->verify(command.password, snapshot ? snapshot->encodedHash : resources.dummy);
        if (!checked)
            fail(checked.error().code);
        else {
            verified = checked.value();
            if (!verified && snapshot && snapshot->enabled)
                rejectedAt = std::chrono::time_point_cast<std::chrono::microseconds>(std::chrono::system_clock::now());
        }
    }
    /// 只有正常返回错误密码时才采样。移动客户端信息，不将验密材料传给后台。
    void sample(FailedLoginSink& sink) noexcept {
        if (!rejectedAt || failed || result || result.error().code != ErrorCode::InvalidCredentials || control->state.load() != State::Running) return;
        sink.offer({ snapshot->userId, { snapshot->passwordVersion, snapshot->authEpoch, snapshot->userRevision }, request, *rejectedAt, { command.mode, { command.source, std::move(command.client) } } });
    }
};
/// 先计算口令散列，再由注册事务核对邀请与账户条件。
struct RegisterJob final : TypedJob<UserProfile> {
    RequestId request;
    RegisterCommand command;
    std::optional<EncodedPasswordHash> hash;
    RegisterJob(std::shared_ptr<Control> c, RequestId id, RegisterCommand cmd, Completion<UserProfile> cb)
        : TypedJob(std::move(c), Phase::Password, true, std::move(cb)), request(id), command(std::move(cmd)) {}
    void metadata(IdentityService& service, AccountService&, ShareService*, VisitorService*, MetadataWorkerResources&) override { result = service.registerUser(request, command, std::move(*hash)); }
    void password(PasswordWorkerResources& resources) override {
        auto generated = resources.hasher->hash(command.password);
        if (!generated)
            fail(generated.error().code);
        else
            hash.emplace(std::move(generated).value());
    }
};
/// 验旧密码和计算新散列期间允许其他事务推进，写入前须复查版本。
struct ChangePasswordJob final : TypedJob<void> {
    RequestContext context;
    AccountCondition expected;
    AuthenticationSource source;
    std::optional<PasswordInput> currentPassword, newPassword;
    std::optional<PasswordChangePreparation> prepared;
    std::optional<EncodedPasswordHash> hash;
    ChangePasswordJob(std::shared_ptr<Control> c, RequestContext ctx, ChangePasswordCommand cmd, Completion<void> cb)
        : TypedJob(std::move(c), Phase::Read, true, std::move(cb)), context(std::move(ctx)), expected(std::move(cmd.expected)), source(cmd.source), currentPassword(std::move(cmd.currentPassword)), newPassword(std::move(cmd.newPassword)) {}
    bool cleanupBeforeFinal() const noexcept override { return false; }
    bool admitPassword(AuthenticationLimiter& limiter) override {
        return limiter.allow(source, prepared->login, std::chrono::steady_clock::now());
    }
    void metadata(IdentityService&, AccountService& service, ShareService*, VisitorService*, MetadataWorkerResources&) override {
        if (phase == Phase::Read) {
            auto value = service.preparePasswordChange(context, expected);
            if (!value)
                fail(value.error().code);
            else
                prepared.emplace(std::move(value).value());
        } else
            result = service.completePasswordChange(context, expected, *prepared, std::move(hash));
    }
    void password(PasswordWorkerResources& resources) override {
        auto verified = resources.hasher->verify(*currentPassword, prepared->password.encodedHash);
        currentPassword.reset();
        if (!verified) {
            newPassword.reset();
            fail(verified.error().code);
            return;
        }
        // 错密码也回到最终认证阶段；只有验证通过且未取消才计算新哈希。
        if (verified.value() && control->state.load() != State::Cancelled) {
            auto generated = resources.hasher->hash(*newPassword);
            if (!generated)
                fail(generated.error().code);
            else
                hash.emplace(std::move(generated).value());
        }
        newPassword.reset();
    }
};
/// 用操作者的密码授权注销，操作者与注销目标可能不同。
struct DeletionJob final : TypedJob<AccountDeletionStatus> {
    RequestContext context;
    RequestAccountDeletion command;
    std::optional<PasswordChangePreparation> prepared;
    bool verified = false;
    DeletionJob(std::shared_ptr<Control> task, RequestContext ctx, RequestAccountDeletion cmd, Completion<AccountDeletionStatus> cb)
        : TypedJob(std::move(task), Phase::Read, true, std::move(cb)), context(std::move(ctx)), command(std::move(cmd)) {}
    bool cleanupBeforeFinal() const noexcept override { return false; }
    bool admitPassword(AuthenticationLimiter& limiter) override {
        return limiter.allow(command.source, prepared->login, std::chrono::steady_clock::now());
    }
    void metadata(IdentityService&, AccountService& accounts, ShareService*, VisitorService*, MetadataWorkerResources&) override {
        if (phase == Phase::Final) {
            result = accounts.completeDeletion(context, command, *prepared, verified);
            return;
        }
        auto snapshot = accounts.prepareDeletion(context, command);
        if (!snapshot)
            fail(snapshot.error().code);
        else
            prepared.emplace(std::move(snapshot).value());
    }
    void password(PasswordWorkerResources& resources) override {
        auto secret = std::move(command.currentPassword);
        auto check = resources.hasher->verify(secret, prepared->password.encodedHash);
        if (!check)
            fail(check.error().code);
        else
            verified = check.value();
    }
};
// Each Final dispatch runs one target and returns to the owner loop for notification and scheduling.
/// 批次共用受理名额，每项单独提交，提前结束时保留已确定的结果。
template <class Command, class Id, class Success = std::monostate>
struct ManagementJob : TypedJob<BatchReply<Id, Success>> {
    using Reply = BatchReply<Id, Success>;
    using Base = TypedJob<Reply>;
    RequestContext context;
    Command command;
    BatchProgress<Id, Success> progress;
    std::optional<Principal> batchActor;
    std::optional<std::pair<UserId, bool>> notice;
    bool startedItem = false;
    bool unknown = false;

    ManagementJob(std::shared_ptr<Control> c, RequestContext ctx, Command cmd, Completion<Reply> cb)
        : Base(std::move(c), Phase::Read, std::is_same_v<Command, DeleteUsersBatch>, std::move(cb)),
          context(std::move(ctx)),
          command(std::move(cmd)),
          progress(command.targets.items().size()) {}

    bool cleanupBeforeFinal() const noexcept override { return false; }
    bool guardUncertainWrite() const noexcept override { return this->phase == Phase::Final; }
    bool uncertainWrite() const noexcept override { return unknown; }
    void requestStop() noexcept override { command.stop.requestStop(); }

    virtual Result<void> prepare(AccountService& accounts, ShareService*) {
        auto actor = accounts.batchAdministrator(context);
        if (!actor) return actor.error();
        batchActor = actor.value();
        return {};
    }
    virtual Result<Success> writeItem(IdentityService&, AccountService&, ShareService*, std::size_t index) = 0;

    void record(Result<Success> outcome) {
        unknown = !outcome && outcome.error().code == ErrorCode::CommitOutcomeUnknown;
        if constexpr (std::is_same_v<Id, UserId>) {
            if (unknown || outcome) notice.emplace(command.targets.items()[progress.size()].id, bool(outcome));
        }
        progress.record(command.targets, std::move(outcome));
        startedItem = false;
    }

    void metadata(IdentityService& identity, AccountService& accounts, ShareService* sharing, VisitorService*, MetadataWorkerResources&) override {
        if (this->phase == Phase::Read) {
            auto prepared = prepare(accounts, sharing);
            if (!prepared) this->fail(prepared.error().code);
            return;
        }
        if (progress.begin(command.targets, command.stop, std::chrono::steady_clock::now())) {
            startedItem = true;
            record(writeItem(identity, accounts, sharing, progress.size()));
        }
    }

    void fail(ErrorCode error) noexcept override {
        if (this->phase != Phase::Final) {
            Base::fail(error);
            return;
        }
        if (startedItem) record(error);
        progress.stop(command.targets, BatchStop::ServiceUnavailable);
    }

    bool continueAfterItem(const std::function<void(UserId, bool)>& observer) override {
        if (notice && observer) {
            try {
                observer(notice->first, notice->second);
            } catch (...) {
                command.stop.requestStop();
            }
        }
        notice.reset();
        if (progress.size() < command.targets.items().size()) return true;
        this->result = progress.take();
        return false;
    }
};
/// 预检和每个写事务分别排队。只有当前项真正进入执行时，异常才可能意味着提交未知。
struct SaveJob final : TypedJob<SaveSharedNodesReply> {
    SaveSharedBatch batch;
    bool started = false;
    bool unknown = false;

    SaveJob(std::shared_ptr<Control> c, RequestContext ctx, SaveSharedNodes cmd, Completion<SaveSharedNodesReply> cb)
        : TypedJob(std::move(c), Phase::Read, false, std::move(cb)), batch(ctx, std::move(cmd)) {}

    void requestStop() noexcept override { batch.requestStop(); }
    bool uncertainWrite() const noexcept override { return unknown; }
    void metadata(IdentityService&, AccountService&, ShareService*, VisitorService* visits, MetadataWorkerResources& r) override {
        auto* store = dynamic_cast<DriveMetadataStore*>(r.metadata.get());
        if (!store || !visits || !r.nodeIds) return fail(ErrorCode::InternalError);
        if (phase == Phase::Read) {
            auto check = batch.prepare(*store, *visits, *r.clock);
            if (!check) fail(check.error().code);
            return;
        }
        started = true;
        unknown = batch.step(*store, *visits, *r.clock, *r.nodeIds);
        started = false;
    }
    void fail(ErrorCode code) noexcept override {
        if (phase == Phase::Read) return TypedJob::fail(code);
        batch.failedDispatch(started);
    }
    bool continueAfterItem(const std::function<void(UserId, bool)>&) override {
        if (!batch.complete()) return true;
        result = batch.take();
        return false;
    }
};

/// 验密前只读取自有材料，密码错误也在复验当前授权后再交付。
struct OpenShareJob final : TypedJob<ShareExchange> {
    VisitorContext context;
    OpenShare command;
    std::optional<VisitPreparation> prior;
    bool verified = false;
    OpenShareJob(std::shared_ptr<Control> c, VisitorContext ctx, OpenShare cmd, Completion<ShareExchange> cb)
        : TypedJob(std::move(c), Phase::Read, bool(cmd.password), std::move(cb)), context(ctx), command(std::move(cmd)) {}
    bool cleanupBeforeFinal() const noexcept override { return false; }
    ErrorCode exceptionCode() const noexcept override { return ErrorCode::InternalError; }
    void metadata(IdentityService&, AccountService&, ShareService*, VisitorService* visits, MetadataWorkerResources&) override {
        if (!visits) return fail(ErrorCode::InternalError);
        if (phase == Phase::Read) {
            auto value = visits->prepare(context, command);
            if (!value) return fail(value.error().code);
            prior.emplace(std::move(value).value());
        } else
            result = visits->grant(context, command, *prior, verified);
    }
    void password(PasswordWorkerResources& resources) override {
        if (!prior || !prior->password || !command.password) return fail(ErrorCode::InternalError);
        auto secret = std::move(*command.password);
        auto value = resources.hasher->verify(secret, *prior->password);
        if (!value) return fail(value.error().code);
        verified = value.value();
    }
};
/// 短期令牌随任务移动，回调前不再持有读快照。
template <class C, class T>
struct VisitJob final : TypedJob<T> {
    VisitorContext context;
    C command;
    VisitJob(std::shared_ptr<Control> c, VisitorContext ctx, C cmd, Completion<T> cb)
        : TypedJob<T>(std::move(c), Phase::Final, false, std::move(cb)), context(ctx), command(std::move(cmd)) {}
    ErrorCode exceptionCode() const noexcept override { return ErrorCode::InternalError; }
    void metadata(IdentityService&, AccountService&, ShareService*, VisitorService* visits, MetadataWorkerResources&) override {
        if (!visits) return this->fail(ErrorCode::InternalError);
        this->result = visits->execute(context, command);
    }
};
/// 创建前的快照只留下身份。口令计算完成后再取最终写事务。
struct CreateShareJob final : TypedJob<ShareLink> {
    RequestContext context;
    CreateShare command;
    std::optional<Principal> owner;
    std::optional<EncodedPasswordHash> hash;
    CreateShareJob(std::shared_ptr<Control> c, RequestContext ctx, CreateShare cmd, Completion<ShareLink> cb)
        : TypedJob(std::move(c), Phase::Read, bool(cmd.password), std::move(cb)), context(std::move(ctx)), command(std::move(cmd)) {}
    bool cleanupBeforeFinal() const noexcept override { return false; }
    void metadata(IdentityService&, AccountService&, ShareService* shares, VisitorService*, MetadataWorkerResources&) override {
        if (!shares) return fail(ErrorCode::InternalError);
        if (phase == Phase::Read) {
            auto p = shares->prepare(context, command);
            if (!p) return fail(p.error().code);
            owner = p.value();
        } else
            result = shares->create(context, command, *owner, std::move(hash));
    }
    void password(PasswordWorkerResources& resources) override {
        auto secret = std::move(*command.password);
        auto generated = resources.hasher->hash(secret);
        if (!generated) return fail(generated.error().code);
        hash.emplace(std::move(generated).value());
    }
};
/// 查询和单条管理无需跨线程计算，只有写操作需要防范提交结果未知。
template <class C, class T>
struct ShareJob final : TypedJob<T> {
    RequestContext context;
    C command;
    ShareJob(std::shared_ptr<Control> c, RequestContext ctx, C cmd, Completion<T> cb)
        : TypedJob<T>(std::move(c), Phase::Final, false, std::move(cb)), context(std::move(ctx)), command(std::move(cmd)) {}
    ErrorCode exceptionCode() const noexcept override {
        return std::is_same_v<C, GetShare> || std::is_same_v<C, ListShares> ? ErrorCode::InternalError : ErrorCode::CommitOutcomeUnknown;
    }
    void metadata(IdentityService&, AccountService&, ShareService* shares, VisitorService*, MetadataWorkerResources&) override {
        if (!shares) return this->fail(ErrorCode::InternalError);
        this->result = shares->execute(context, std::move(command));
    }
};
/// 只允许分享者管理自己的链接，不要求管理员身份。
struct ShareBatchJob final : ManagementJob<ShareBatch, ShareId> {
    using ManagementJob::ManagementJob;
    Result<void> prepare(AccountService&, ShareService* shares) override {
        if (!shares) return ErrorCode::InternalError;
        auto p = shares->actor(context);
        if (!p) return p.error();
        batchActor = p.value();
        return {};
    }
    Result<std::monostate> writeItem(IdentityService&, AccountService&, ShareService* shares, std::size_t index) override {
        if (!shares) return ErrorCode::InternalError;
        auto id = command.targets.items()[index].id;
        auto status = command.action == ShareBatch::Action::Revoke ? shares->execute(context, RevokeShare{ id }, &*batchActor) : shares->execute(context, DeleteShareHistory{ id }, &*batchActor);
        if (!status) return status.error();
        return std::monostate{};
    }
};
struct DisableBatchJob final : ManagementJob<DisableUsersBatch, UserId> {
    using ManagementJob::ManagementJob;
    Result<std::monostate> writeItem(IdentityService&, AccountService& accounts, ShareService*, std::size_t index) override {
        const auto& item = command.targets.items()[index];
        auto outcome = accounts.execute(context, SetUserEnabledCommand{ item.id, item.expected, false }, &*batchActor);
        if (!outcome) return outcome.error();
        return std::monostate{};
    }
};
template <class Batch, class Command>
struct InviteBatchJob final : ManagementJob<Batch, InviteId> {
    using ManagementJob<Batch, InviteId>::ManagementJob;
    Result<std::monostate> writeItem(IdentityService& identity, AccountService&, ShareService*, std::size_t index) override {
        auto outcome = identity.execute(this->context, Command{ this->command.targets.items()[index].id }, &*this->batchActor);
        if (!outcome) return outcome.error();
        return std::monostate{};
    }
};
/// 复用本批的密码校验结果，每次注销仍需复核操作者资格。
struct DeleteBatchJob final : ManagementJob<DeleteUsersBatch, UserId, AccountDeletionStatus> {
    using ManagementJob::ManagementJob;
    std::optional<PasswordChangePreparation> snapshot;
    std::optional<VerifiedDeletionAdministrator> administratorProof;
    Result<void> prepare(AccountService& accounts, ShareService*) override {
        auto value = accounts.prepareBatchDeletion(context);
        if (!value) return value.error();
        snapshot.emplace(std::move(value).value());
        return {};
    }
    bool admitPassword(AuthenticationLimiter& limiter) override {
        return limiter.allow(command.source, snapshot->login, std::chrono::steady_clock::now());
    }
    void password(PasswordWorkerResources& resources) override {
        auto secret = std::move(command.currentPassword);
        auto verified = VerifiedDeletionAdministrator::verify(*resources.hasher, secret, snapshot->password);
        snapshot.reset();
        if (!verified)
            fail(verified.error().code);
        else
            administratorProof.emplace(std::move(verified).value());
    }
    Result<AccountDeletionStatus> writeItem(IdentityService&, AccountService& accounts, ShareService*, std::size_t index) override {
        return accounts.completeBatchDeletion(context, command.targets.items()[index], *administratorProof);
    }
};

IdentityExecutorOptions checked(IdentityExecutorOptions value) {
    if (!value.maxOutstanding || value.maxOutstanding > 128 || !value.maxPasswordRequests ||
        value.maxPasswordRequests > 8 || value.maxPasswordRequests > value.maxOutstanding)
        throw std::invalid_argument("Invalid identity executor capacity");
    return value;
}
}  // namespace

/// 所属循环分配名额和切换阶段，密码线程只接收已移交的任务。
struct IdentityExecutor::Impl final : FailedLoginSink {
    internal::FailedLoginWindow samples;
    void offer(FailedLoginSample sample) noexcept override {
        if (state != MetadataExecutorState::Ready) return;
        try {
            samples.admit(sample.subject, sample.login.origin.source, std::chrono::steady_clock::now(), [&] {
                auto write = [value = std::move(sample)](MetadataWorkerResources& resources) {
                    resources.needsFreshConnection = true;
                    auto saved = recordFailedLogin(*resources.metadata, value);
                    resources.needsFreshConnection = !saved && saved.error().code == ErrorCode::CommitOutcomeUnknown;
                    return saved;
                };
                auto accepted = metadata.submitOperation(std::move(write), [this](TaskCompletion<void>) {
                    samples.complete();
                    if (state == MetadataExecutorState::Stopping) pump.notify();
                });
                return std::holds_alternative<AcceptedTask>(accepted);
            });
        } catch (...) {
            // 采样是尽力而为的旁路，分配或入队失败不改变认证结果。
        }
    }
    muduox::net::EventLoop& loop;
    MetadataExecutor& metadata;
    IdentityExecutorOptions options;
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::shared_ptr<Job>> jobs;  // loop 独占，固定槽；工作线程仅持有自己的 shared_ptr。
    std::vector<std::shared_ptr<Job>> passwords;
    std::size_t head = 0, count = 0, outstanding = 0, passwordCount = 0;
    std::uint64_t nextId = 1;
    bool stopping = false, startupAvailable = false, startupDelivered = false, workerFinished = false;
    MetadataExecutorState state = MetadataExecutorState::Created;
    Result<void> startupResult;
    MetadataExecutor::Started onStarted;
    MetadataExecutor::Stopped onStopped;
    std::function<void(UserId, bool)> userDisabled;
    std::thread worker;
    std::promise<void> exitPromise;
    std::future<void> exited = exitPromise.get_future();
    AuthenticationLimiter limiter;
    VisitLimiter visitLimiter;
    std::chrono::steady_clock::time_point nextCleanup{};  // 仅 metadata worker 使用。
    CompletionPump pump;
    Impl(muduox::net::EventLoop& owner, MetadataExecutor& executor, IdentityExecutorOptions limits)
        : loop(owner), metadata(executor), options(checked(limits)), jobs(options.maxOutstanding), passwords(options.maxPasswordRequests), pump(owner, [this] { return drain(); }, [this] { finish(); }) {}
    void publish(std::shared_ptr<Job> job) noexcept {
        {
            std::lock_guard<std::mutex> lock(mutex);
            job->ready = true;
        }
        job.reset();  // worker 不在发布后继续持有任务，闭包与容量由 loop 统一归还。
        pump.notify();
    }
    void startup(Result<void> result) noexcept {
        {
            std::lock_guard<std::mutex> lock(mutex);
            startupResult = result;
            startupAvailable = true;
            if (!result) stopping = true;
        }
        pump.notify();
    }
    void work(Factory factory) noexcept {
        bool registered = false;
        try {
            exitPromise.set_value_at_thread_exit();
            registered = true;
        } catch (...) {
        }
        if (!registered) {
            factory = {};
            startup(ErrorCode::InternalError);
        } else {
            try {
                auto opened = factory();
                factory = {};
                if (!opened)
                    startup(opened.error());
                else if (!opened.value().hasher)
                    startup(ErrorCode::InternalError);
                else {
                    auto resources = std::move(opened).value();
                    startup({});
                    for (;;) {
                        std::shared_ptr<Job> job;
                        {
                            std::unique_lock<std::mutex> lock(mutex);
                            changed.wait(lock, [this] { return stopping || count; });
                            if (!count) break;
                            job = std::move(passwords[head]);
                            head = (head + 1) % passwords.size();
                            --count;
                        }
                        if (job->control->state.load() != State::Cancelled) {
                            try {
                                job->password(resources);
                            } catch (...) {
                                job->fail(ErrorCode::InternalError);
                            }
                        }
                        publish(std::move(job));
                    }
                }
            } catch (...) {
                factory = {};
                startup(ErrorCode::InternalError);
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            workerFinished = true;
        }
        internal::shutdownTrace("identity", "worker_final_notify", &pump);
        pump.notify();
        internal::shutdownTrace("identity", "worker_returning", &pump);
        if (!registered) exitPromise.set_value();
    }

    /// 将当前任务交给密码线程，仍占用原有请求名额。
    void queuePassword(const std::shared_ptr<Job>& job) noexcept {
        {
            std::lock_guard<std::mutex> lock(mutex);
            passwords[(head + count) % passwords.size()] = job;
            ++count;
        }
        changed.notify_one();
    }

    /// 在元数据线程继续当前阶段，先前的密码运算不持有这里的事务。
    void queueMetadata(const std::shared_ptr<Job>& job) noexcept {
        try {
            auto submission = metadata.submitOperation([this, job](MetadataWorkerResources& resources) -> Result<void> {
                if (job->phase == Phase::Final) {
                    auto expected = State::Active;
                    if (!job->control->state.compare_exchange_strong(expected, State::Running) && expected != State::Running) return {};
                } else if (job->control->state.load() == State::Cancelled) return {};
                if (!resources.identity || !resources.identity->ids || !resources.identity->issuer || !resources.identity->invites)
                    return ErrorCode::InternalError;
                IdentityService service(*resources.metadata, *resources.clock, *resources.identity->ids,
                                        *resources.identity->issuer, *resources.identity->invites,
                                        resources.identity->protection.get(), options.sessions);
                // 登录触发有界清理，独立短事务；不会持有事务等待密码。
                if (job->cleanupBeforeFinal() && job->phase == Phase::Final) {
                    const auto now = std::chrono::steady_clock::now();
                    if (now >= nextCleanup) {
                        nextCleanup = now + std::chrono::minutes(1);
                        auto cleaned = service.cleanupSessions();
                        if (!cleaned) return cleaned.error();
                    }
                }
                AccountService accounts(*resources.metadata, *resources.clock);
                if (job->guardUncertainWrite()) resources.needsFreshConnection = true;
                std::optional<ShareService> sharing;
                if (resources.identity->shares)
                    sharing.emplace(*resources.metadata, *resources.clock, *resources.identity->shares,
                                    resources.identity->sharing, &resources.identity->visits);
                std::optional<VisitorService> visits;
                if (sharing)
                    visits.emplace(*resources.metadata, *resources.clock, *resources.identity->shares,
                                   resources.identity->visits, resources.identity->sharing);
                job->metadata(service, accounts, sharing ? &*sharing : nullptr, visits ? &*visits : nullptr, resources);
                if (job->guardUncertainWrite()) resources.needsFreshConnection = job->uncertainWrite();
                return {}; }, [this, job](TaskCompletion<void> completion) {
                if (auto result = std::get_if<Result<void>>(&completion.outcome)) {
                    if (!*result) job->fail(result->error().code);
                } else job->fail(ErrorCode::Retryable);
                publish(job); }, job->exceptionCode());
            if (std::holds_alternative<SubmitError>(submission)) {
                job->fail(ErrorCode::Retryable);
                publish(job);
            }
        } catch (...) {
            job->fail(ErrorCode::InternalError);
            publish(job);
        }
    }

    /// 在所属循环分派后续阶段或交付终态，返回是否仍有结果待处理。
    bool drain() noexcept {
        loop.assertInLoopThread();
        bool report;
        Result<void> result;
        {
            std::lock_guard<std::mutex> lock(mutex);
            report = startupAvailable && !startupDelivered;
            if (report) {
                startupDelivered = true;
                result = startupResult;
            }
        }
        if (report) {
            if (!result)
                state = MetadataExecutorState::Stopping;
            else if (state == MetadataExecutorState::Starting)
                state = MetadataExecutorState::Ready;
            auto callback = std::move(onStarted);
            try {
                if (callback) callback(result);
            } catch (...) {
                stop();
            }
        }
        std::size_t drained = 0;
        for (auto& slot : jobs) {
            if (drained == 32) return true;
            if (!slot) continue;
            bool ready;
            {
                std::lock_guard<std::mutex> lock(mutex);
                ready = slot->ready;
                slot->ready = false;
            }
            if (!ready) continue;
            ++drained;
            auto job = slot;
            if (!job->failed && job->control->state.load() != State::Cancelled && job->phase != Phase::Final) {
                if (job->phase == Phase::Read && job->passwordRequest) {
                    try {
                        if (!job->admitPassword(limiter)) job->fail(ErrorCode::RateLimited);
                    } catch (...) {
                        job->fail(ErrorCode::InternalError);
                    }
                    if (job->failed)
                        publish(job);
                    else {
                        job->phase = Phase::Password;
                        queuePassword(job);
                    }
                } else {
                    job->phase = Phase::Final;
                    queueMetadata(job);
                }
            } else if (!job->failed && job->control->state.load() != State::Cancelled &&
                       job->continueAfterItem(userDisabled)) {
                queueMetadata(job);
            } else {
                try {
                    if (auto* login = dynamic_cast<LoginJob*>(job.get())) login->sample(*this);
                    job->deliver();
                } catch (...) {
                }
                // 完成及闭包销毁后才归还外层名额，防止回调重入绕开限制。
                const bool password = job->passwordRequest;
                // 回调可能重入提交，必须等它返回后再释放请求和密码名额。
                slot.reset();
                job.reset();
                --outstanding;
                if (password) --passwordCount;
            }
        }
        return false;  // notify 在 drain 期间发生时，pump 自身负责再次唤醒。
    }

    /// 等待请求和密码线程都退出后再通知上层停机。
    void finish() noexcept {
        if (state != MetadataExecutorState::Stopping || outstanding || !samples.idle() || !pump.idle()) return;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!workerFinished || !startupDelivered) return;
        }
        if (exited.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            internal::shutdownTrace("identity", "exit_future_pending", &pump);
            return;
        }
        internal::shutdownTrace("identity", "exit_future_ready", &pump);
        if (worker.joinable()) worker.join();
        state = MetadataExecutorState::Stopped;
        internal::shutdownTrace("identity", "stopped", &pump);
        auto callback = std::move(onStopped);
        try {
            if (callback) callback();
        } catch (...) {
        }
    }

    /// 关闭准入并请求在途批次停下，已开始的密码计算仍需等待。
    void stop() {
        loop.assertInLoopThread();
        if (state == MetadataExecutorState::Stopped || state == MetadataExecutorState::Stopping) return;
        if (state == MetadataExecutorState::Created) {
            state = MetadataExecutorState::Stopped;
            return;
        }
        internal::shutdownTrace("identity", "stop_requested", &pump);
        state = MetadataExecutorState::Stopping;
        for (const auto& job : jobs)
            if (job) {
                job->requestStop();
                auto expected = State::Active;
                job->control->state.compare_exchange_strong(expected, State::Cancelled);
            }
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
        }
        changed.notify_one();
        pump.notify();
    }
    template <class J, class Context, class Command, class T>
    TaskSubmission submit(Context context, Command command, Completion<T> callback) {
        loop.assertInLoopThread();
        if (state != MetadataExecutorState::Ready) return SubmitError::Stopping;
        if (!callback || nextId == std::numeric_limits<std::uint64_t>::max()) return SubmitError::InternalError;
        bool password = std::is_same_v<J, LoginJob> || std::is_same_v<J, RegisterJob> ||
                        std::is_same_v<J, ChangePasswordJob> || std::is_same_v<J, DeletionJob> ||
                        std::is_same_v<J, DeleteBatchJob>;
        if constexpr (std::is_same_v<J, CreateShareJob> || std::is_same_v<J, OpenShareJob>) password = bool(command.password);
        if constexpr (std::is_same_v<J, OpenShareJob>) {
            try {
                if (!visitLimiter.allow(command.source, command.id, std::chrono::steady_clock::now())) return SubmitError::RateLimited;
            } catch (const std::bad_alloc&) {
                return SubmitError::InternalError;
            }
        }
        if (outstanding == jobs.size() || (password && passwordCount == options.maxPasswordRequests)) return SubmitError::QueueFull;
        try {
            if constexpr (std::is_same_v<J, LoginJob> || std::is_same_v<J, RegisterJob>)
                if (!limiter.allow(command.source, command.login, std::chrono::steady_clock::now()))
                    return SubmitError::RateLimited;
            auto control = std::make_shared<Control>(nextId);
            auto handle = std::make_unique<Handle>(control);
            auto job = std::make_shared<J>(control, std::move(context), std::move(command), std::move(callback));
            for (auto& slot : jobs)
                if (!slot) {
                    slot = job;
                    break;
                }
            ++nextId;
            ++outstanding;
            if (password) ++passwordCount;
            if (job->phase == Phase::Password)
                queuePassword(job);
            else
                queueMetadata(job);
            return AcceptedTask{ std::move(handle) };
        } catch (...) {
            return SubmitError::InternalError;
        }
    }
};
IdentityExecutor::IdentityExecutor(muduox::net::EventLoop& loop, MetadataExecutor& metadata, IdentityExecutorOptions options)
    : impl_(std::make_unique<Impl>(loop, metadata, options)) {}
IdentityExecutor::~IdentityExecutor() {
    impl_->loop.assertInLoopThread();
    if (impl_->worker.joinable() || impl_->outstanding) std::terminate();
}
Result<void> IdentityExecutor::start(Factory factory, MetadataExecutor::Started started, MetadataExecutor::Stopped stoppedCallback) {
    auto& self = *impl_;
    self.loop.assertInLoopThread();
    if (!factory || self.state != MetadataExecutorState::Created || self.metadata.snapshot().state != MetadataExecutorState::Ready)
        return ErrorCode::InvalidArgument;
    self.onStarted = std::move(started);
    self.onStopped = std::move(stoppedCallback);
    self.state = MetadataExecutorState::Starting;
    try {
        self.worker = std::thread([&self, factory = std::move(factory)]() mutable { self.work(std::move(factory)); });
    } catch (...) {
        self.state = MetadataExecutorState::Stopped;
        self.onStarted = {};
        self.onStopped = {};
        return ErrorCode::InternalError;
    }
    return {};
}
void IdentityExecutor::requestStop() { impl_->stop(); }
bool IdentityExecutor::stopped() const {
    impl_->loop.assertInLoopThread();
    return impl_->state == MetadataExecutorState::Stopped;
}
TaskSubmission IdentityExecutor::submit(RequestId id, RegisterCommand command, Completion<UserProfile> callback) {
    return impl_->submit<RegisterJob>(id, std::move(command), std::move(callback));
}
TaskSubmission IdentityExecutor::submit(RequestId id, LoginCommand command, Completion<LoginResult> callback) {
    return impl_->submit<LoginJob>(id, std::move(command), std::move(callback));
}
TaskSubmission IdentityExecutor::submit(RequestContext context, ChangePasswordCommand command, Completion<void> callback) {
    return impl_->submit<ChangePasswordJob>(std::move(context), std::move(command), std::move(callback));
}
#define ANOF_ACCOUNT_SUBMIT(Command, ...)                                                                                         \
    TaskSubmission IdentityExecutor::submit(RequestContext context, Command command, Completion<__VA_ARGS__> callback) {          \
        return impl_->submit<SimpleJob<Command, __VA_ARGS__, true>>(std::move(context), std::move(command), std::move(callback)); \
    }
ANOF_ACCOUNT_SUBMIT(UpdateDisplayNameCommand, UserProfile)
ANOF_ACCOUNT_SUBMIT(GetUserCommand, AdminUserView)
ANOF_ACCOUNT_SUBMIT(GetAccountDeletion, AccountDeletionStatus)
ANOF_ACCOUNT_SUBMIT(ListDeletions, BoundDeletionPage)
TaskSubmission IdentityExecutor::submit(RequestContext context, RequestAccountDeletion command, Completion<AccountDeletionStatus> callback) {
    if (!callback) return SubmitError::InternalError;
    const auto* condition = std::get_if<UserCondition>(&command.expected);
    auto target = condition ? std::optional<UserId>{ condition->id } : std::nullopt;
    return impl_->submit<DeletionJob>(std::move(context), std::move(command),
                                      Completion<AccountDeletionStatus>{ [this, target, cb = std::move(callback)](auto completion) {
                                          auto result = std::get_if<Result<AccountDeletionStatus>>(&completion.outcome);
                                          if (target && result && impl_->userDisabled && (*result || result->error().code == ErrorCode::CommitOutcomeUnknown))
                                              impl_->userDisabled(*target, bool(*result));
                                          cb(std::move(completion));
                                      } });
}
void IdentityExecutor::setUserDisabledObserver(std::function<void(UserId, bool)> observer) {
    impl_->loop.assertInLoopThread();
    impl_->userDisabled = std::move(observer);
}
TaskSubmission IdentityExecutor::submit(RequestContext context, SetUserEnabledCommand command, Completion<AdminUserView> callback) {
    if (!callback) return SubmitError::InternalError;
    const bool disabling = !command.enabled;
    return impl_->submit<SimpleJob<SetUserEnabledCommand, AdminUserView, true>>(std::move(context), std::move(command),
                                                                                Completion<AdminUserView>{ [this, disabling, user = command.id, callback = std::move(callback)](auto completion) {
                                                                                    // 未知提交也提示协调器读取持久标志；通知不替代事务判断。
                                                                                    if (disabling && impl_->userDisabled) {
                                                                                        auto* result = std::get_if<Result<AdminUserView>>(&completion.outcome);
                                                                                        if (result && (*result || result->error().code == ErrorCode::CommitOutcomeUnknown))
                                                                                            impl_->userDisabled(user, bool(*result));
                                                                                    }
                                                                                    callback(std::move(completion));
                                                                                } });
}
ANOF_ACCOUNT_SUBMIT(GetQuotaCommand, ManagedQuota)
ANOF_ACCOUNT_SUBMIT(SetQuotaLimitCommand, ManagedQuota)
TaskSubmission IdentityExecutor::submit(RequestContext ctx, SaveSharedNodes cmd, Completion<SaveSharedNodesReply> cb) {
    return impl_->submit<SaveJob>(ctx, std::move(cmd), std::move(cb));
}
TaskSubmission IdentityExecutor::submit(VisitorContext ctx, OpenShare cmd, Completion<ShareExchange> cb) {
    return impl_->submit<OpenShareJob>(ctx, std::move(cmd), std::move(cb));
}
TaskSubmission IdentityExecutor::submit(VisitorContext ctx, ShareAccess cmd, Completion<ShareVisit> cb) {
    return impl_->submit<VisitJob<ShareAccess, ShareVisit>>(ctx, std::move(cmd), std::move(cb));
}
TaskSubmission IdentityExecutor::submit(VisitorContext ctx, ListSharedChildren cmd, Completion<Page<SharedNode, ChildPosition>> cb) {
    return impl_->submit<VisitJob<ListSharedChildren, Page<SharedNode, ChildPosition>>>(ctx, std::move(cmd), std::move(cb));
}
TaskSubmission IdentityExecutor::submit(RequestContext context, ShareBatch command, Completion<BatchReply<ShareId>> callback) {
    return impl_->submit<ShareBatchJob>(context, std::move(command), std::move(callback));
}
TaskSubmission IdentityExecutor::submit(RequestContext context, DeleteShareHistory command, Completion<void> callback) {
    return impl_->submit<ShareJob<DeleteShareHistory, void>>(context, std::move(command), std::move(callback));
}
TaskSubmission IdentityExecutor::submit(RequestContext context, RevokeShare command, Completion<void> callback) {
    return impl_->submit<ShareJob<RevokeShare, void>>(context, std::move(command), std::move(callback));
}
TaskSubmission IdentityExecutor::submit(RequestContext context, RevealShare command, Completion<ShareLink> callback) {
    return impl_->submit<ShareJob<RevealShare, ShareLink>>(context, std::move(command), std::move(callback));
}
TaskSubmission IdentityExecutor::submit(RequestContext context, ListShares command, Completion<Page<ShareInfo, SharePosition>> callback) {
    return impl_->submit<ShareJob<ListShares, Page<ShareInfo, SharePosition>>>(context, std::move(command), std::move(callback));
}
TaskSubmission IdentityExecutor::submit(RequestContext context, GetShare command, Completion<ShareInfo> callback) {
    return impl_->submit<ShareJob<GetShare, ShareInfo>>(context, std::move(command), std::move(callback));
}
TaskSubmission IdentityExecutor::submit(RequestContext context, CreateShare command, Completion<ShareLink> callback) {
    return impl_->submit<CreateShareJob>(context, std::move(command), std::move(callback));
}
TaskSubmission IdentityExecutor::submit(RequestContext context, DeleteUsersBatch command, Completion<BatchReply<UserId, AccountDeletionStatus>> callback) {
    return impl_->submit<DeleteBatchJob>(context, std::move(command), std::move(callback));
}
TaskSubmission IdentityExecutor::submit(RequestContext context, DisableUsersBatch command, Completion<BatchReply<UserId>> callback) {
    return impl_->submit<DisableBatchJob>(context, std::move(command), std::move(callback));
}
TaskSubmission IdentityExecutor::submit(RequestContext context, RevokeInvitesBatch command, Completion<BatchReply<InviteId>> callback) {
    return impl_->submit<InviteBatchJob<RevokeInvitesBatch, RevokeInviteCommand>>(context, std::move(command), std::move(callback));
}
TaskSubmission IdentityExecutor::submit(RequestContext context, DeleteInvitesBatch command, Completion<BatchReply<InviteId>> callback) {
    return impl_->submit<InviteBatchJob<DeleteInvitesBatch, DeleteInviteCommand>>(context, std::move(command), std::move(callback));
}
#undef ANOF_ACCOUNT_SUBMIT
#define ANOF_IDENTITY_SUBMIT(Command, ...)                                                                                  \
    TaskSubmission IdentityExecutor::submit(RequestContext context, Command command, Completion<__VA_ARGS__> callback) {    \
        return impl_->submit<SimpleJob<Command, __VA_ARGS__>>(std::move(context), std::move(command), std::move(callback)); \
    }
ANOF_IDENTITY_SUBMIT(LogoutCommand, void)
ANOF_IDENTITY_SUBMIT(ListSessionsCommand, ActiveSessionList)
ANOF_IDENTITY_SUBMIT(RevokeSessionCommand, void)
ANOF_IDENTITY_SUBMIT(RevokeOtherSessionsCommand, void)
ANOF_IDENTITY_SUBMIT(GetMeCommand, CurrentUserView)
ANOF_IDENTITY_SUBMIT(CreateInviteCommand, CreatedInvite)
ANOF_IDENTITY_SUBMIT(RevealInviteCommand, RevealedInvite)
ANOF_IDENTITY_SUBMIT(DeleteInviteCommand, void)
ANOF_IDENTITY_SUBMIT(RevokeInviteCommand, void)
ANOF_IDENTITY_SUBMIT(ListSpacesCommand, std::vector<SpaceView>)
ANOF_IDENTITY_SUBMIT(GetNodeCommand, NodeDetails)
#undef ANOF_IDENTITY_SUBMIT
}  // namespace anof::runtime
