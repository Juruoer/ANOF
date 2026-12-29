// 为真实 HTTP 测试管理临时实例、连接、账户和请求收发。

#pragma once
#include <anof/application/identity/IdentityService.h>
#include <anof/application/ports/DriveMetadataStore.h>
#include <anof/application/ports/HistoryDeletion.h>
#include <anof/application/ports/InviteHistoryRepository.h>
#include <anof/infrastructure/config/TomlInstanceConfiguration.h>
#include <anof/infrastructure/crypto/SodiumRequestIdentity.h>
#include <anof/infrastructure/crypto/SodiumSessionTokenCodec.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceMaintenance.h>
#include <anof/infrastructure/system/LinuxInstanceLock.h>
#include <anof/runtime/InstanceIdentity.h>
#include <anof/runtime/InstanceServer.h>
#include <muduox/net/EventLoop.h>
#include <muduox/net/InetAddress.h>
#include <sys/socket.h>
#include <tests/integration/InitializedInstance.h>
#include <tests/integration/TransferFaultStore.h>
#include <tests/support/EventLoopWait.h>
#include <unistd.h>

#include <atomic>
#include <boost/test/unit_test.hpp>
#include <condition_variable>
#include <mutex>
#include <nlohmann/json.hpp>
using namespace anof;
using namespace anof::runtime;
using namespace anof::infrastructure;
using Json = nlohmann::json;
namespace {
bool drive(muduox::net::EventLoop& loop, const std::function<bool()>& done,
           const char* file = __builtin_FILE(), int line = __builtin_LINE()) {
    return anof::test::waitFor(loop, done, 5, file, line);
}
/// 保留未消费的响应数据，供测试分段发送和观察对端关闭。
struct Client {
    int fd;
    std::string bytes;
    bool eof = false;
    std::size_t limit = 512 * 1024;
    explicit Client(std::uint16_t port, bool ipv6 = false) : fd(::socket(ipv6 ? AF_INET6 : AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)) {
        if (fd < 0) throw std::runtime_error("socket failed");
        muduox::net::InetAddress address(port, true, ipv6);
        if (::connect(fd, address.getSockAddr(), ipv6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in)) != 0) {
            ::close(fd);
            throw std::runtime_error("connect failed");
        }
    }
    ~Client() { ::close(fd); }
    void send(const std::string& text) {
        BOOST_REQUIRE_EQUAL(::send(fd, text.data(), text.size(), MSG_NOSIGNAL | MSG_DONTWAIT), static_cast<ssize_t>(text.size()));
    }
    void read() {
        char buffer[4096];
        for (;;) {
            auto n = ::recv(fd, buffer, sizeof buffer, MSG_DONTWAIT);
            if (n > 0) {
                bytes.append(buffer, static_cast<std::size_t>(n));
                if (bytes.size() > limit) throw std::runtime_error("response limit");
            } else if (n == 0 || (n < 0 && errno == ECONNRESET)) {
                eof = true;
                return;
            } else if (errno == EINTR)
                continue;
            else if (errno == EAGAIN || errno == EWOULDBLOCK)
                return;
            else
                throw std::runtime_error("receive failed");
        }
    }
};
std::string request(std::string method, std::string path, const Json& body = nullptr, std::string token = {}, std::string extra = {}) {
    std::string text = method + " " + path + " HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n" + extra;
    if (!token.empty()) text += "Authorization: Bearer " + token + "\r\n";
    if (body.is_null()) return text + "\r\n";
    auto json = body.dump();
    return text + "Content-Type: application/json\r\nContent-Length: " + std::to_string(json.size()) + "\r\n\r\n" + json;
}
Json loginBody(std::string name = "administrator") { return { { "login", name }, { "password", "fixture-password-only" }, { "credential_mode", "bearer" } }; }
inline Json registration(std::string name, std::string token) { return { { "login", name }, { "display_name", name }, { "password", "fixture-password-only" }, { "invite_token", token } }; }
/// 由测试显式放行被阻塞的工作，避免依靠固定延时构造竞争。
struct Gate {
    std::mutex mutex;
    std::condition_variable cv;
    std::atomic<bool> entered{ false };
    bool released = false;
    void release() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            released = true;
        }
        cv.notify_all();
    }
};
/// 在真实验密流程中插入可控等待点。
struct Hasher final : PasswordHasher {
    std::unique_ptr<PasswordHasher> inner;
    Gate& gate;
    Hasher(std::unique_ptr<PasswordHasher> value, Gate& g) : inner(std::move(value)), gate(g) {}
    Result<EncodedPasswordHash> hash(const PasswordInput& input) override { return inner->hash(input); }
    Result<bool> verify(const PasswordInput& input, const EncodedPasswordHash& encoded) override {
        gate.entered = true;
        std::unique_lock<std::mutex> lock(gate.mutex);
        if (!gate.cv.wait_for(lock, std::chrono::seconds(4), [&] { return gate.released; })) return ErrorCode::InternalError;
        lock.unlock();
        return inner->verify(input, encoded);
    }
};
/// 记录身份审计是否经过当前事务。
struct AuditProbe final : IdentityAuditRepository {
    IdentityAuditRepository& inner;
    bool wrote = false;
    explicit AuditProbe(IdentityAuditRepository& value) : inner(value) {}
    Result<void> append(const IdentityEvent& event) override {
        wrote = true;
        return inner.append(event);
    }
};
/// 标记触发文件管理审计的事务。
struct DriveAuditProbe final : DriveAuditRepository {
    DriveAuditRepository& inner;
    bool wrote = false;
    explicit DriveAuditProbe(DriveAuditRepository& value) : inner(value) {}
    Result<void> append(const DriveEvent& event) override {
        wrote = true;
        return inner.append(event);
    }
};
/// 跟踪邀请相关写入，供提交边界注入故障。
struct InviteAuditProbe final : InviteRepository, InviteHistoryRepository, InviteDeletionRepository {
    InviteRepository& inner;
    InviteHistoryRepository& historyRepo;
    bool wrote = false;
    explicit InviteAuditProbe(InviteRepository& repo)
        : inner(repo), historyRepo(dynamic_cast<InviteHistoryRepository&>(repo)) {}
    Result<std::optional<InviteInfo>> find(InviteId id) override { return inner.find(id); }
    Result<void> insert(const NewInvite& invite) override { return inner.insert(invite); }
    Result<InviteInfo> consume(const InviteDigest& digest, UtcTime now) override { return inner.consume(digest, now); }
    Result<bool> revoke(InviteId id, UtcTime now) override { return inner.revoke(id, now); }
    Result<InviteKeyId> inviteKeyId() override { return historyRepo.inviteKeyId(); }
    Result<std::optional<InviteHistoryRecord>> history(InviteId id) override { return historyRepo.history(id); }
    Result<void> deleteInvite(UserId actor, InviteId id, RequestId request, UtcTime now) override {
        auto result = dynamic_cast<InviteDeletionRepository&>(inner).deleteInvite(actor, id, request, now);
        wrote = bool(result);
        return result;
    }
    Result<void> appendAccess(const InviteAccessEvent& event) override {
        wrote = true;
        return historyRepo.appendAccess(event);
    }
};
/// 转发真实事务，按命中的写入类型模拟提交回执丢失。
struct UncertainTransaction final : DriveTransaction, DirectoryCopyRepository, TransferPolicyRepository, DownloadConcurrencyRepository {
    std::unique_ptr<MetadataTransaction> inner;
    AuditProbe audit;
    DriveAuditProbe driveAuditProbe;
    InviteAuditProbe inviteProbe{ inner->invites() };
    explicit UncertainTransaction(std::unique_ptr<MetadataTransaction> value)
        : inner(std::move(value)),
          audit(inner->identityAudit()),
          driveAuditProbe(dynamic_cast<DriveTransaction&>(*inner).driveAudit()) {}
    TransferPolicyRepository& policies() { return dynamic_cast<TransferPolicyRepository&>(*inner); }
    Result<ConcurrencyLimitSetting> downloadLimit(UserId id) override {
        return dynamic_cast<DownloadConcurrencyRepository&>(*inner).downloadLimit(id);
    }
    Result<ConcurrencyLimitSetting> setDownloadLimit(UserId id, Revision revision, std::optional<TransferCount> limit,
                                                     PolicyChangeActor actor) override {
        return dynamic_cast<DownloadConcurrencyRepository&>(*inner).setDownloadLimit(id, revision, limit, actor);
    }
    Result<UploadLimitSetting> uploadLimit(UserId id) override { return policies().uploadLimit(id); }
    Result<RateSetting> instanceRates() override { return policies().instanceRates(); }
    Result<RateSetting> userRates(UserId id) override { return policies().userRates(id); }
    Result<UploadLimitSetting> setUploadLimit(UserId id, Revision rev, std::optional<TransferCount> v, PolicyChangeActor actor) override {
        return policies().setUploadLimit(id, rev, v, actor);
    }
    Result<RateSetting> setInstanceRates(Revision rev, TransferRateOverrides v, PolicyChangeActor actor) override {
        return policies().setInstanceRates(rev, v, actor);
    }
    Result<RateSetting> setUserRates(UserId id, Revision rev, TransferRateOverrides v, PolicyChangeActor actor) override {
        return policies().setUserRates(id, rev, v, actor);
    }
    Result<NodeDetails> copyDirectory(const DirectoryCopyPlan& plan, RequestId request) override {
        auto copied = dynamic_cast<DirectoryCopyRepository&>(*inner).copyDirectory(plan, request);
        if (copied) driveAuditProbe.wrote = true;
        return copied;
    }
    NodeAccountingRepository& nodeAccounting() override { return inner->nodeAccounting(); }
    TreeRepository& tree() override { return dynamic_cast<DriveTransaction&>(*inner).tree(); }
    TrashRepository& trash() override { return dynamic_cast<DriveTransaction&>(*inner).trash(); }
    DriveAuditRepository& driveAudit() override { return driveAuditProbe; }
    AuthorizationReader& authorization() override { return inner->authorization(); }
    UserRepository& users() override { return inner->users(); }
    SessionRepository& sessions() override { return inner->sessions(); }
    InviteRepository& invites() override { return inviteProbe; }
    SpaceRepository& spaces() override { return inner->spaces(); }
    FileNodeRepository& nodes() override { return dynamic_cast<TransferTransaction&>(*inner).nodes(); }
    DriveQuotaRepository& quotas() override { return dynamic_cast<DriveTransaction&>(*inner).quotas(); }
    DriveUploadRepository& uploads() override { return dynamic_cast<DriveTransaction&>(*inner).uploads(); }
    LifecycleBlobRepository& blobs() override { return dynamic_cast<DriveTransaction&>(*inner).blobs(); }
    DriveStorageRepository& storage() override { return dynamic_cast<DriveTransaction&>(*inner).storage(); }
    TransferAuditRepository& transferAudit() override { return dynamic_cast<TransferTransaction&>(*inner).transferAudit(); }
    SettingsRepository& settings() override { return inner->settings(); }
    AuditRepository& directoryAudit() override { return inner->directoryAudit(); }
    IdentityAuditRepository& identityAudit() override { return audit; }
    Result<void> commit() override {
        auto result = inner->commit();
        return result && (audit.wrote || driveAuditProbe.wrote || inviteProbe.wrote) ? Result<void>{ ErrorCode::CommitOutcomeUnknown } : result;
    }
};
/// 在实例使用的连接外包装故障注入，保留真实仓储行为。
struct UncertainStore final : DriveMetadataStore {
    std::unique_ptr<MetadataStore> inner;
    explicit UncertainStore(std::unique_ptr<MetadataStore> value) : inner(std::move(value)) {}
    Result<std::unique_ptr<DriveReadSnapshot>> beginDriveRead() override { return dynamic_cast<DriveMetadataStore&>(*inner).beginDriveRead(); }
    Result<std::unique_ptr<DriveTransaction>> beginDriveWrite() override {
        auto tx = dynamic_cast<DriveMetadataStore&>(*inner).beginDriveWrite();
        if (!tx) return tx.error();
        return std::unique_ptr<DriveTransaction>(new UncertainTransaction(std::move(tx).value()));
    }
    Result<std::unique_ptr<TransferReadSnapshot>> beginTransferRead() override {
        return dynamic_cast<TransferMetadataStore&>(*inner).beginTransferRead();
    }
    Result<std::unique_ptr<TransferTransaction>> beginTransferWrite() override {
        auto tx = dynamic_cast<TransferMetadataStore&>(*inner).beginTransferWrite();
        if (!tx) return tx.error();
        return std::unique_ptr<TransferTransaction>(new UncertainTransaction(std::move(tx).value()));
    }
    Result<std::unique_ptr<MetadataReadSnapshot>> beginRead() override { return inner->beginRead(); }
    Result<std::unique_ptr<MetadataTransaction>> beginWrite() override {
        auto result = inner->beginWrite();
        if (!result) return result.error();
        return std::unique_ptr<MetadataTransaction>(new UncertainTransaction(std::move(result).value()));
    }
};
/// 测试线程设置读数，元数据线程读取，不调整系统时钟。
struct ControlledClock final : Clock {
    std::shared_ptr<std::atomic<std::int64_t>> micros;
    explicit ControlledClock(std::shared_ptr<std::atomic<std::int64_t>> value) : micros(std::move(value)) {}
    UtcTime now() const override { return UtcTime{ std::chrono::microseconds{ micros->load() } }; }
};
/// 管理真实监听、请求凭据和临时实例，允许重启后观察同一份数据。
struct Fixture {
    std::filesystem::path root;
    muduox::net::EventLoop loop;
    Gate gate;
    std::shared_ptr<std::atomic<std::int64_t>> controlledUtc;
    anof::test::CommitFault transferFault;
    std::function<void(MetadataWorkerResources&)> configureMetadata;
    std::unique_ptr<InstanceServer> server;
    const InstanceLease* activeLease = nullptr;
    const ContentProtection* activeKeys = nullptr;
    explicit Fixture(std::int64_t budget = 1048576, bool browser = false, std::string listenAddress = "127.0.0.1",
                     std::size_t metadataQueue = InstanceConfiguration{}.metadataQueue,
                     TransferPolicySettings policy = {}, ContentConfiguration content = {}) {
        char pattern[] = "/tmp/anof-http-identity-XXXXXX";
        auto* path = ::mkdtemp(pattern);
        BOOST_REQUIRE(path);
        root = path;
        auto options = anof::testing::testInitOptions(root);
        options.instance.configuration.content = std::move(content);
        options.instance.configuration.shutdownGraceSeconds = 0;
        // 功能测试采用正常配置；容量1的拒绝语义由显式过载用例覆盖。
        options.instance.configuration.metadataQueue = metadataQueue;
        options.instance.configuration.transferPolicy = policy;
        options.instance.configuration.listenAddress = std::move(listenAddress);
        options.contentBudget = ByteCount::from(budget).value();
        if (browser) {
            auto& c = options.instance.configuration;
            c.developmentHttp = false;
            c.webEnabled = true;
            c.publicOrigin = "https://cloud.test";
            c.trustedProxies = { "127.0.0.1" };
        }
        BOOST_REQUIRE(initializeInstance(options, PasswordInput::parse("fixture-password-only").value()));
    }
    ~Fixture() {
        gate.release();
        stop();
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
    void stop() {
        if (!server) return;
        server->requestStop();
        if (!drive(loop, [&] { return server->state() == RuntimeState::Stopped; })) std::terminate();
        server.reset();
        activeLease = nullptr;
        activeKeys = nullptr;
    }
    /// 按场景注入密码线程、事务故障或停机宽限期，启动真实服务。
    void start(IdentityExecutor::Factory password = {}, bool uncertain = false, bool transferFaults = false, double grace = 0) {
        auto prepared = prepareContentInstance(root);
        BOOST_REQUIRE(prepared);
        prepared.value().configuration.shutdownGraceSeconds = grace;
        activeLease = prepared.value().lease.get();
        activeKeys = prepared.value().protection.get();
        if (!password && !uncertain && !transferFaults && !controlledUtc && !configureMetadata) {
            auto created = makeInstanceServer(loop, std::move(prepared).value());
            BOOST_REQUIRE(created);
            server = std::move(created).value();
        } else {
            auto codec = crypto::makeSodiumSessionTokenCodec();
            auto ids = crypto::makeSodiumRequestIdentity();
            BOOST_REQUIRE(codec && ids);
            auto* lease = prepared.value().lease.get();
            auto* keys = prepared.value().protection.get();
            auto sharing = prepared.value().configuration.sharing;
            server = std::make_unique<InstanceServer>(
                loop, std::move(prepared).value(), InstanceCrypto{ std::move(codec).value(), std::move(ids).value() },
                [this, uncertain, transferFaults, lease, keys, sharing]() -> Result<MetadataWorkerResources> {
                    auto resources = makeInstanceMetadataResources(*lease, *keys);
                    if (!resources) return resources.error();
                    auto bound = bindInstanceShares(resources.value(), *lease, sharing);
                    if (!bound) return bound.error();
                    if (configureMetadata) configureMetadata(resources.value());
                    if (controlledUtc) resources.value().clock = std::make_unique<ControlledClock>(controlledUtc);
                    if (transferFaults) {
                        auto* store = dynamic_cast<TransferMetadataStore*>(resources.value().metadata.get());
                        if (!store) return ErrorCode::InternalError;
                        resources.value().metadata.release();
                        resources.value().metadata = std::make_unique<anof::test::TransferFaultStore>(
                            std::unique_ptr<TransferMetadataStore>(store), transferFault);
                    }
                    if (uncertain)
                        resources.value().metadata =
                            std::make_unique<UncertainStore>(std::move(resources.value().metadata));
                    return std::move(resources).value();
                },
                password ? std::move(password) : IdentityExecutor::Factory{ makeInstancePasswordResources });
        }
        bool ready = false;
        BOOST_REQUIRE(server->start([&](Result<void> result) { BOOST_REQUIRE(result); ready = true; }));
        BOOST_REQUIRE(drive(loop, [&] { return ready; }));
        BOOST_REQUIRE(server->ready());
    }
    std::string exchange(const std::string& text) {
        Client client(*server->port());
        client.send(text);
        BOOST_REQUIRE(drive(loop, [&] { client.read(); return client.eof; }));
        return client.bytes;
    }
    Json call(std::string method, std::string path, int status, const Json& body = nullptr, std::string token = {}, std::string extra = {}) {
        auto wire = exchange(request(method, path, body, token, extra));
        BOOST_REQUIRE_MESSAGE(wire.find("HTTP/1.1 " + std::to_string(status) + " ") == 0,
                              method << " " << path.substr(0, path.find('?')) << " expected=" << status << " response=" << wire.substr(0, wire.find("\r\n")));
        BOOST_CHECK(wire.find("cache-control: no-store\r\n") != std::string::npos);
        BOOST_CHECK(wire.find("x-request-id: ") != std::string::npos);
        auto split = wire.find("\r\n\r\n");
        BOOST_REQUIRE(split != std::string::npos);
        auto payload = wire.substr(split + 4);
        if (status == 204) {
            BOOST_CHECK(payload.empty());
            return nullptr;
        }
        return Json::parse(payload);
    }
    std::string login(std::string name = "administrator") { return call("POST", "/api/v1/auth/sessions", 201, loginBody(name))["access_token"]; }
    /// 从另一入口检查实例锁仍受保护。
    void locked() {
        auto locks = system::makeLinuxInstanceLockProvider();
        BOOST_REQUIRE(locks);
        auto lock = locks.value()->acquire(root);
        BOOST_REQUIRE(!lock);
        BOOST_CHECK(lock.error().code == ErrorCode::Conflict);
    }
};
}  // namespace
