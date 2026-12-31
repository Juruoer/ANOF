// 使用真实服务调度端口验证分享访问、传输准入、管理员采样和撤销边界。
#define BOOST_TEST_MODULE VisitorIntegration
#include <anof/application/sharing/SaveSharedBatch.h>
#include <anof/domain/drive/DirectoryPolicy.h>
#include <anof/runtime/VisitLimiter.h>
#include <tests/integration/ContentRuntimeFixture.h>
#include <tests/integration/DownloadFixture.h>
#include <tests/support/SharingFixture.h>
namespace {
using anof::testing::sharingId;
const VisitorContext guest{ sharingId<RequestId>('1'), {} };
VisitorContext member(const std::string& token) { return { guest.request, context(token).credential }; }
/// 让相邻的上传、兑换和写事务看到相同的时钟，避免宿主校时影响权限边界。
void fixedTime(Fixture& f) {
    auto now = std::chrono::system_clock::now() + std::chrono::minutes(1);
    f.controlledUtc = std::make_shared<std::atomic<std::int64_t>>(
        std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count());
}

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
Result<ShareExchange> exchangeLink(Fixture& f, OpenShare cmd, VisitorContext visitor = guest) {
    return waitResult<ShareExchange>(f, [&](Completion<ShareExchange> cb) {
        return f.server->shareActionDispatcher().submit(visitor, std::move(cmd), std::move(cb));
    });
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
    fixedTime(f);
    f.start();
    auto admin = f.login();
    auto file = node(publish(f, admin));
    auto a = create(f, admin, file, '1', true), b = create(f, admin, file, '2');
    auto wrong = exchangeCommand(b);
    wrong.id = a.share.id;
    denied(exchangeLink(f, std::move(wrong)), ErrorCode::NotFound);
    BOOST_CHECK(std::holds_alternative<SharePasswordChallenge>(success(exchangeLink(f, exchangeCommand(a)))));
    denied(exchangeLink(f, exchangeCommand(a, "incorrect-password")), ErrorCode::SharePasswordInvalid);
    denied(exchangeLink(f, exchangeCommand(b, "unneeded-password")), ErrorCode::InvalidArgument);
    auto g = std::get<ShareGrant>(success(exchangeLink(f, exchangeCommand(a, "correct-password"))));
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
    denied(exchangeLink(f, exchangeCommand(b), bad), ErrorCode::Unauthenticated);
    f.stop();
    // 把重启与宿主校时分开验证。时钟回到创建前，持有正确密码也不能提前兑换。
    const auto created = a.share.createdAt.time_since_epoch().count();
    f.controlledUtc = std::make_shared<std::atomic<std::int64_t>>(created - 1);
    f.start();
    denied(exchangeLink(f, exchangeCommand(a, "correct-password")), ErrorCode::NotFound);
    f.controlledUtc->store(created);
    // 此时长期链接已经有效，原访问令牌失效只能来自重启。
    denied(sendShare<ShareVisit>(f, guest, access(a, g)), ErrorCode::NotFound);
    auto renewed = std::get<ShareGrant>(success(exchangeLink(f, exchangeCommand(a, "correct-password"))));
    BOOST_CHECK(renewed.visit.root.id == file && !renewed.visit.member);
    // 同一有效短令牌请求 HEAD，仅改变当前时间，隔离分享创建前的不可见窗口。
    BOOST_REQUIRE(download(f, a, renewed, guest, true));
    f.controlledUtc->store(created - 1);
    denied(download(f, a, renewed, guest, true), ErrorCode::NotFound);
    f.controlledUtc->store(created);
    BOOST_REQUIRE(download(f, a, renewed, guest, true));
}

// 列表按可见目录分页，管理员自己的普通权限也不能扩展分享范围。
BOOST_AUTO_TEST_CASE(directory_pages_and_cross_tree_rejection) {
    Fixture f;
    fixedTime(f);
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
    auto g = std::get<ShareGrant>(success(exchangeLink(f, exchangeCommand(link), member(admin))));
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
    policy.instanceDownloads = TransferCount::from(5).value();
    policy.downloadsPerUser = TransferCount::from(2).value();
    Fixture f(1048576, false, "127.0.0.1", 32, policy);
    fixedTime(f);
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
    auto first = std::get<ShareGrant>(success(exchangeLink(f, exchangeCommand(a))));
    auto second = std::get<ShareGrant>(success(exchangeLink(f, exchangeCommand(b))));
    auto anon = success(download(f, a, first));
    auto another = success(download(f, b, second));
    auto third = success(download(f, a, first));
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
    BOOST_CHECK(stats.runtime.concurrentDownloads == 5 && stats.runtime.anonymousDownloads == 3);
    BOOST_CHECK(stats.runtime.concurrentUploads == 0 && stats.runtime.valid());
    BOOST_CHECK(stats.registered.value() == 2 && stats.activeShares == 2);
    BOOST_CHECK(stats.transferLimits.instanceDownloads().value() == 5 && stats.sharing.maxConcurrentAnonymousDownloads.value() == 3);
    BOOST_CHECK(stats.storage.disk);
    auto& transfers = dynamic_cast<UploadExecutor&>(f.server->transferDispatcher());
    another.stream->cancel();
    BOOST_CHECK_EQUAL(transfers.usage().concurrentDownloads, 5U);
    BOOST_REQUIRE(drive(f.loop, [&] { return transfers.usage().concurrentDownloads == 4; }));
    denied(download(f, a, first, member(admin)), ErrorCode::DownloadConcurrencyLimitReached);
    // 普通用户无权直接读取管理员文件，但可按所持链接读取，消耗自己的名额。
    auto visitor = success(download(f, b, second, member(other)));
    auto active = success(usage(f, admin));
    BOOST_CHECK(active.concurrentDownloads == 5 && active.anonymousDownloads == 2);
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
    fixedTime(f);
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
    std::optional<Result<ShareExchange>> granted;
    auto job = f.server->shareActionDispatcher().submit(guest, exchangeCommand(link, "correct-password"), [&](TaskCompletion<ShareExchange> done) {
        granted.emplace(std::move(std::get<Result<ShareExchange>>(done.outcome)));
    });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(job));
    BOOST_REQUIRE(drive(f.loop, [&] { return f.gate.entered.load(); }));
    auto revoked = sendShare<void>(f, context(admin), RevokeShare{ link.share.id });
    f.gate.release();
    BOOST_REQUIRE(revoked);
    BOOST_REQUIRE(drive(f.loop, [&] { return granted.has_value(); }));
    denied(*granted, ErrorCode::NotFound);
}

namespace {
/// 访客兑换与接收者登录相互独立，分享凭据可在登录之前签发。
SaveSharedNodes saveCommand(const ShareLink& link, const ShareGrant& grant, NodeId parent,
                            std::initializer_list<NodeId> ids, BatchStopSignal stop = {}) {
    std::vector<SharedNodeTarget> targets;
    for (auto id : ids) targets.push_back({ id });
    return { access(link, grant), parent, BatchItems<SharedNodeTarget>::from(std::move(targets)).value(), stop };
}

Result<SaveSharedNodesReply> dispatchSave(Fixture& f, RequestContext ctx, SaveSharedNodes cmd) {
    return waitResult<SaveSharedNodesReply>(f, [&](Completion<SaveSharedNodesReply> cb) {
        return f.server->shareActionDispatcher().submit(ctx, std::move(cmd), std::move(cb));
    });
}

/// 从公开入口创建源树并更新位置，应用测试可在预检后插入另一连接已提交的变更。
struct SpaceFixture {
    Fixture& f;
    std::string token;
    static Json find(const Json& result, const char* kind) {
        for (const auto& item : result.at("items"))
            if (item.at("kind") == kind) return item;
        throw std::runtime_error("space missing");
    }
    const Json spaces = f.call("GET", "/api/v1/spaces", 200, nullptr, token);
    SpaceId space = SpaceId::parse(find(spaces, "private").at("id").get<std::string>()).value();
    NodeId root = NodeId::parse(find(spaces, "private").at("root_node_id").get<std::string>()).value();
    NodeId common = NodeId::parse(find(spaces, "public").at("root_node_id").get<std::string>()).value();

    SpaceFixture(Fixture& fixture, std::string account) : f(fixture), token(std::move(account)) {}
    NodeId directory(NodeId parent, std::string name) const {
        auto n = f.call("POST", "/api/v1/nodes", 201,
                        { { "space_id", space.toString() }, { "parent_id", parent.toString() }, { "name", name } }, token);
        return NodeId::parse(n["id"].get<std::string>()).value();
    }
    Json get(NodeId id) const { return f.call("GET", "/api/v1/nodes/" + id.toString(), 200, nullptr, token); }
    void move(NodeId id, NodeId parent, std::string name) const {
        auto current = get(id);
        f.call("PATCH", "/api/v1/nodes/" + id.toString(), 200, { { "parent_id", parent.toString() }, { "name", name } },
               token, "If-Match: " + current.at("etag").get<std::string>() + "\r\n");
    }
    void rename(std::string name) const {
        auto user = f.call("GET", "/api/v1/users/me", 200, nullptr, token);
        auto tag = "If-Match: \"user-" + user["id"].get<std::string>() + "-" + user["revision"].get<std::string>() + "\"\r\n";
        f.call("PATCH", "/api/v1/users/me", 200, { { "display_name", name } }, token, tag);
    }
};

std::string newReceiver(Fixture& f, const std::string& admin) {
    auto invite = f.call("POST", "/api/v1/admin/invites", 201, Json::object(), admin);
    f.call("POST", "/api/v1/auth/register", 201, registration("recipient", invite["token"]));
    return f.login("recipient");
}
}  // namespace

// 缺密码只返回来源。验密期间改名按签发时的名称交付，后续访问再次读取当前名称。
BOOST_AUTO_TEST_CASE(challenge_and_grant_use_current_masked_owner) {
    Fixture f;
    fixedTime(f);
    f.start();
    SpaceFixture admin(f, f.login());
    auto link = create(f, admin.token, admin.directory(admin.root, "protected"), '1', true);
    auto challenge = success(exchangeLink(f, exchangeCommand(link)));
    BOOST_CHECK_EQUAL(std::get<SharePasswordChallenge>(challenge).sharerMaskedName.value(), "T***");
    auto before = success(sendShare<ShareInfo>(f, context(admin.token), GetShare{ link.share.id }));
    BOOST_CHECK_EQUAL(before.accessCount.value(), 0);
    f.stop();
    f.start([&]() -> Result<PasswordWorkerResources> {
        auto resources = makeInstancePasswordResources();
        if (!resources) return resources.error();
        resources.value().hasher = std::make_unique<Hasher>(std::move(resources.value().hasher), f.gate);
        return std::move(resources).value();
    });
    std::optional<Result<ShareExchange>> granted;
    auto job = f.server->shareActionDispatcher().submit(guest, exchangeCommand(link, "correct-password"),
                                                        [&](TaskCompletion<ShareExchange> done) {
                                                            granted.emplace(std::move(std::get<Result<ShareExchange>>(done.outcome)));
                                                        });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(job));
    BOOST_REQUIRE(drive(f.loop, [&] { return f.gate.entered.load(); }));
    admin.rename("张三");
    f.gate.release();
    BOOST_REQUIRE(drive(f.loop, [&] { return granted.has_value(); }));
    auto g = std::get<ShareGrant>(success(std::move(*granted)));
    BOOST_CHECK_EQUAL(g.visit.sharerMaskedName.value(), "张***");
    admin.rename("王");
    auto visit = success(sendShare<ShareVisit>(f, guest, access(link, g)));
    BOOST_CHECK_EQUAL(visit.sharerMaskedName.value(), "王***");
}

// 使用真实账户和匿名兑换的短令牌，跨空间保存后撤销分享，接收者仍可独立读取。
BOOST_AUTO_TEST_CASE(save_shared_file_requires_both_credentials_and_preserves_copy) {
    ContentFixture f(true);
    fixedTime(f);
    f.start();
    SpaceFixture owner(f, f.login());
    auto file = node(publish(f, owner.token));
    auto link = create(f, owner.token, file, '1');
    auto g = std::get<ShareGrant>(success(exchangeLink(f, exchangeCommand(link))));
    SpaceFixture recipient(f, newReceiver(f, owner.token));
    auto receiver = context(recipient.token);
    auto cmd = [&](NodeId parent) { return saveCommand(link, g, parent, { file }); };
    auto invalid = receiver;
    invalid.credential.mode = CredentialMode::Cookie;
    denied(dispatchSave(f, invalid, cmd(recipient.root)), ErrorCode::Unauthenticated);
    auto wrong = cmd(recipient.root);
    wrong.access.id = sharingId<ShareId>('a');
    denied(dispatchSave(f, receiver, std::move(wrong)), ErrorCode::NotFound);
    denied(dispatchSave(f, receiver, cmd(owner.root)), ErrorCode::NotFound);
    denied(dispatchSave(f, receiver, cmd(recipient.common)), ErrorCode::Forbidden);
    denied(dispatchSave(f, context(owner.token), cmd(file)), ErrorCode::ParentNotDirectory);
    auto reply = success(dispatchSave(f, receiver, cmd(recipient.root)));
    BOOST_REQUIRE_EQUAL(reply.size(), 1U);
    auto saved = std::get<NodeId>(reply.front().outcome);
    BOOST_CHECK(reply.front().id == file && saved != file);
    auto duplicate = success(dispatchSave(f, receiver, cmd(recipient.root)));
    BOOST_CHECK(std::get<BatchRejected>(duplicate.front().outcome).code == ErrorCode::NameConflict);
    auto stats = success(sendShare<ShareInfo>(f, context(owner.token), GetShare{ link.share.id }));
    BOOST_CHECK_EQUAL(stats.accessCount.value(), 1);
    BOOST_CHECK_EQUAL(stats.downloadCount.value(), 0);
    BOOST_REQUIRE(sendShare<void>(f, context(owner.token), RevokeShare{ link.share.id }));
    denied(dispatchSave(f, receiver, cmd(recipient.root)), ErrorCode::NotFound);
    auto wire = f.exchange(request("GET", "/api/v1/nodes/" + saved.toString() + "/content", nullptr, recipient.token));
    BOOST_REQUIRE(wire.find("HTTP/1.1 200 ") == 0);
    BOOST_CHECK_EQUAL(wire.substr(wire.find("\r\n\r\n") + 4), "abc");
}

// 通过同一路径核对本人分享、预检无副作用、重名后继续和停止信号。
BOOST_AUTO_TEST_CASE(save_own_directory_preflight_and_partial_success) {
    Fixture f;
    fixedTime(f);
    f.start();
    SpaceFixture owner(f, f.login());
    auto folder = owner.directory(owner.root, "folder");
    auto a = owner.directory(folder, "a"), b = owner.directory(folder, "b");
    auto child = owner.directory(a, "child");
    auto dest = owner.directory(owner.root, "dest");
    owner.directory(dest, "a");
    auto link = create(f, owner.token, folder, '1');
    auto g = std::get<ShareGrant>(success(exchangeLink(f, exchangeCommand(link))));
    auto send = [&](NodeId parent, std::initializer_list<NodeId> ids, BatchStopSignal stop = {}) {
        return dispatchSave(f, context(owner.token), saveCommand(link, g, parent, ids, stop));
    };
    auto original = owner.get(dest);
    denied(send(dest, { child, a }), ErrorCode::InvalidArgument);
    denied(send(child, { a }), ErrorCode::DirectoryCycle);
    denied(send(dest, { b, owner.root }), ErrorCode::NotFound);
    BatchStopSignal stop;
    stop.requestStop();
    auto cancelled = success(send(dest, { a, b }, stop));
    BOOST_REQUIRE_EQUAL(cancelled.size(), 2U);
    for (auto& item : cancelled) BOOST_CHECK(std::get<BatchUnexecuted>(item.outcome).reason == BatchStop::ServiceUnavailable);
    BOOST_CHECK(owner.get(dest)["etag"] == original["etag"]);
    auto reply = success(send(dest, { a, b }));
    BOOST_REQUIRE_EQUAL(reply.size(), 2U);
    BOOST_CHECK(std::get<BatchRejected>(reply[0].outcome).code == ErrorCode::NameConflict);
    auto copy = std::get<NodeId>(reply[1].outcome);
    BOOST_CHECK(owner.get(copy)["name"] == "b");
}

namespace {
/// 独立连接持有自己的访客表。显式分开预检和每个写事务，期间可让真实服务提交变更。
struct SaveScenario {
    Fixture& f;
    SpaceFixture owner;
    NodeId folder = owner.directory(owner.root, "shared");
    NodeId a = owner.directory(folder, "a");
    NodeId b = owner.directory(folder, "b");
    NodeId dest = owner.directory(owner.root, "dest");
    ShareLink link = create(f, owner.token, folder, '1');
    MetadataWorkerResources resources = success(makeInstanceMetadataResources(*f.activeLease, *f.activeKeys));
    DriveMetadataStore& store = dynamic_cast<DriveMetadataStore&>(*resources.metadata);
    ControlledClock clock{ f.controlledUtc };
    VisitorService visits;
    ShareGrant grant;

    explicit SaveScenario(Fixture& fixture)
        : f(fixture), owner(f, f.login()), visits(bind()), grant(exchange()) {}

    VisitorService bind() {
        BOOST_REQUIRE(bindInstanceShares(resources, *f.activeLease, {}));
        return { store, clock, *resources.identity->shares, resources.identity->visits, {} };
    }
    ShareGrant exchange() {
        auto cmd = exchangeCommand(link);
        auto prior = success(visits.prepare(guest, cmd));
        return std::get<ShareGrant>(success(visits.grant(guest, cmd, prior, false)));
    }
    SaveSharedBatch prepared(BatchStopSignal stop = {}) {
        SaveSharedBatch batch(context(owner.token), saveCommand(link, grant, dest, { a, b }, stop));
        BOOST_REQUIRE(batch.prepare(store, visits, clock));
        return batch;
    }
    SaveSharedNodesReply finish(SaveSharedBatch& batch) {
        for (int i = 0; !batch.complete() && i < 2; ++i)
            BOOST_REQUIRE(!batch.step(store, visits, clock, *resources.nodeIds));
        BOOST_REQUIRE(batch.complete());
        return batch.take();
    }
    /// 默认在 b 下构造宽目录。指定起点时逐层向下建目录，避免用上百次 HTTP 请求准备深度边界。
    std::vector<SharedNodeTarget> grow(std::size_t count, std::optional<NodeId> chainRoot = {}) {
        std::vector<SharedNodeTarget> targets;
        auto tx = success(store.beginDriveWrite());
        auto actor = success(tx->authorization().requireActiveSession(context(owner.token).credential, clock.now()));
        auto parent = success(tx->nodes().find(chainRoot.value_or(b))).value().metadata;
        auto scope = SpaceQuota{ owner.space };
        auto quota = success(tx->quotas().get(scope));
        auto nodes = NodeCount::from(static_cast<std::int64_t>(count)).value();
        auto limit = quota.state.limit;
        limit.nodes = NodeCount::from(3000).value();
        BOOST_REQUIRE(tx->quotas().setLimit(scope, quota.revision, limit));
        BOOST_REQUIRE(tx->quotas().chargeUsed(scope, { {}, nodes }));
        BOOST_REQUIRE(tx->nodeAccounting().chargeUsed(nodes));
        for (std::size_t i = 0; i < count; ++i) {
            auto id = success(resources.nodeIds->next());
            targets.push_back({ id });
            auto child = success(tx->nodes().insertDirectory(
                { id, owner.space, parent.id, std::to_string(i), actor.userId, clock.now() }));
            if (chainRoot) {
                BOOST_REQUIRE(tx->nodes().advanceRevision(parent.id, parent.revision, clock.now()));
                parent = std::move(child);
            }
        }
        if (!chainRoot) BOOST_REQUIRE(tx->nodes().advanceRevision(b, parent.revision, clock.now()));
        BOOST_REQUIRE(tx->commit());
        return targets;
    }
};

void checkStopped(const SaveSharedNodesReply& reply, ErrorCode code, BatchStop stop) {
    BOOST_REQUIRE_EQUAL(reply.size(), 2U);
    BOOST_CHECK(std::get<BatchRejected>(reply[0].outcome).code == code);
    BOOST_CHECK(std::get<BatchUnexecuted>(reply[1].outcome).reason == stop);
}
}  // namespace

// 新出现的交叠必须停止。仅一项移出范围则跳过该项，按另一项的当前名称和后代复制。
BOOST_AUTO_TEST_CASE(save_reloads_current_tree_and_detects_new_overlap) {
    Fixture f;
    fixedTime(f);
    f.start();
    SaveScenario s(f);
    auto overlap = s.prepared();
    s.owner.move(s.b, s.a, "nested");
    checkStopped(s.finish(overlap), ErrorCode::Conflict, BatchStop::AuthorizationChanged);
    s.owner.move(s.b, s.folder, "b");
    auto changed = s.prepared();
    s.owner.move(s.a, s.owner.root, "outside");
    s.owner.move(s.b, s.folder, "updated");
    s.owner.directory(s.b, "new-child");
    auto reply = s.finish(changed);
    BOOST_CHECK(std::get<BatchRejected>(reply[0].outcome).code == ErrorCode::NotFound);
    auto saved = std::get<NodeId>(reply[1].outcome);
    BOOST_CHECK(s.owner.get(saved)["name"] == "updated");
    auto read = success(s.store.beginDriveRead());
    auto tree = success(read->tree().activeSubtree(saved, {}));
    BOOST_CHECK_EQUAL(tree.members.size(), 2U);
}

// 恰好千项允许预检。增长一项后重新预检应整体失败，已预检批次只保留先提交的小项。
BOOST_AUTO_TEST_CASE(save_bounds_growth_at_remaining_budget) {
    Fixture f;
    fixedTime(f);
    f.start();
    SaveScenario s(f);
    s.grow(998);
    auto pending = s.prepared();
    s.owner.directory(s.b, "overflow");
    SaveSharedBatch larger(context(s.owner.token), saveCommand(s.link, s.grant, s.dest, { s.a, s.b }));
    denied(larger.prepare(s.store, s.visits, s.clock), ErrorCode::TreeLimitExceeded);
    auto reply = s.finish(pending);
    BOOST_CHECK(std::holds_alternative<NodeId>(reply[0].outcome));
    BOOST_CHECK(std::get<BatchRejected>(reply[1].outcome).code == ErrorCode::TreeLimitExceeded);
    auto read = success(s.store.beginDriveRead());
    BOOST_CHECK_EQUAL(success(read->tree().activeSubtree(s.dest, {})).members.size(), 2U);
}

// 目标位于第 127 层。带子目录的第一项会到达 129 层，第二项恰好在第 128 层落地。
BOOST_AUTO_TEST_CASE(save_rejects_only_the_subtree_exceeding_depth) {
    Fixture f;
    fixedTime(f);
    f.start();
    SaveScenario s(f);
    s.owner.directory(s.a, "child");
    s.dest = s.grow(kMaxDirectoryDepth - 2, s.dest).back().id;
    auto batch = s.prepared();
    auto reply = s.finish(batch);
    BOOST_REQUIRE_EQUAL(reply.size(), 2U);
    BOOST_CHECK(std::get<BatchRejected>(reply[0].outcome).code == ErrorCode::DepthLimitExceeded);
    auto saved = std::get<NodeId>(reply[1].outcome);
    auto read = success(s.store.beginDriveRead());
    BOOST_CHECK_EQUAL(success(read->nodes().findActiveDirectoryPath(s.owner.space, saved)).size(), kMaxDirectoryDepth + 1);
    BOOST_CHECK_EQUAL(success(read->tree().activeSubtree(s.dest, {})).members.size(), 2U);
}

// 在事务内分配首个节点时注入存储满。后项必须停止，目标目录不能残留副本。
BOOST_AUTO_TEST_CASE(save_storage_failure_stops_remaining_items) {
    Fixture f;
    fixedTime(f);
    f.start();
    SaveScenario s(f);
    struct Full final : NodeIdGenerator {
        Result<NodeId> next() override { return ErrorCode::StorageFull; }
    } ids;
    auto batch = s.prepared();
    BOOST_REQUIRE(!batch.step(s.store, s.visits, s.clock, ids));
    BOOST_REQUIRE(batch.complete());
    checkStopped(batch.take(), ErrorCode::StorageFull, BatchStop::ServiceUnavailable);
    auto read = success(s.store.beginDriveRead());
    BOOST_CHECK_EQUAL(success(read->tree().activeSubtree(s.dest, {})).members.size(), 1U);
}

// 额度按提交时使用量计算，大项失败不妨碍小项。取消保留上一项的成功回执。
BOOST_AUTO_TEST_CASE(save_rechecks_quota_and_stops_between_items) {
    Fixture f;
    fixedTime(f);
    f.start();
    SaveScenario s(f);
    BatchStopSignal stop;
    auto cancelled = s.prepared(stop);
    BOOST_REQUIRE(!cancelled.step(s.store, s.visits, s.clock, *s.resources.nodeIds));
    stop.requestStop();
    auto partial = s.finish(cancelled);
    BOOST_CHECK(std::holds_alternative<NodeId>(partial[0].outcome));
    BOOST_CHECK(std::get<BatchUnexecuted>(partial[1].outcome).reason == BatchStop::ServiceUnavailable);
    s.owner.move(s.a, s.folder, "larger");
    s.owner.directory(s.a, "nested");
    auto pending = s.prepared();
    {
        auto tx = success(s.store.beginDriveWrite());
        auto scope = SpaceQuota{ s.owner.space };
        auto quota = success(tx->quotas().get(scope));
        auto limit = quota.state.limit;
        limit.nodes = NodeCount::from(quota.state.used.nodes.value() + 1).value();
        BOOST_REQUIRE(tx->quotas().setLimit(scope, quota.revision, limit));
        BOOST_REQUIRE(tx->commit());
    }
    auto reply = s.finish(pending);
    BOOST_CHECK(std::get<BatchRejected>(reply[0].outcome).code == ErrorCode::QuotaExceeded);
    BOOST_CHECK(std::holds_alternative<NodeId>(reply[1].outcome));
}

// 登录会话退出、分享撤销以及目标变为源子目录，都必须终止整个批次。
BOOST_AUTO_TEST_CASE(save_rechecks_common_authorization) {
    Fixture f;
    fixedTime(f);
    f.start();
    SaveScenario s(f);
    auto cycle = s.prepared();
    s.owner.move(s.dest, s.a, "dest");
    checkStopped(s.finish(cycle), ErrorCode::DirectoryCycle, BatchStop::AuthorizationChanged);
    s.owner.move(s.dest, s.owner.root, "dest");
    auto logout = s.prepared();
    f.call("DELETE", "/api/v1/auth/session", 204, nullptr, s.owner.token);
    checkStopped(s.finish(logout), ErrorCode::Unauthenticated, BatchStop::AuthorizationChanged);
    s.owner.token = f.login();
    auto revoked = s.prepared();
    BOOST_REQUIRE(sendShare<void>(f, context(s.owner.token), RevokeShare{ s.link.share.id }));
    checkStopped(s.finish(revoked), ErrorCode::NotFound, BatchStop::AuthorizationChanged);
}

// 在事务内分配新节点 ID 后让访问凭据到期，提交前复核必须回滚所有写入。
BOOST_AUTO_TEST_CASE(save_access_expires_during_write) {
    Fixture f;
    fixedTime(f);
    f.start();
    SaveScenario s(f);
    struct Expire final : NodeIdGenerator {
        SaveScenario& state;
        explicit Expire(SaveScenario& value) : state(value) {}
        Result<NodeId> next() override {
            state.f.controlledUtc->store(state.grant.visit.expiresAt.time_since_epoch().count());
            return state.resources.nodeIds->next();
        }
    } ids(s);
    auto pending = s.prepared();
    BOOST_REQUIRE(!pending.step(s.store, s.visits, s.clock, ids));
    checkStopped(s.finish(pending), ErrorCode::NotFound, BatchStop::AuthorizationChanged);
    auto read = success(s.store.beginDriveRead());
    BOOST_CHECK_EQUAL(success(read->tree().activeSubtree(s.dest, {})).members.size(), 1U);
}

// 提交成功后丢失确认。下一次请求换连接查证，原请求不能重放或继续复制。
BOOST_AUTO_TEST_CASE(save_commit_unknown_stops_and_does_not_replay) {
    for (bool viaHttp : { false, true }) {
        Fixture f;
        fixedTime(f);
        f.start({}, false, true);
        SpaceFixture owner(f, f.login());
        auto folder = owner.directory(owner.root, "folder");
        auto a = owner.directory(folder, "a"), b = owner.directory(folder, "b");
        auto dest = owner.directory(owner.root, "target");
        auto link = create(f, owner.token, folder, '1');
        auto g = std::get<ShareGrant>(success(exchangeLink(f, exchangeCommand(link))));
        // 在注入前排空独立提交的访问统计。
        BOOST_REQUIRE(sendShare<ShareInfo>(f, context(owner.token), GetShare{ link.share.id }));
        f.transferFault.armed = true;
        if (viaHttp) {
            // 真实 HTTP 响应应区分已经提交但失去确认的首项和从未开始的后续项。
            const auto path = "/api/v1/shared/" + link.share.id.toString() + "/save";
            const auto credentials = "X-ANOF-Share: " + std::string(g.token.view()) + "\r\n";
            Json body{ { "parent_id", dest.toString() },
                       { "items", Json::array({ Json{ { "node_id", a.toString() } }, Json{ { "node_id", b.toString() } } }) } };
            const auto response = f.call("POST", path, 200, body, owner.token, credentials);
            const auto& rows = response.at("items");
            BOOST_REQUIRE_EQUAL(rows.size(), 2U);
            BOOST_CHECK(rows[0]["id"] == a.toString() && rows[0]["outcome"] == "UNKNOWN");
            BOOST_CHECK(rows[1]["id"] == b.toString() && rows[1]["outcome"] == "NOT_EXECUTED");
            for (const auto& row : rows) {
                BOOST_CHECK(row.at("code") == "COMMIT_OUTCOME_UNKNOWN");
                BOOST_CHECK(!row.contains("result_node_id"));
            }
        } else {
            auto reply = success(dispatchSave(f, context(owner.token), saveCommand(link, g, dest, { a, b })));
            BOOST_REQUIRE_EQUAL(reply.size(), 2U);
            BOOST_CHECK(std::holds_alternative<BatchCommitUnknown>(reply[0].outcome));
            BOOST_CHECK(std::get<BatchUnexecuted>(reply[1].outcome).reason == BatchStop::CommitUnknown);
        }
        BOOST_CHECK_EQUAL(f.transferFault.calls.load(), 1U);
        auto children = f.call("GET", "/api/v1/nodes/" + dest.toString() + "/children", 200, nullptr, owner.token);
        BOOST_REQUIRE_EQUAL(children.at("items").size(), 1U);
        BOOST_CHECK(children.at("items")[0]["name"] == "a");
    }
}

// 直接选择未分页列出的节点。第 101 项在命令构造时拒绝，100 项都应按原顺序获得独立新 ID。
BOOST_AUTO_TEST_CASE(save_full_batch_returns_ordered_new_ids) {
    Fixture f;
    fixedTime(f);
    f.start();
    SaveScenario s(f);
    auto targets = s.grow(101);
    denied(BatchItems<SharedNodeTarget>::from(targets), ErrorCode::InvalidArgument);
    targets.pop_back();
    auto grant = std::get<ShareGrant>(success(exchangeLink(f, exchangeCommand(s.link))));
    auto reply = success(dispatchSave(f, context(s.owner.token),
                                      { access(s.link, grant), s.dest, BatchItems<SharedNodeTarget>::from(targets).value(), {} }));
    BOOST_REQUIRE_EQUAL(reply.size(), 100U);
    std::set<NodeId> ids;
    for (std::size_t i = 0; i < targets.size(); ++i) {
        BOOST_CHECK(reply[i].id == targets[i].id);
        auto saved = std::get<NodeId>(reply[i].outcome);
        BOOST_CHECK(saved != reply[i].id && ids.insert(saved).second);
    }
    auto read = success(s.store.beginDriveRead());
    BOOST_CHECK_EQUAL(success(read->tree().activeSubtree(s.dest, {})).members.size(), 101U);
}

// 先提交一项，再由分享者申请注销。接收者的原有副本独立保留，其余项目不得沿用旧授权。
BOOST_AUTO_TEST_CASE(save_stops_when_source_account_is_deleted) {
    Fixture f;
    fixedTime(f);
    f.start();
    SpaceFixture receiver(f, f.login());
    SpaceFixture owner(f, newReceiver(f, receiver.token));
    auto folder = owner.directory(owner.root, "source");
    auto a = owner.directory(folder, "a"), b = owner.directory(folder, "b"), c = owner.directory(folder, "c");
    auto link = create(f, owner.token, folder, '1');
    auto r = success(makeInstanceMetadataResources(*f.activeLease, *f.activeKeys));
    BOOST_REQUIRE(bindInstanceShares(r, *f.activeLease, {}));
    ControlledClock clock(f.controlledUtc);
    auto& store = dynamic_cast<DriveMetadataStore&>(*r.metadata);
    VisitorService visits(store, clock, *r.identity->shares, r.identity->visits, {});
    auto cmd = exchangeCommand(link);
    auto prior = success(visits.prepare(guest, cmd));
    auto grant = std::get<ShareGrant>(success(visits.grant(guest, cmd, prior, false)));
    SaveSharedBatch batch(context(receiver.token), saveCommand(link, grant, receiver.root, { a, b, c }));
    BOOST_REQUIRE(batch.prepare(store, visits, clock));
    BOOST_REQUIRE(!batch.step(store, visits, clock, *r.nodeIds));
    auto user = f.call("GET", "/api/v1/users/me", 200, nullptr, owner.token);
    auto tag = "If-Match: \"user-" + user["id"].get<std::string>() + "-" + user["revision"].get<std::string>() + "\"\r\n";
    f.call("POST", "/api/v1/users/me/deletion", 202, { { "current_password", "fixture-password-only" } }, owner.token, tag);
    BOOST_REQUIRE(!batch.step(store, visits, clock, *r.nodeIds));
    BOOST_REQUIRE(batch.complete());
    auto reply = batch.take();
    BOOST_REQUIRE_EQUAL(reply.size(), 3U);
    auto saved = std::get<NodeId>(reply.front().outcome);
    BOOST_CHECK(receiver.get(saved)["name"] == "a");
    BOOST_CHECK(std::get<BatchRejected>(reply[1].outcome).code == ErrorCode::NotFound);
    BOOST_CHECK(std::get<BatchUnexecuted>(reply[2].outcome).reason == BatchStop::AuthorizationChanged);
}

// 不同链接的附件与预览共享匿名额度。先确认两条流都可读，再由附件一次取走可用额度。
BOOST_AUTO_TEST_CASE(shared_preview_uses_anonymous_budget_and_never_counts_downloads) {
    ContentFixture f(true);
    fixedTime(f);
    f.configureMetadata = [](auto& r) { r.identity->sharing.maxAnonymousDownloadRateKibS = AnonymousDownloadRate::from(8).value(); };
    f.start();
    auto admin = f.login();
    auto id = node(publish(f, admin));
    auto a = create(f, admin, id, '1'), b = create(f, admin, id, '2');
    auto first = std::get<ShareGrant>(success(exchangeLink(f, exchangeCommand(a))));
    auto second = std::get<ShareGrant>(success(exchangeLink(f, exchangeCommand(b))));
    auto preview = [&](bool head = false, VisitorContext ctx = guest) {
        return sendShare<OpenedDownload>(f, ctx, OpenSharedDownload{ access(b, second), id, head, ContentPurpose::Preview });
    };
    auto attachment = success(download(f, a, first));
    auto media = success(preview());
    BOOST_REQUIRE(media.stream && media.allowance);
    BOOST_CHECK(std::get<PreviewType>(media.presentation) == PreviewType::PlainText);
    auto third = success(download(f, a, first));
    denied(preview(), ErrorCode::DownloadConcurrencyLimitReached);
    auto head = success(preview(true));
    BOOST_CHECK(!head.stream && !head.allowance);
    auto logged = success(preview(false, member(admin)));
    auto active = success(usage(f, admin));
    BOOST_CHECK(active.concurrentDownloads == 4 && active.anonymousDownloads == 3);
    auto block = std::make_unique<TransferBlock>();
    auto data = success(waitResult<OwnedTransferBlock>(f, [&](Completion<OwnedTransferBlock> cb) {
        return media.stream->pull(UploadOffset::from(1).value(), 2, block, std::move(cb));
    }));
    BOOST_REQUIRE(data->size == 2 && data->bytes[0] == 'b' && data->bytes[1] == 'c');
    std::size_t credit = 0;
    BOOST_REQUIRE(drive(f.loop, [&] {
        credit = media.allowance->acquire(65536, {});
        if (credit) media.allowance->settle(0);
        return credit >= 2;
    }));
    const auto start = std::chrono::steady_clock::now();
    auto taken = attachment.allowance->acquire(65536, {});
    BOOST_REQUIRE_GE(taken, credit);
    auto rest = media.allowance->acquire(65536, {});
    const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    BOOST_CHECK_LE(static_cast<double>(rest), 1 + 8192 * elapsed);
    if (rest) media.allowance->settle(0);
    attachment.allowance->settle(0);
    BOOST_REQUIRE_EQUAL(media.allowance->acquire(2, {}), 2U);
    media.allowance->settle(2);
    media.stream->consumed(2);
    BOOST_CHECK_EQUAL(success(sendShare<ShareInfo>(f, context(admin), GetShare{ b.share.id })).downloadCount.value(), 0);
    media.stream.reset();
    auto& transfers = dynamic_cast<UploadExecutor&>(f.server->transferDispatcher());
    BOOST_REQUIRE(drive(f.loop, [&] { return transfers.usage().anonymousDownloads == 2; }));
    auto renewed = success(preview());
    BOOST_REQUIRE(renewed.stream);
    BOOST_REQUIRE(sendShare<void>(f, context(admin), RevokeShare{ b.share.id }));
    denied(preview(true), ErrorCode::NotFound);
    denied(preview(), ErrorCode::NotFound);
}
