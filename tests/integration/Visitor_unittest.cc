// 使用真实服务调度端口验证分享访问、传输准入、管理员采样和撤销边界。
#define BOOST_TEST_MODULE VisitorIntegration
#include <anof/runtime/VisitLimiter.h>
#include <tests/integration/ContentRuntimeFixture.h>
#include <tests/integration/DownloadFixture.h>
#include <tests/support/SharingFixture.h>
namespace {
using anof::testing::sharingId;
const VisitorContext guest{ sharingId<RequestId>('1'), {} };
VisitorContext member(const std::string& token) { return { guest.request, context(token).credential }; }
template <class T, class Submit>
Result<T> waitResult(Fixture& f, Submit submit) {
    std::optional<Result<T>> got;
    auto task = submit([&](TaskCompletion<T> done) {
        BOOST_REQUIRE(!got);
        got.emplace(std::move(std::get<Result<T>>(done.outcome)));
    });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(task));
    BOOST_CHECK(!got);
    BOOST_REQUIRE(drive(f.loop, [&] { return bool(got); }));
    return std::move(*got);
}
template <class T, class Ctx, class Cmd>
Result<T> sendShare(Fixture& f, Ctx ctx, Cmd cmd) {
    return waitResult<T>(f, [&](Completion<T> cb) { return f.server->shareDispatcher().submit(ctx, std::move(cmd), std::move(cb)); });
}
template <class T>
T success(Result<T> value) {
    if (!value) BOOST_FAIL("unexpected error " << static_cast<int>(value.error().code));
    return std::move(value).value();
}
template <class T>
void denied(const Result<T>& r, ErrorCode code) {
    BOOST_REQUIRE(!r);
    BOOST_CHECK_EQUAL(static_cast<int>(r.error().code), static_cast<int>(code));
}
ShareLink create(Fixture& f, const std::string& admin, NodeId id, char key, bool password = false) {
    CreateShare cmd{ sharingId<OperationId>(key), id, {}, {} };
    if (password) cmd.password = PasswordInput::parse("correct-password").value();
    return success(sendShare<ShareLink>(f, context(admin), std::move(cmd)));
}
OpenShare exchangeCommand(const ShareLink& link, const char* password = nullptr) {
    OpenShare cmd{ link.share.id, ShareToken::parse(link.token.view()).value(), VisitMode::Token, {}, AuthenticationSource::ipv4({ 127, 0, 0, 1 }) };
    if (password) cmd.password = PasswordInput::parse(password).value();
    return cmd;
}
ShareAccess access(const ShareLink& l, const ShareGrant& g) {
    return { l.share.id, VisitToken::parse(g.token.view()).value() };
}
Result<OpenedDownload> download(Fixture& f, const ShareLink& l, const ShareGrant& g, VisitorContext who = guest, bool head = false) {
    return sendShare<OpenedDownload>(f, who, OpenSharedDownload{ access(l, g), l.share.node, head });
}
Result<RuntimeUsage> usage(Fixture& f, const std::string& user) {
    return waitResult<RuntimeUsage>(f, [&](Completion<RuntimeUsage> cb) { return f.server->overviewDispatcher().runtimeUsage(context(user), std::move(cb)); });
}
Result<AdminOverview> overview(Fixture& f, const std::string& user) {
    return waitResult<AdminOverview>(f, [&](Completion<AdminOverview> cb) { return f.server->overviewDispatcher().overview(context(user), std::move(cb)); });
}
}  // namespace

// 单调时钟控制各层补充，轮换链接和来源都不能绕过上层预算。
BOOST_AUTO_TEST_CASE(exchange_budgets_refill_independently) {
    using namespace std::chrono;
    VisitLimiter limiter;
    VisitLimiter::Time now{};
    auto src = AuthenticationSource::ipv4({ 1, 2, 3, 4 });
    auto a = sharingId<ShareId>('1'), b = sharingId<ShareId>('2');
    for (int i = 0; i < 5; ++i) BOOST_REQUIRE(limiter.allow(src, a, now));
    BOOST_CHECK(!limiter.allow(src, a, now));
    for (int i = 0; i < 2; ++i) BOOST_REQUIRE(limiter.allow(src, b, now));
    BOOST_CHECK(!limiter.allow(src, b, now));
    BOOST_CHECK(!limiter.allow(src, a, now + milliseconds(4999)));
    BOOST_CHECK(limiter.allow(src, a, now + seconds(5)));
    VisitLimiter all;
    for (unsigned char i = 0; i < 32; ++i) BOOST_REQUIRE(all.allow(AuthenticationSource::ipv4({ 1, 1, 1, i }), a, now));
    BOOST_CHECK(!all.allow(src, a, now));
    BOOST_CHECK(all.allow(src, a, now + milliseconds(125)));
}

// 两层容量满时原令牌保持有效，到期边界回收且不能跨链接。
BOOST_AUTO_TEST_CASE(visit_table_refuses_eviction_and_reclaims_expired_slots) {
    VisitSessions sessions;
    UtcTime now{};
    auto expires = now + std::chrono::minutes(1);
    auto id = sharingId<ShareId>('1');
    VisitDigest key{};
    for (unsigned i = 0; i < 128; ++i) {
        key.bytes[0] = static_cast<std::uint8_t>(i);
        BOOST_REQUIRE(sessions.insert(key, id, now, expires));
    }
    key.bytes[0] = 128;
    denied(sessions.insert(key, id, now, expires), ErrorCode::SessionLimitReached);
    BOOST_REQUIRE(sessions.deadline({}, id, now));
    denied(sessions.deadline({}, sharingId<ShareId>('2'), now), ErrorCode::NotFound);
    denied(sessions.deadline({}, id, expires), ErrorCode::NotFound);
    BOOST_REQUIRE(sessions.insert(key, id, expires, expires + std::chrono::seconds(1)));
}

// 32 个不同分享各用满 128 个名额。释放其中一个后，另一个分享才能建立会话。
BOOST_AUTO_TEST_CASE(instance_visit_capacity_and_explicit_release) {
    VisitSessions sessions;
    UtcTime now{};
    auto expires = now + std::chrono::minutes(1);
    auto base = sharingId<ShareId>('1');
    auto link = [base](unsigned i) {
        auto text = base.toString();
        text.replace(0, 2, std::to_string(20 + i));
        return ShareId::parse(text).value();
    };
    VisitDigest key{};
    for (unsigned group = 0; group < 32; ++group) {
        key.bytes[0] = static_cast<std::uint8_t>(group);
        auto id = link(group);
        for (unsigned i = 0; i < 128; ++i) {
            key.bytes[1] = static_cast<std::uint8_t>(i);
            BOOST_REQUIRE(sessions.insert(key, id, now, expires));
        }
    }
    key.bytes[0] = 32;
    denied(sessions.insert(key, base, now, expires), ErrorCode::SessionLimitReached);
    BOOST_REQUIRE(sessions.deadline({}, link(0), now));
    sessions.forget(link(0));
    denied(sessions.deadline({}, link(0), now), ErrorCode::NotFound);
    BOOST_REQUIRE(sessions.insert(key, base, now, expires));
}

// 先证明持有链接再提示密码，访客身份按每次请求决定。进程重启后必须重新兑换。
BOOST_AUTO_TEST_CASE(password_scope_login_and_restart) {
    ContentFixture f(true);
    f.start();
    auto admin = f.login();
    auto file = node(publish(f, admin));
    auto a = create(f, admin, file, '1', true), b = create(f, admin, file, '2');
    auto wrong = exchangeCommand(b);
    wrong.id = a.share.id;
    denied(sendShare<ShareGrant>(f, guest, std::move(wrong)), ErrorCode::NotFound);
    denied(sendShare<ShareGrant>(f, guest, exchangeCommand(a)), ErrorCode::SharePasswordRequired);
    denied(sendShare<ShareGrant>(f, guest, exchangeCommand(a, "incorrect-password")), ErrorCode::SharePasswordInvalid);
    denied(sendShare<ShareGrant>(f, guest, exchangeCommand(b, "unneeded-password")), ErrorCode::InvalidArgument);
    auto g = success(sendShare<ShareGrant>(f, guest, exchangeCommand(a, "correct-password")));
    // 加密内容与普通下载共用磁盘通道，匿名授权只决定可读范围和额度。
    auto opened = success(download(f, a, g));
    auto block = std::make_unique<TransferBlock>();
    auto data = success(waitResult<OwnedTransferBlock>(f, [&](Completion<OwnedTransferBlock> cb) {
        return opened.stream->pull({}, 3, block, std::move(cb));
    }));
    BOOST_REQUIRE(data->size == 3 && data->bytes[0] == 'a' && data->bytes[2] == 'c');
    opened.stream->consumed(3);
    opened.stream->cancel();
    opened.stream.reset();
    BOOST_CHECK(!g.visit.member && g.visit.root.id == file);
    BOOST_CHECK(success(sendShare<ShareVisit>(f, member(admin), access(a, g))).member);
    denied(sendShare<ShareVisit>(f, guest, access(b, g)), ErrorCode::NotFound);
    auto bad = member(admin);
    bad.account->mode = CredentialMode::Cookie;
    denied(sendShare<ShareVisit>(f, bad, access(a, g)), ErrorCode::Unauthenticated);
    denied(download(f, a, g, bad), ErrorCode::Unauthenticated);
    denied(sendShare<ShareGrant>(f, bad, exchangeCommand(b)), ErrorCode::Unauthenticated);
    f.stop();
    // 把重启与宿主校时分开验证。时钟回到创建前，持有正确密码也不能提前兑换。
    const auto created = a.share.createdAt.time_since_epoch().count();
    f.controlledUtc = std::make_shared<std::atomic<std::int64_t>>(created - 1);
    f.start();
    denied(sendShare<ShareGrant>(f, guest, exchangeCommand(a, "correct-password")), ErrorCode::NotFound);
    f.controlledUtc->store(created);
    // 此时长期链接已经有效，原访问令牌失效只能来自重启。
    denied(sendShare<ShareVisit>(f, guest, access(a, g)), ErrorCode::NotFound);
    auto renewed = success(sendShare<ShareGrant>(f, guest, exchangeCommand(a, "correct-password")));
    BOOST_CHECK(renewed.visit.root.id == file && !renewed.visit.member);
}

// 列表按可见目录分页，管理员自己的普通权限也不能扩展分享范围。
BOOST_AUTO_TEST_CASE(directory_pages_and_cross_tree_rejection) {
    Fixture f;
    f.start();
    auto admin = f.login();
    Json space;
    auto spaces = f.call("GET", "/api/v1/spaces", 200, nullptr, admin);
    for (auto& item : spaces["items"])
        if (item["kind"] == "private") space = item;
    auto root = NodeId::parse(space["root_node_id"].get<std::string>()).value();
    auto mkdir = [&](NodeId parent, const char* name) {
        auto n = f.call("POST", "/api/v1/nodes", 201, { { "space_id", space["id"] }, { "parent_id", parent.toString() }, { "name", name } }, admin);
        return NodeId::parse(n["id"].get<std::string>()).value();
    };
    auto dir = mkdir(root, "folder");
    mkdir(dir, "z");
    mkdir(dir, "a");
    auto outside = node(publish(f, admin));
    auto link = create(f, admin, dir, '1');
    auto g = success(sendShare<ShareGrant>(f, member(admin), exchangeCommand(link)));
    BOOST_CHECK(g.visit.member);
    using Children = Page<SharedNode, ChildPosition>;
    auto list = [&](NodeId parent, std::optional<ChildPosition> pos = {}) {
        return sendShare<Children>(f, member(admin), ListSharedChildren{ access(link, g), parent, PageSize::from(1).value(), pos });
    };
    auto page = success(list(dir));
    BOOST_REQUIRE(page.next && page.items.size() == 1 && page.items.front().name == "a");
    auto last = success(list(dir, page.next));
    BOOST_REQUIRE(!last.next && last.items.size() == 1 && last.items.front().name == "z");
    denied(list(root), ErrorCode::NotFound);
    denied(sendShare<OpenedDownload>(f, member(admin), OpenSharedDownload{ access(link, g), outside, false }), ErrorCode::NotFound);
    BOOST_REQUIRE(sendShare<void>(f, context(admin), DeleteShareHistory{ link.share.id }));
    f.server->shareDispatcher().downloadStarted(link.share.id);
    denied(list(dir), ErrorCode::NotFound);
    denied(sendShare<ShareInfo>(f, context(admin), GetShare{ link.share.id }), ErrorCode::NotFound);
}

// 两个匿名链接共用池。两个设备以同一账户读取时，普通流和分享流也共用名额。
BOOST_AUTO_TEST_CASE(shared_and_ordinary_pools_overview_revocation_and_retirement) {
    TransferPolicySettings policy;
    policy.instanceDownloads = TransferCount::from(4).value();
    Fixture f(1048576, false, "127.0.0.1", 32, policy);
    f.start();
    auto admin = f.login(), device = f.login();
    auto invite = f.call("POST", "/api/v1/admin/invites", 201, Json::object(), admin);
    f.call("POST", "/api/v1/auth/register", 201, registration("visitor", invite["token"]));
    auto other = f.login("visitor");
    denied(usage(f, other), ErrorCode::Forbidden);
    denied(overview(f, other), ErrorCode::Forbidden);
    auto file = node(publish(f, admin));
    auto a = create(f, admin, file, '1'), b = create(f, admin, file, '2');
    using History = Page<ShareInfo, SharePosition>;
    auto limit = PageSize::from(1).value();
    auto history = success(sendShare<History>(f, context(admin), ListShares{ {}, limit, {} }));
    BOOST_REQUIRE(history.next && history.items.size() == 1);
    ListShares more{ {}, limit, history.next, history.items.front().owner };
    denied(sendShare<History>(f, context(other), more), ErrorCode::InvalidArgument);
    BOOST_CHECK(success(sendShare<History>(f, context(admin), more)).items.size() == 1);
    auto first = success(sendShare<ShareGrant>(f, guest, exchangeCommand(a)));
    auto second = success(sendShare<ShareGrant>(f, guest, exchangeCommand(b)));
    auto anon = success(download(f, a, first));
    auto another = success(download(f, b, second));
    denied(download(f, a, first), ErrorCode::DownloadConcurrencyLimitReached);
    auto regular = success(waitResult<OpenedDownload>(f, [&](Completion<OpenedDownload> cb) {
        return f.server->transferDispatcher().submit(context(admin), OpenDownloadCommand{ file, false }, std::move(cb));
    }));
    auto logged = success(download(f, a, first, member(device)));
    denied(download(f, b, second, member(other)), ErrorCode::Retryable);
    denied(download(f, a, first), ErrorCode::Retryable);
    auto head = success(download(f, b, second, guest, true));
    BOOST_CHECK(!head.stream && !head.allowance);
    auto stats = success(overview(f, admin));
    BOOST_CHECK(stats.runtime.concurrentDownloads == 4 && stats.runtime.anonymousDownloads == 2);
    BOOST_CHECK(stats.runtime.concurrentUploads == 0 && stats.runtime.valid());
    BOOST_CHECK(stats.registered.value() == 2 && stats.activeShares == 2);
    BOOST_CHECK(stats.transferLimits.instanceDownloads().value() == 4 && stats.sharing.maxConcurrentAnonymousDownloads.value() == 2);
    BOOST_CHECK(stats.storage.disk);
    auto& transfers = dynamic_cast<UploadExecutor&>(f.server->transferDispatcher());
    another.stream->cancel();
    BOOST_CHECK_EQUAL(transfers.usage().concurrentDownloads, 4U);
    BOOST_REQUIRE(drive(f.loop, [&] { return transfers.usage().concurrentDownloads == 3; }));
    denied(download(f, a, first, member(admin)), ErrorCode::DownloadConcurrencyLimitReached);
    // 普通用户无权直接读取管理员文件，但可按所持链接读取，消耗自己的名额。
    auto visitor = success(download(f, b, second, member(other)));
    auto active = success(usage(f, admin));
    BOOST_CHECK(active.concurrentDownloads == 4 && active.anonymousDownloads == 1);
    BOOST_REQUIRE(sendShare<void>(f, context(admin), RevokeShare{ a.share.id }));
    denied(download(f, a, first), ErrorCode::NotFound);
    denied(download(f, a, first, guest, true), ErrorCode::NotFound);
    auto block = std::make_unique<TransferBlock>();
    auto data = success(waitResult<OwnedTransferBlock>(f, [&](Completion<OwnedTransferBlock> cb) {
        return anon.stream->pull({}, 3, block, std::move(cb));
    }));
    BOOST_REQUIRE(data->size == 3 && data->bytes[0] == 'a' && data->bytes[2] == 'c');
    anon.stream->consumed(1);
    f.server->shareDispatcher().downloadStarted(a.share.id);
    anon.stream->consumed(2);
    auto counted = success(sendShare<ShareInfo>(f, context(admin), GetShare{ a.share.id }));
    BOOST_CHECK_EQUAL(counted.accessCount.value(), 1);
    BOOST_CHECK_EQUAL(counted.downloadCount.value(), 1);
    auto idle = success(sendShare<ShareInfo>(f, context(admin), GetShare{ b.share.id }));
    BOOST_CHECK_EQUAL(idle.downloadCount.value(), 0);
    // 保留流对象穿过停止屏障，服务必须等磁盘关闭、读资格退休后才能报告停止。
    f.server->requestStop();
    auto late = f.server->shareDispatcher().submit(guest, OpenSharedDownload{ access(b, second), file, false },
                                                   [](TaskCompletion<OpenedDownload>) { BOOST_FAIL("unexpected admission"); });
    BOOST_CHECK(std::get<SubmitError>(late) == SubmitError::Stopping);
    BOOST_REQUIRE(drive(f.loop, [&] { return f.server->state() == RuntimeState::Stopped; }));
    BOOST_CHECK_EQUAL(transfers.usage().concurrentDownloads, 0U);
    BOOST_CHECK(!transfers.blobPinned(anon.descriptor.blob.id));
}

// 模拟口令线程等待期间撤销，验证准备快照不会覆盖最终授权。
BOOST_AUTO_TEST_CASE(revoked_during_password_work) {
    Fixture f;
    f.start();
    auto admin = f.login();
    auto link = create(f, admin, node(publish(f, admin)), '1', true);
    f.stop();
    f.start([&]() -> Result<PasswordWorkerResources> {
        auto resources = makeInstancePasswordResources();
        if (!resources) return resources.error();
        resources.value().hasher = std::make_unique<Hasher>(std::move(resources.value().hasher), f.gate);
        return std::move(resources).value();
    });
    std::optional<Result<ShareGrant>> granted;
    auto job = f.server->shareDispatcher().submit(guest, exchangeCommand(link, "correct-password"), [&](TaskCompletion<ShareGrant> done) {
        granted.emplace(std::move(std::get<Result<ShareGrant>>(done.outcome)));
    });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(job));
    BOOST_REQUIRE(drive(f.loop, [&] { return f.gate.entered.load(); }));
    auto revoked = sendShare<void>(f, context(admin), RevokeShare{ link.share.id });
    f.gate.release();
    BOOST_REQUIRE(revoked);
    BOOST_REQUIRE(drive(f.loop, [&] { return granted.has_value(); }));
    denied(*granted, ErrorCode::NotFound);
}
