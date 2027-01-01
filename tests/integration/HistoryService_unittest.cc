// 以真实 SQLite 重开、提交故障和受控时钟验证记录删除与后续的上传、邀请及清理。
#define BOOST_TEST_MODULE HistoryServiceIntegration
#include <anof/application/browse/BrowseService.h>
#include <anof/application/drive/CreateDirectory.h>
#include <anof/application/drive/DriveService.h>
#include <anof/application/identity/AccountDeletionCleanup.h>
#include <anof/application/identity/IdentityService.h>
#include <anof/application/ports/HistoryDeletion.h>
#include <anof/application/sharing/ShareService.h>
#include <anof/application/transfer/TransferRecovery.h>
#include <anof/application/transfer/UploadService.h>
#include <anof/infrastructure/persistence/sqlite/tests/DeletionFixture.h>
#include <anof/infrastructure/system/LinuxInstanceLock.h>
#include <anof/runtime/HistoryDeletionExecutor.h>
#include <anof/runtime/InstanceIdentity.h>
#include <anof/runtime/UploadExecutor.h>
#include <muduox/net/EventLoop.h>
#include <tests/integration/FaultFixtureFiles.h>
#include <tests/integration/TransferFaultStore.h>
#include <tests/support/EventLoopWait.h>
#include <tests/support/InviteHistoryFixture.h>

#include <boost/test/unit_test.hpp>

using namespace anof;
using namespace anof::runtime;
using anof::infrastructure::sqlite::testing::bootstrapId;
namespace {
template <class T>
T take(Result<T> result) {
    if (!result) BOOST_FAIL("unexpected error " << static_cast<int>(result.error().code));
    return std::move(result).value();
}
template <class T>
void rejected(Result<T> result, ErrorCode expected) {
    BOOST_REQUIRE(!result);
    BOOST_CHECK(result.error().code == expected);
}
const auto one = PageSize::from(1).value();
const auto freeBytes = ByteCount::from(1048576).value();

/// 管理员和成员使用不同会话。元数据连接可以重开，时间不随测试执行速度变化。
struct History : infrastructure::sqlite::testing::DeletionFixture {
    anof::testing::InviteClock clock;
    RequestContext member{ accounts.memberSession, bootstrapId<RequestId>(1) };
    RequestContext admin{ { SessionDigest(std::array<std::uint8_t, 32>{ 2 }), CredentialMode::Bearer }, bootstrapId<RequestId>(2) };
    MetadataWorkerResources resources = take(makeInstanceMetadataResources(database()));
    UploadSettings options;
    History() {
        clock.time = accounts.now;
        options.capacity.recordsUser = options.capacity.recordsInstance = UploadRecordLimit::from(1).value();
        options.pruneBatch = one;
        options.time.retention = UploadDays::from(1).value();
        auto tx = take(resources.metadata->beginWrite());
        BOOST_REQUIRE(tx->sessions().insert({ admin.credential.digest, accounts.administrator, {}, CredentialMode::Bearer, clock.now(), clock.now() + std::chrono::hours(1), LoginOrigin{ AuthenticationSource::ipv4({ 192, 0, 2, 1 }), {} } }));
        BOOST_REQUIRE(tx->commit());
    }
    AccountDeletionStore& store() { return dynamic_cast<AccountDeletionStore&>(*resources.metadata); }
    UploadService uploads() { return { store(), clock, *resources.transferIds, *resources.nodeIds, *resources.contentIds, {}, options }; }
    BrowseService browse() { return { store(), clock, *resources.nodeIds }; }
    CreateUploadCommand command(unsigned n) {
        return { bootstrapId<OperationId>(n), { accounts.privateSpace, { bootstrapId<NodeId>(10), "sample" }, FileLength::from(4).value(), {} } };
    }
    Upload cancelled(unsigned n) {
        auto service = uploads();
        auto item = take(service.create(member, command(n), freeBytes, {}));
        return take(service.cancel(member, item.upload.id));
    }
    void erase(const Upload& u) { BOOST_REQUIRE(browse().execute(member, DeleteUploadHistoryCommand{ u.id })); }
    bool evidence(const Upload& u) {
        auto read = take(store().beginTransferRead());
        return take(dynamic_cast<UploadDeletionReader&>(read->uploads()).deletionById(u.userId, u.id)).has_value();
    }
    void reopen() { BOOST_REQUIRE(resources.reopenConnection()); }
    void insertInvites() {
        anof::testing::InviteSample sample;
        sample.admin = accounts.administrator;
        sample.clock.time = clock.now();
        auto tx = take(store().beginWrite());
        for (std::uint8_t i = 2; i <= 4; ++i) BOOST_REQUIRE(tx->invites().insert(sample.pageRow(i)));
        BOOST_REQUIRE(tx->commit());
    }
};
}  // namespace

// 删除提交释放个人与全局名额，保留未清理文件的代次和预留，所有用户入口均不可见。
BOOST_FIXTURE_TEST_CASE(capacity_replay_and_pending_cleanup, History) {
    auto item = cancelled(1);
    auto id = item.id;
    rejected(uploads().create(member, command(2), freeBytes, {}), ErrorCode::UserUploadRecordLimit);
    rejected(browse().execute(admin, DeleteUploadHistoryCommand{ id }), ErrorCode::NotFound);
    BOOST_REQUIRE(take(uploads().findReplay(member, command(1))));
    erase(item);
    reopen();
    rejected(browse().execute(member, DeleteUploadHistoryCommand{ id }), ErrorCode::NotFound);
    rejected(browse().execute(member, FindUploadHistoryCommand{ item.clientUploadId }), ErrorCode::NotFound);
    rejected(uploads().get(member, id), ErrorCode::NotFound);
    rejected(uploads().view(member, id), ErrorCode::NotFound);
    rejected(uploads().cancel(member, id), ErrorCode::NotFound);
    rejected(uploads().preparePatch(member, { id, {}, ByteCount::from(1).value() }), ErrorCode::NotFound);
    rejected(uploads().acceptComplete(member, { id, {} }), ErrorCode::NotFound);
    for (bool changed : { false, true }) {
        auto cmd = command(1);
        if (changed) cmd.parameters.target.name = "other";
        rejected(uploads().findReplay(member, cmd), ErrorCode::UploadKeyConflict);
        rejected(uploads().create(member, cmd, {}, {}), ErrorCode::UploadKeyConflict);
    }
    BOOST_CHECK(take(uploads().read(id)).generation == item.generation);
    BOOST_CHECK_EQUAL(take(take(store().beginTransferRead())->storage().get()).reserved.value(), 4);
    auto next = take(uploads().create(member, command(2), freeBytes, {}));
    rejected(browse().execute(member, DeleteUploadHistoryCommand{ next.upload.id }), ErrorCode::UploadStateConflict);
    BOOST_REQUIRE(auditTransferMetadata(store(), clock.now()));
    BOOST_REQUIRE(uploads().confirmCleanup(id, item.generation));
    rejected(uploads().read(id), ErrorCode::NotFound);
    BOOST_CHECK(evidence(item));
    BOOST_REQUIRE(auditTransferMetadata(store(), clock.now()));
}

// 提交前后分别丢失回执，用新连接确认结果，不根据错误码补写删除。
BOOST_FIXTURE_TEST_CASE(uncertain_delete_and_cleanup, History) {
    auto item = cancelled(1);
    for (bool committed : { false, true }) {
        test::CommitFault fault;
        fault.afterCommit = committed;
        fault.armed = true;
        {
            test::TransferFaultStore connection(take(resources.reopenTransfer()), fault);
            BrowseService service(connection, clock, *resources.nodeIds);
            rejected(service.execute(member, DeleteUploadHistoryCommand{ item.id }), ErrorCode::CommitOutcomeUnknown);
        }
        BOOST_CHECK_EQUAL(fault.calls.load(), 1U);
        reopen();
        BOOST_CHECK(evidence(item) == committed);
        BOOST_CHECK(take(uploads().read(item.id)).cleanupPending);
    }
    test::CommitFault fault;
    fault.armed = true;
    fault.afterCommit = false;
    {
        test::TransferFaultStore connection(take(resources.reopenTransfer()), fault);
        UploadService service(connection, clock, *resources.transferIds, *resources.nodeIds, *resources.contentIds, {}, options);
        rejected(service.confirmCleanup(item.id, item.generation), ErrorCode::CommitOutcomeUnknown);
    }
    reopen();
    BOOST_REQUIRE(forgetTerminalUploads(store(), *item.forgetAfter, one, {}, PruneOrder::EvidenceFirst));
    BOOST_CHECK(evidence(item));
    BOOST_REQUIRE(uploads().confirmCleanup(item.id, item.generation));
    BOOST_REQUIRE(forgetTerminalUploads(store(), *item.forgetAfter, one, {}, PruneOrder::EvidenceFirst));
    BOOST_CHECK(!evidence(item));
    BOOST_CHECK(take(uploads().create(member, command(1), freeBytes, {})).inserted);
}

// 过期的普通记录与防重键共享一次预算，批量为一时两轮分别推进。
BOOST_FIXTURE_TEST_CASE(single_row_pruning, History) {
    auto a = cancelled(1);
    erase(a);
    BOOST_REQUIRE(uploads().confirmCleanup(a.id, a.generation));
    auto b = cancelled(2);
    BOOST_REQUIRE(uploads().confirmCleanup(b.id, b.generation));
    BOOST_REQUIRE(forgetTerminalUploads(store(), *b.forgetAfter, one, {}, PruneOrder::EvidenceFirst));
    BOOST_CHECK(!evidence(a));
    BOOST_CHECK(uploads().read(b.id));
    BOOST_REQUIRE(forgetTerminalUploads(store(), *b.forgetAfter, one, {}, PruneOrder::RecordsFirst));
    rejected(uploads().read(b.id), ErrorCode::NotFound);
}

// 注销遇到剩余文件责任不能遗忘键。每次只清一批，最后才允许推进私有树。
BOOST_FIXTURE_TEST_CASE(account_cleanup_is_bounded, History) {
    auto a = cancelled(1);
    erase(a);
    BOOST_REQUIRE(uploads().confirmCleanup(a.id, a.generation));
    auto b = cancelled(2);
    erase(b);
    auto tx = take(store().beginDeletionWrite());
    auto task = take(tx->deletions().accept({ accounts.member.id, {}, accounts.administrator, admin.requestId, clock.now() }));
    BOOST_REQUIRE(tx->commit());
    tx.reset();
    auto step = [&] { return advanceAccountDeletionBatch(store(), task, clock.now(), {}, one); };
    rejected(step(), ErrorCode::UploadBusy);
    BOOST_CHECK(evidence(a) && evidence(b));
    BOOST_REQUIRE(uploads().confirmCleanup(b.id, b.generation));
    BOOST_REQUIRE(step());
    BOOST_CHECK(evidence(a) != evidence(b));
    reopen();
    BOOST_REQUIRE(step());
    BOOST_CHECK(!evidence(a) && !evidence(b));
    BOOST_REQUIRE(step());
    rejected(step(), ErrorCode::PreconditionFailed);
}

namespace {
/// 在所属循环收取最终通知，受理和交付之间不能同步回调。
template <class T, class Command, class Dispatcher>
Result<T> submitHistory(muduox::net::EventLoop& loop, Dispatcher& dispatcher, RequestContext ctx, Command command) {
    std::optional<Result<T>> result;
    Completion<T> done = [&](TaskCompletion<T> completion) {
        loop.assertInLoopThread();
        BOOST_REQUIRE(!result);
        result.emplace(std::move(std::get<Result<T>>(completion.outcome)));
    };
    auto submitted = dispatcher.submit(ctx, std::move(command), std::move(done));
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(submitted));
    BOOST_CHECK(!result);
    BOOST_REQUIRE(test::waitFor(loop, [&] { return result.has_value(); }));
    return std::move(*result);
}

/// 先等待元数据连接就绪再启动身份执行器。可只包装首次连接，后续重开应脱离故障现场。
struct DispatchRuntime {
    muduox::net::EventLoop loop;
    MetadataExecutor metadata{ loop };
    IdentityExecutor identity{ loop, metadata };
    BrowseExecutor browser{ loop, metadata };
    HistoryDeletionExecutor dispatcher{ browser, identity };
    std::atomic<unsigned> reopened{ 0 };
    explicit DispatchRuntime(History& source, test::CommitFault* fault = nullptr, const InstanceLease* lease = nullptr) {
        bool ready = false;
        BOOST_REQUIRE(metadata.start([this, &source, fault, lease]() -> Result<MetadataWorkerResources> {
            auto r=makeInstanceMetadataResources(source.database());
            if(!r) return r.error();
            auto& worker=r.value();
            if(lease){
                auto keys=bindInstanceShares(worker,*lease,{});
                if(!keys)return keys.error();
            }
            worker.clock=std::make_unique<anof::testing::InviteClock>(source.clock);
            if(fault){
                auto connection=worker.reopenTransfer();
                if(!connection) return connection.error();
                worker.metadata=std::make_unique<test::TransferFaultStore>(std::move(connection).value(),*fault);
                worker.reopenTransfer=[this,open=worker.reopenTransfer]{++reopened;return open();};
            }
            return r; }, [&](auto result) {BOOST_REQUIRE(result);ready=true; }));
        BOOST_REQUIRE(test::waitFor(loop, [&] { return ready; }));
        ready = false;
        BOOST_REQUIRE(identity.start(makeInstancePasswordResources, [&](auto result) {BOOST_REQUIRE(result);ready=true; }));
        BOOST_REQUIRE(test::waitFor(loop, [&] { return ready; }));
    }
    ~DispatchRuntime() {
        browser.requestStop();
        identity.requestStop();
        if (!test::waitFor(loop, [&] { return identity.stopped() && browser.stopped(); })) std::terminate();
        metadata.requestStop();
        if (!test::waitFor(loop, [&] { return metadata.snapshot().state == MetadataExecutorState::Stopped; })) std::terminate();
    }
};

/// 模拟删除临时文件时文件系统拒绝操作，实际文件仍须留待下次启动处理。
struct FailedRemove final : infrastructure::storage::detail::FileOperations {
    std::atomic<unsigned> attempts{ 0 };
    int remove(int, const char*) override {
        ++attempts;
        errno = EIO;
        return -1;
    }
};
}  // namespace

// 新的调度端口复用真实执行器，成员不能删邀请，批量操作按输入顺序区分已删除与成功。
BOOST_FIXTURE_TEST_CASE(dispatch_deletions_in_order, History) {
    auto u = cancelled(1);
    insertInvites();
    DispatchRuntime runtime(*this);
    anof::testing::InviteSample sample;
    auto a = sample.pageRow(2).info.id, b = sample.pageRow(3).info.id, c = sample.pageRow(4).info.id;
    rejected(submitHistory<void>(runtime.loop, runtime.dispatcher, member, DeleteInviteCommand{ a }), ErrorCode::Forbidden);
    BOOST_CHECK(submitHistory<void>(runtime.loop, runtime.dispatcher, admin, DeleteInviteCommand{ a }));
    auto targets = take(BatchItems<InviteTarget>::from({ { b }, { a }, { c } }));
    auto reply = take(submitHistory<BatchReply<InviteId>>(runtime.loop, runtime.dispatcher, admin, DeleteInvitesBatch{ targets, {} }));
    BOOST_REQUIRE_EQUAL(reply.size(), 3U);
    BOOST_CHECK(reply[0].id == b && std::holds_alternative<std::monostate>(reply[0].outcome));
    BOOST_CHECK(reply[1].id == a && std::get<BatchRejected>(reply[1].outcome).code == ErrorCode::NotFound);
    BOOST_CHECK(reply[2].id == c && std::holds_alternative<std::monostate>(reply[2].outcome));
    BOOST_CHECK(submitHistory<void>(runtime.loop, runtime.dispatcher, member, DeleteUploadHistoryCommand{ u.id }));
    BOOST_CHECK(evidence(u));
}

// 首项提交后回执丢失，批次必须停止，重新打开权威连接才能判断下一项是否仍存在。
BOOST_FIXTURE_TEST_CASE(batch_unknown_stops_and_reopens, History) {
    insertInvites();
    test::CommitFault fault;
    DispatchRuntime runtime(*this, &fault);
    anof::testing::InviteSample sample;
    auto a = sample.pageRow(2).info.id, b = sample.pageRow(3).info.id;
    auto targets = take(BatchItems<InviteTarget>::from({ { a }, { b } }));
    fault.armed = true;
    auto reply = take(submitHistory<BatchReply<InviteId>>(runtime.loop, runtime.dispatcher, admin, DeleteInvitesBatch{ targets, {} }));
    BOOST_REQUIRE_EQUAL(reply.size(), 2U);
    BOOST_CHECK(std::holds_alternative<BatchCommitUnknown>(reply[0].outcome));
    BOOST_CHECK(std::get<BatchUnexecuted>(reply[1].outcome).reason == BatchStop::CommitUnknown);
    BOOST_CHECK_EQUAL(fault.calls.load(), 1U);
    BOOST_CHECK(submitHistory<void>(runtime.loop, runtime.dispatcher, admin, DeleteInviteCommand{ b }));
    BOOST_CHECK_EQUAL(runtime.reopened.load(), 1U);
    BOOST_CHECK(!take(take(store().beginRead())->invites().find(a)));
}

// 启动扫描仍能找到已删除的上传。首次真实删除失败不结算，下一次启动完成清理但继续保护原键。
BOOST_FIXTURE_TEST_CASE(recovery_retries_failed_file_cleanup, History) {
    auto item = cancelled(1);
    erase(item);
    {
        auto fs = anof::testing::faultFixtureFiles(root);
        auto file = std::get<std::unique_ptr<TransferFileStore>>(fs)->create(item.id);
        BOOST_REQUIRE(std::holds_alternative<OwnedTransferFile>(file));
    }
    auto failure = std::make_shared<FailedRemove>();
    for (bool fail : { true, false }) {
        muduox::net::EventLoop loop;
        MetadataExecutor metadata(loop);
        DiskExecutor disk(loop);
        UploadExecutor executor(loop, metadata, disk, DiskSafetyPolicy{ ByteCount{}, SafetyPercent{} }, {}, options);
        bool ready = false, filesReady = false;
        BOOST_REQUIRE(metadata.start([this] {
            auto r=makeInstanceMetadataResources(database());
            if(r) r.value().clock=std::make_unique<anof::testing::InviteClock>(clock);
            return r; }, [&](auto result) {BOOST_REQUIRE(result);ready=true; }));
        BOOST_REQUIRE(disk.start([&]() -> Result<std::unique_ptr<TransferFileStore>> {
            auto fs=fail?infrastructure::storage::detail::openLocalTransferFileStore(root,failure):anof::testing::faultFixtureFiles(root);
            if(auto* handle=std::get_if<std::unique_ptr<TransferFileStore>>(&fs)) return std::move(*handle);
            return ErrorCode::InternalError; }, [&](auto result) {BOOST_REQUIRE(result);filesReady=true; }, {}));
        BOOST_REQUIRE(test::waitFor(loop, [&] { return ready && filesReady; }));
        bool finished = false;
        executor.recover([&](auto result) {BOOST_CHECK(result.hasValue()!=fail);finished=true; });
        BOOST_REQUIRE(test::waitFor(loop, [&] { return finished; }));
        executor.requestStop([&] { disk.requestStop(); });
        BOOST_REQUIRE(test::waitFor(loop, [&] { return disk.snapshot().stopped; }));
        metadata.requestStop();
        BOOST_REQUIRE(test::waitFor(loop, [&] { return metadata.snapshot().state == MetadataExecutorState::Stopped; }));
        reopen();
        BOOST_CHECK_EQUAL(failure->attempts.load(), 1U);
        BOOST_CHECK(evidence(item));
        BOOST_CHECK(take(store().beginTransferRead())->uploads().find(item.id).value().has_value() == fail);
        BOOST_CHECK_EQUAL(take(take(store().beginTransferRead())->storage().get()).reserved.value(), fail ? 4 : 0);
    }
}

// 在预查和登记之间由独立连接抢占原键或唯一名额，后到的写事务必须依据提交后的事实决定。
BOOST_FIXTURE_TEST_CASE(registration_rechecks_after_preflight, History) {
    auto other = take(resources.reopenTransfer());
    UploadService racer(*other, clock, *resources.transferIds, *resources.nodeIds, *resources.contentIds, {}, options);
    auto cmd = command(1);
    BOOST_REQUIRE(!take(uploads().findReplay(member, cmd)));
    auto winner = take(racer.create(member, cmd, freeBytes, {}));
    auto cancelledRow = take(racer.cancel(member, winner.upload.id));
    erase(cancelledRow);
    rejected(uploads().create(member, cmd, freeBytes, {}), ErrorCode::UploadKeyConflict);
    auto contender = command(2);
    BOOST_REQUIRE(!take(uploads().findReplay(member, contender)));
    CreateUploadCommand competing{ bootstrapId<OperationId>(3), { bootstrapId<SpaceId>(3), { bootstrapId<NodeId>(5), "other" }, FileLength::from(4).value(), {} } };
    BOOST_REQUIRE(racer.create(admin, competing, freeBytes, {}));
    rejected(uploads().create(member, contender, freeBytes, {}), ErrorCode::InstanceUploadRecordLimit);
    BOOST_CHECK(!take(uploads().findReplay(member, contender)));
}

// 首次鉴权后让会话在提交复验时到期，确认删除与审计一起回滚。
BOOST_FIXTURE_TEST_CASE(expired_session_rolls_back_deletions, History) {
    struct ExpiringClock final : Clock {
        UtcTime initial;
        mutable unsigned reads = 0;
        UtcTime now() const override { return ++reads < 3 ? initial : initial + std::chrono::hours(2); }
    } expiry;
    expiry.initial = clock.now();
    auto item = cancelled(1);
    BrowseService browser(store(), expiry, *resources.nodeIds);
    rejected(browser.execute(member, DeleteUploadHistoryCommand{ item.id }), ErrorCode::Unauthenticated);
    BOOST_CHECK(!evidence(item));
    BOOST_CHECK(uploads().get(member, item.id));
    insertInvites();
    auto id = anof::testing::InviteSample{}.pageRow(2).info.id;
    expiry.reads = 0;
    auto& deps = *resources.identity;
    IdentityService identity(store(), expiry, *deps.ids, *deps.issuer, *deps.invites, nullptr);
    rejected(identity.execute(admin, DeleteInviteCommand{ id }), ErrorCode::Unauthenticated);
    BOOST_CHECK(take(take(store().beginRead())->invites().find(id)));
}

// 真实成员通过口令线程创建两个独立链接，管理员没有跨用户回看、删除或撤销权限。
BOOST_FIXTURE_TEST_CASE(share_owner_password_reveal_and_mixed_batch, History) {
    auto directory = take(CreateDirectory(store(), clock, *resources.nodeIds).execute(member, { accounts.privateSpace, bootstrapId<NodeId>(10), "private" }));
    auto node = directory.directory.id;
    auto locks = take(infrastructure::system::makeLinuxInstanceLockProvider());
    auto lease = take(locks->acquire(root));
    DispatchRuntime worker(*this, nullptr, lease.get());
    auto create = [&](unsigned key, bool password) {
        CreateShare cmd{ bootstrapId<OperationId>(key), node, {}, {} };
        if (password) cmd.password.emplace(take(PasswordInput::parse("member-secret")));
        return submitHistory<ShareLink>(worker.loop, worker.identity, member, std::move(cmd));
    };
    auto a = take(create(1, true));
    auto b = take(create(2, false));
    BOOST_CHECK(a.share.passwordProtected && !b.share.passwordProtected);
    BOOST_CHECK(a.share.id != b.share.id && a.token.view() != b.token.view());
    BOOST_CHECK(a.share.expiresAt == clock.now() + std::chrono::hours(7 * 24));
    rejected(create(1, false), ErrorCode::ShareKeyConflict);
    rejected(submitHistory<ShareLink>(worker.loop, worker.identity, admin, RevealShare{ a.share.id }), ErrorCode::NotFound);
    rejected(submitHistory<void>(worker.loop, worker.identity, admin, DeleteShareHistory{ a.share.id }), ErrorCode::NotFound);
    rejected(submitHistory<void>(worker.loop, worker.identity, admin, RevokeShare{ a.share.id }), ErrorCode::NotFound);
    auto history = take(submitHistory<Page<ShareInfo, SharePosition>>(worker.loop, worker.identity, member, ListShares{ a.share.clientShareId, one, {} }));
    BOOST_REQUIRE_EQUAL(history.items.size(), 1U);
    BOOST_CHECK(history.items.front().id == a.share.id);
    auto targets = take(BatchItems<ShareTarget>::from({ { a.share.id }, { bootstrapId<ShareId>(13) }, { b.share.id } }));
    for (auto action : { ShareBatch::Action::Revoke, ShareBatch::Action::Delete }) {
        auto batch = take(submitHistory<BatchReply<ShareId>>(worker.loop, worker.identity, member, ShareBatch{ action, targets, {} }));
        BOOST_REQUIRE_EQUAL(batch.size(), 3U);
        BOOST_CHECK(std::holds_alternative<std::monostate>(batch[0].outcome));
        BOOST_CHECK(std::get<BatchRejected>(batch[1].outcome).code == ErrorCode::NotFound);
        BOOST_CHECK(std::holds_alternative<std::monostate>(batch[2].outcome));
        if (action == ShareBatch::Action::Revoke) {
            auto link = take(submitHistory<ShareLink>(worker.loop, worker.identity, member, RevealShare{ a.share.id }));
            BOOST_CHECK(link.token.view() == a.token.view());
            BOOST_CHECK(link.share.state(clock.now()) == ShareState::Revoked);
        }
    }
    rejected(submitHistory<ShareInfo>(worker.loop, worker.identity, member, GetShare{ a.share.id }), ErrorCode::NotFound);
}

// 两次准备均看到空名额，写入时重新核对上限、创建键和会话。保留期从撤销时刻算起。
BOOST_FIXTURE_TEST_CASE(share_final_authorization_limits_and_retention, History) {
    auto locks = take(infrastructure::system::makeLinuxInstanceLockProvider());
    auto lease = take(locks->acquire(root));
    SharingSettings settings;
    settings.maxActiveSharesPerUser = UserShareLimit::from(1).value();
    BOOST_REQUIRE(bindInstanceShares(resources, *lease, settings));
    ShareService service(store(), clock, *resources.identity->shares, settings);
    auto directory = take(CreateDirectory(store(), clock, *resources.nodeIds).execute(member, { accounts.privateSpace, bootstrapId<NodeId>(10), "folder" }));
    CreateShare cmd{ bootstrapId<OperationId>(10), bootstrapId<NodeId>(10), {}, {} };
    rejected(service.prepare(member, cmd), ErrorCode::NotFound);
    cmd.node = directory.directory.id;
    rejected(service.prepare(admin, cmd), ErrorCode::NotFound);
    cmd.expirationDays = ShareDays::from(366).value();
    rejected(service.prepare(member, cmd), ErrorCode::InvalidArgument);
    cmd.expirationDays = settings.maxExpirationDays;
    auto actor = take(service.prepare(member, cmd));
    CreateShare next{ bootstrapId<OperationId>(11), cmd.node, {}, {} };
    BOOST_REQUIRE(service.prepare(member, next));
    auto link = take(service.create(member, cmd, actor, {}));
    BOOST_CHECK(link.share.expiresAt == clock.now() + std::chrono::hours(365 * 24));
    rejected(service.create(member, cmd, actor, {}), ErrorCode::ShareKeyConflict);
    rejected(service.create(member, next, actor, {}), ErrorCode::ShareLimitReached);
    BOOST_REQUIRE(service.execute(member, RevokeShare{ link.share.id }));
    BOOST_REQUIRE(service.prepare(member, next));
    clock.time += std::chrono::hours(1);
    rejected(service.create(member, next, actor, {}), ErrorCode::Unauthenticated);
    clock.time = accounts.now + std::chrono::hours(30 * 24) - std::chrono::microseconds(1);
    BOOST_REQUIRE(service.maintain());
    auto exists = [&] {
        auto read = take(store().beginRead());
        return take(dynamic_cast<ShareReader&>(*read).findShare(link.share.id)).has_value();
    };
    BOOST_CHECK(exists());
    clock.time += std::chrono::microseconds(1);
    BOOST_REQUIRE(service.maintain());
    BOOST_CHECK(!exists());
}

// 准备完成后回收祖先，禁止迟到创建。恢复原目录和注销受理都不能复活已有授权。
BOOST_FIXTURE_TEST_CASE(share_subtree_recycle_and_owner_deletion, History) {
    auto locks = take(infrastructure::system::makeLinuxInstanceLockProvider());
    auto lease = take(locks->acquire(root));
    BOOST_REQUIRE(bindInstanceShares(resources, *lease, {}));
    ShareService service(store(), clock, *resources.identity->shares, {});
    CreateDirectory mkdir(store(), clock, *resources.nodeIds);
    auto parent = take(mkdir.execute(member, { accounts.privateSpace, bootstrapId<NodeId>(10), "parent" })).directory.id;
    auto child = take(mkdir.execute(member, { accounts.privateSpace, parent, "child" })).directory.id;
    auto command = [&](unsigned i) { return CreateShare{ bootstrapId<OperationId>(i), child, {}, {} }; };
    auto actor = take(service.prepare(member, command(1)));
    auto a = take(service.create(member, command(1), actor, {}));
    auto b = take(service.create(member, command(2), actor, {}));
    BOOST_REQUIRE(service.prepare(member, command(3)));
    auto read = take(store().beginRead());
    auto node = take(read->nodes().find(parent));
    BOOST_REQUIRE(node);
    read.reset();
    DriveService drive(store(), clock, *resources.nodeIds, *resources.driveIds);
    auto trash = take(drive.execute(member, TrashNodeCommand{ parent, NodeCondition{ parent, node->metadata.revision } }));
    rejected(service.create(member, command(3), actor, {}), ErrorCode::NotFound);
    BOOST_REQUIRE(browse().execute(member, RestoreOriginalPathCommand{ trash.entry.id, TrashCondition{ trash.entry.id, trash.entry.revision } }));
    for (auto id : { a.share.id, b.share.id }) {
        auto row = take(service.execute(member, GetShare{ id }));
        BOOST_CHECK(row.state(clock.now()) == ShareState::Revoked);
    }
    auto c = take(service.create(member, command(4), actor, {}));
    auto tx = take(store().beginDeletionWrite());
    BOOST_REQUIRE(tx->deletions().accept({ accounts.member.id, {}, accounts.administrator, admin.requestId, clock.now() }));
    BOOST_REQUIRE(tx->commit());
    tx.reset();
    rejected(service.execute(member, GetShare{ c.share.id }), ErrorCode::Unauthenticated);
    read = take(store().beginRead());
    auto& shares = dynamic_cast<ShareReader&>(*read);
    rejected(shares.resolve(c.share.id, child, clock.now()), ErrorCode::NotFound);
    BOOST_CHECK_EQUAL(take(shares.shareCounts(actor.userId, clock.now())).total.value(), 0);
}

// 创建回执丢失时只凭创建键查证。批量删除首项已提交但结果未知时停止，并保留第二项。
BOOST_FIXTURE_TEST_CASE(share_unknown_commit_stops_and_reads_fresh_evidence, History) {
    auto locks = take(infrastructure::system::makeLinuxInstanceLockProvider());
    auto lease = take(locks->acquire(root));
    auto node = take(CreateDirectory(store(), clock, *resources.nodeIds).execute(member, { accounts.privateSpace, bootstrapId<NodeId>(10), "shared" })).directory.id;
    test::CommitFault fault;
    auto key = bootstrapId<OperationId>(7);
    {
        DispatchRuntime worker(*this, &fault, lease.get());
        fault.armed = true;
        rejected(submitHistory<ShareLink>(worker.loop, worker.identity, member, CreateShare{ key, node, {}, {} }), ErrorCode::CommitOutcomeUnknown);
        auto list = take(submitHistory<Page<ShareInfo, SharePosition>>(worker.loop, worker.identity, member, ListShares{ key, one, {} }));
        BOOST_REQUIRE_EQUAL(list.items.size(), 1U);
        BOOST_CHECK_EQUAL(worker.reopened.load(), 1U);
        BOOST_REQUIRE(submitHistory<ShareLink>(worker.loop, worker.identity, member, RevealShare{ list.items.front().id }));
    }
    DispatchRuntime worker(*this, &fault, lease.get());
    auto list = take(submitHistory<Page<ShareInfo, SharePosition>>(worker.loop, worker.identity, member, ListShares{ key, one, {} }));
    BOOST_REQUIRE_EQUAL(list.items.size(), 1U);
    auto id = list.items.front().id;
    auto second = take(submitHistory<ShareLink>(worker.loop, worker.identity, member, CreateShare{ bootstrapId<OperationId>(8), node, {}, {} }));
    auto targets = take(BatchItems<ShareTarget>::from({ { id }, { second.share.id } }));
    fault.armed = true;
    auto reply = take(submitHistory<BatchReply<ShareId>>(worker.loop, worker.identity, member, ShareBatch{ ShareBatch::Action::Delete, targets, {} }));
    BOOST_REQUIRE_EQUAL(reply.size(), 2U);
    BOOST_CHECK(std::holds_alternative<BatchCommitUnknown>(reply[0].outcome));
    BOOST_CHECK(std::get<BatchUnexecuted>(reply[1].outcome).reason == BatchStop::CommitUnknown);
    rejected(submitHistory<ShareInfo>(worker.loop, worker.identity, member, GetShare{ id }), ErrorCode::NotFound);
    BOOST_REQUIRE(submitHistory<ShareInfo>(worker.loop, worker.identity, member, GetShare{ second.share.id }));
    BOOST_CHECK_EQUAL(worker.reopened.load(), 1U);
    BOOST_CHECK_EQUAL(fault.calls.load(), 2U);
}
