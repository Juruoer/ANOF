// 验证监听、启动失败、停机屏障与实例独占期。

#include <anof/runtime/InstanceIdentity.h>
#include <anof/runtime/internal/ListenerFailure.h>
#include <tests/support/EventLoopWait.h>
#define BOOST_TEST_MODULE InstanceServerIntegration
#include <anof/infrastructure/config/TomlInstanceConfiguration.h>
#include <anof/infrastructure/crypto/SodiumNodeIdGenerator.h>
#include <anof/infrastructure/crypto/SodiumRequestIdentity.h>
#include <anof/infrastructure/crypto/SodiumSessionTokenCodec.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInstanceMaintenance.h>
#include <anof/infrastructure/persistence/sqlite/SqliteMetadataStore.h>
#include <anof/infrastructure/system/LinuxInstanceLock.h>
#include <anof/infrastructure/system/SystemClock.h>
#include <anof/runtime/InstanceServer.h>
#include <muduox/net/EventLoop.h>
#include <muduox/net/InetAddress.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <tests/integration/InitializedInstance.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <boost/test/unit_test.hpp>
#include <cerrno>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <stdexcept>

namespace anof::testing {
namespace {
using namespace anof::runtime;
using namespace muduox::net;

bool drive(muduox::net::EventLoop& loop, const std::function<bool()>& done,
           const char* file = __builtin_FILE(), int line = __builtin_LINE()) {
    return anof::test::waitFor(loop, done, 3, file, line);
}

/// 控制服务启动阶段和通知异常，分别在停止回调内、对象析构前后探测实例锁。
struct Fixture {
    EventLoop loop;
    std::filesystem::path root;
    bool holdsLease() const {
        auto probe = acquireTestLease(root);
        return !probe && probe.error().code == ErrorCode::Conflict;
    }
    std::unique_ptr<InstanceServer> server;
    std::mutex mutex;
    std::condition_variable changed;
    bool released = false;
    std::atomic<bool> entered{ false };
    unsigned readyCalls = 0, stoppedCalls = 0;
    std::optional<ErrorCode> startupError;
    Fixture() {
        char name[] = "/tmp/anof-startup-XXXXXX";
        auto directory = ::mkdtemp(name);
        if (!directory) throw std::runtime_error("temporary root failed");
        root = directory;
        BOOST_REQUIRE(initializeTestInstance(root));
    }
    ~Fixture() {
        release();
        if (server) {
            server->requestStop();
            if (!drive(loop, [&] { return server->state() == RuntimeState::Stopped; })) std::terminate();
            server.reset();
        }
        std::error_code ignored;
        std::filesystem::remove_all(root, ignored);
    }
    PreparedInstance prepared() {
        InstanceConfiguration configuration;
        configuration.developmentHttp = true;
        configuration.port = 0;
        configuration.metadataQueue = 1;
        configuration.shutdownGraceSeconds = 0;
        auto instance = prepareContentInstance(root);
        BOOST_REQUIRE(instance);
        instance.value().configuration = configuration;
        return std::move(instance).value();
    }
    Result<MetadataWorkerResources> resources() {
        return makeInstanceMetadataResources(root / ".anof" / "metadata.sqlite3");
    }

    /// 使用真实工厂装配服务，与可阻塞的注入启动路径对照。
    void production() {
        auto result = makeInstanceServer(loop, prepared());
        BOOST_REQUIRE(result);
        server = std::move(result).value();
    }

    /// 替换指定工作线程的工厂，同时保留真实实例租约。
    void injected(MetadataExecutor::Factory factory, IdentityExecutor::Factory password = makeInstancePasswordResources) {
        auto tokens = infrastructure::crypto::makeSodiumSessionTokenCodec();
        auto requests = infrastructure::crypto::makeSodiumRequestIdentity();
        BOOST_REQUIRE(tokens);
        BOOST_REQUIRE(requests);
        server = std::make_unique<InstanceServer>(loop, prepared(),
                                                  InstanceCrypto{ std::move(tokens).value(), std::move(requests).value() }, std::move(factory), std::move(password));
    }
    void start(bool throwReady = false, bool throwStopped = false) {
        BOOST_REQUIRE(server->start([this, throwReady](Result<void> result) {
            ++readyCalls;
            if (!result) startupError = result.error().code;
            BOOST_CHECK(holdsLease());
            if (throwReady) throw std::runtime_error("ready observer failed"); }, [this, throwStopped] {
            ++stoppedCalls;
            BOOST_CHECK(holdsLease());
            if (throwStopped) throw std::runtime_error("stopped observer failed"); }));
    }
    void release() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            released = true;
        }
        changed.notify_all();
    }

    /// 暂停在元数据初始化阶段，等待事件循环发出停机请求后再放行。
    Result<MetadataWorkerResources> gated() {
        std::unique_lock<std::mutex> lock(mutex);
        entered = true;
        if (!changed.wait_for(lock, std::chrono::seconds(5), [&] { return released; })) return ErrorCode::InternalError;
        lock.unlock();
        return resources();
    }

    /// 等待终态并核对通知次数及在途计数，再销毁服务验证锁已释放。
    void stopped() {
        BOOST_REQUIRE(drive(loop, [&] { return server->state() == RuntimeState::Stopped; }));
        BOOST_CHECK(holdsLease());
        BOOST_CHECK_EQUAL(server->metadataSnapshot().outstanding, 0U);
        BOOST_CHECK_EQUAL(readyCalls, 1U);
        BOOST_CHECK_EQUAL(stoppedCalls, 1U);
        BOOST_CHECK(!server->ready());
        server.reset();
        BOOST_CHECK(!holdsLease());
    }
};

struct Socket {
    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    Socket() {
        if (fd < 0) throw std::runtime_error("socket failed");
    }
    ~Socket() { ::close(fd); }
};

// 游标密钥只在同一服务生命周期内有效。
BOOST_AUTO_TEST_CASE(cursor_key_belongs_to_one_server_lifetime) {
    Fixture fixture;
    fixture.production();
    auto tag = fixture.server->cursorAuthenticator().sign("bounded-cursor-payload");
    BOOST_REQUIRE(tag);
    fixture.start();
    BOOST_REQUIRE(drive(fixture.loop, [&] { return fixture.server->ready(); }));
    fixture.server->requestStop();
    BOOST_REQUIRE(drive(fixture.loop, [&] { return fixture.server->state() == RuntimeState::Stopped; }));
    auto verified = fixture.server->cursorAuthenticator().verify("bounded-cursor-payload", tag.value());
    BOOST_REQUIRE(verified);
    BOOST_CHECK(verified.value());
    fixture.server.reset();
    fixture.production();
    auto restarted = fixture.server->cursorAuthenticator().verify("bounded-cursor-payload", tag.value());
    BOOST_REQUIRE(restarted);
    BOOST_CHECK(!restarted.value());
    fixture.server.reset();
}

// 不同监听失败原因应映射到稳定的应用错误。
BOOST_AUTO_TEST_CASE(listener_errors_have_stable_application_categories) {
    using internal::listenerFailure;
    BOOST_CHECK(listenerFailure({}) == ErrorCode::InternalError);
    for (const auto stage : { ListenerStage::Socket, ListenerStage::SocketSetup, ListenerStage::ReserveDescriptor,
                              ListenerStage::Bind, ListenerStage::Listen, ListenerStage::LocalAddress }) {
        const auto failure = [&](std::errc code) {
            return listenerFailure({ HttpServer::StartStatus::ListenFailed, { stage, std::make_error_code(code) } });
        };
        BOOST_CHECK(failure(std::errc::permission_denied) == ErrorCode::Forbidden);
        BOOST_CHECK(failure(std::errc::too_many_files_open) == ErrorCode::Retryable);
        BOOST_CHECK(failure(std::errc::not_enough_memory) == ErrorCode::Retryable);
        BOOST_CHECK(failure(std::errc::invalid_argument) == ErrorCode::InternalError);
        BOOST_CHECK(failure(std::errc::address_in_use) ==
                    (stage == ListenerStage::Bind ? ErrorCode::Conflict : ErrorCode::InternalError));
    }
}

// 绑定失败时先回收工作线程，实例锁保留到对象析构。
BOOST_AUTO_TEST_CASE(bind_failure_joins_both_workers_before_stop_and_keeps_real_lock_until_destruction) {
    std::atomic<bool> metadataExited{ false }, passwordExited{ false };
    Fixture fixture;
    Socket listener;
    InetAddress address(0, true);
    BOOST_REQUIRE_EQUAL(::bind(listener.fd, address.getSockAddr(), sizeof(sockaddr_in)), 0);
    BOOST_REQUIRE_EQUAL(::listen(listener.fd, 1), 0);
    sockaddr_in bound{};
    socklen_t length = sizeof bound;
    BOOST_REQUIRE_EQUAL(::getsockname(listener.fd, reinterpret_cast<sockaddr*>(&bound), &length), 0);
    auto locks = infrastructure::system::makeLinuxInstanceLockProvider();
    BOOST_REQUIRE(locks);
    auto prepared = fixture.prepared();
    prepared.configuration.port = ntohs(bound.sin_port);
    auto tokens = infrastructure::crypto::makeSodiumSessionTokenCodec();
    auto requests = infrastructure::crypto::makeSodiumRequestIdentity();
    BOOST_REQUIRE(tokens && requests);
    struct ExitFlag {
        std::atomic<bool>* flag;
        ~ExitFlag() { *flag = true; }
    };
    fixture.server = std::make_unique<InstanceServer>(fixture.loop, std::move(prepared), InstanceCrypto{ std::move(tokens).value(), std::move(requests).value() }, [&] {
            thread_local ExitFlag exited{&metadataExited};
            return fixture.resources(); }, [&] {
            thread_local ExitFlag exited{&passwordExited};
            return makeInstancePasswordResources(); });
    const auto locked = [&] {
        const auto second = locks.value()->acquire(fixture.root);
        BOOST_REQUIRE(!second);
        BOOST_CHECK(second.error().code == ErrorCode::Conflict);
    };
    BOOST_REQUIRE(fixture.server->start([&](Result<void> ready) {
        ++fixture.readyCalls;
        BOOST_REQUIRE(!ready);
        BOOST_CHECK(ready.error().code == ErrorCode::Conflict);
        BOOST_CHECK(!fixture.server->port());
        locked(); }, [&] {
        ++fixture.stoppedCalls;
        BOOST_CHECK(metadataExited.load());
        BOOST_CHECK(passwordExited.load());
        locked(); }));
    BOOST_REQUIRE(drive(fixture.loop, [&] { return fixture.stoppedCalls == 1; }));
    BOOST_CHECK_EQUAL(fixture.readyCalls, 1U);
    BOOST_CHECK(fixture.server->state() == RuntimeState::Stopped);
    BOOST_CHECK(!fixture.server->ready());
    BOOST_CHECK_EQUAL(fixture.server->metadataSnapshot().outstanding, 0U);
    fixture.server->requestStop();
    BOOST_CHECK(!fixture.server->start());
    BOOST_CHECK_EQUAL(fixture.stoppedCalls, 1U);
    locked();
    fixture.server.reset();
    BOOST_CHECK(locks.value()->acquire(fixture.root));
}

// 生产装配等待工作线程就绪才监听，停机期间继续持锁。
BOOST_AUTO_TEST_CASE(production_factory_delays_http_until_worker_ready_and_keeps_lease_through_stop) {
    Fixture fixture;
    fixture.production();
    BOOST_CHECK(!fixture.server->port());
    BOOST_CHECK(!fixture.server->ready());
    fixture.start();
    BOOST_REQUIRE(drive(fixture.loop, [&] { return fixture.readyCalls == 1; }));
    BOOST_CHECK(!fixture.startupError);
    BOOST_REQUIRE(fixture.server->ready());
    BOOST_REQUIRE(fixture.server->port());
    Socket socket;
    InetAddress address(*fixture.server->port(), true);
    BOOST_REQUIRE_EQUAL(::connect(socket.fd, address.getSockAddr(), sizeof(sockaddr_in)), 0);
    const std::string request = "GET /health/ready HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    BOOST_REQUIRE_EQUAL(::send(socket.fd, request.data(), request.size(), MSG_NOSIGNAL | MSG_DONTWAIT), static_cast<ssize_t>(request.size()));
    std::string response;
    BOOST_REQUIRE(drive(fixture.loop, [&] {
        std::array<char, 4096> buffer{};
        const auto n = ::recv(socket.fd, buffer.data(), buffer.size(), MSG_DONTWAIT);
        if (n > 0) response.append(buffer.data(), static_cast<std::size_t>(n));
        if (response.size() > 8192) throw std::runtime_error("response limit");
        return n == 0;
    }));
    BOOST_CHECK(response.find("HTTP/1.1 200 OK\r\n") == 0);
    BOOST_CHECK(response.find("{\"status\":\"ready\"}") != std::string::npos);
    fixture.server->requestStop();
    BOOST_CHECK(!fixture.server->ready());
    fixture.server->requestStop();
    BOOST_CHECK(!fixture.server->start());
    fixture.stopped();
}

// 密码线程启动失败不得监听，直到析构才释放锁。
BOOST_AUTO_TEST_CASE(password_startup_failure_never_binds_and_keeps_lease_until_destruction) {
    Fixture fixture;
    fixture.injected([&] { return fixture.resources(); }, []() -> Result<PasswordWorkerResources> { return ErrorCode::InternalError; });
    fixture.start();
    BOOST_REQUIRE(drive(fixture.loop, [&] { return fixture.server->state() == RuntimeState::Stopped; }));
    BOOST_CHECK(fixture.startupError == ErrorCode::InternalError);
    BOOST_CHECK(!fixture.server->port());
    fixture.stopped();
}

// HTTP 完成清理后才允许停止上传调度。
BOOST_AUTO_TEST_CASE(http_cleanup_precedes_upload_dispatcher_stop) {
    Fixture fixture;
    bool observed = false, accepted = false, completed = false;
    const RequestContext context{ { SessionDigest(SessionDigest::Bytes{}), CredentialMode::Bearer },
                                  RequestId::parse("10000000-0000-0000-0000-000000000001").value() };
    auto prepared = fixture.prepared();
    prepared.configuration.shutdownGraceSeconds = 1;
    http::HttpObservation observation;
    observation.committed = [&](auto) {
        if (observed) return;
        observed = true;
        fixture.server->requestStop();
        BOOST_CHECK(!fixture.server->ready());
        // HTTP 交换仍在回调栈中；上传端口必须保留至 HTTP 清理，供既有流完成。
        auto submission = fixture.server->transferDispatcher().submit(context, GetStorageCommand{},
                                                                      [&](TaskCompletion<StorageView>) { completed = true; });
        accepted = std::holds_alternative<AcceptedTask>(submission);
    };
    auto server = makeInstanceServer(fixture.loop, std::move(prepared), observation);
    BOOST_REQUIRE(server);
    fixture.server = std::move(server).value();
    fixture.start();
    BOOST_REQUIRE(drive(fixture.loop, [&] { return fixture.readyCalls == 1; }));
    BOOST_REQUIRE(fixture.server->port());
    Socket socket;
    InetAddress address(*fixture.server->port(), true);
    BOOST_REQUIRE_EQUAL(::connect(socket.fd, address.getSockAddr(), sizeof(sockaddr_in)), 0);
    const std::string request = "GET /health/live HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    BOOST_REQUIRE_EQUAL(::send(socket.fd, request.data(), request.size(), MSG_NOSIGNAL), static_cast<ssize_t>(request.size()));
    BOOST_REQUIRE(drive(fixture.loop, [&] { return observed; }));
    BOOST_CHECK(accepted);
    ::shutdown(socket.fd, SHUT_RDWR);
    BOOST_REQUIRE(drive(fixture.loop, [&] { return fixture.stoppedCalls == 1; }));
    BOOST_CHECK(completed);
    auto rejected = fixture.server->transferDispatcher().submit(context, GetStorageCommand{}, [](auto) {});
    BOOST_REQUIRE(std::holds_alternative<SubmitError>(rejected));
    BOOST_CHECK(std::get<SubmitError>(rejected) == SubmitError::Stopping);
    fixture.stopped();
}

// 即使尚未创建邀请和分享，也要在监听前发现对应密钥被替换。
BOOST_AUTO_TEST_CASE(replaced_invite_or_share_key_fails_before_listening) {
    for (const auto* name : { "invite.key", "share.key" }) {
        Fixture fixture;
        fixture.production();
        const auto key = fixture.root / ".anof" / name;
        {
            std::ofstream output(key, std::ios::binary | std::ios::trunc);
            output << std::string(32, 'X');
            BOOST_REQUIRE(output.good());
        }
        fixture.start();
        BOOST_REQUIRE(drive(fixture.loop, [&] { return fixture.stoppedCalls == 1; }));
        BOOST_CHECK(fixture.startupError == ErrorCode::IntegrityError);
        BOOST_CHECK(!fixture.server->port());
        fixture.stopped();
        BOOST_CHECK_EQUAL(std::filesystem::file_size(key), 32U);
    }
}

// 缺少数据库时拒绝监听且不创建空库。
BOOST_AUTO_TEST_CASE(missing_database_fails_before_binding_without_creating_database) {
    Fixture fixture;
    fixture.production();
    BOOST_REQUIRE(std::filesystem::remove(fixture.root / ".anof" / "metadata.sqlite3"));
    fixture.start();
    BOOST_REQUIRE(drive(fixture.loop, [&] { return fixture.stoppedCalls == 1; }));
    BOOST_CHECK(fixture.startupError.has_value());
    BOOST_CHECK(!fixture.server->port());
    BOOST_CHECK(!std::filesystem::exists(fixture.root / ".anof" / "metadata.sqlite3"));
    fixture.stopped();
}

// 工作线程初始化期间停机不能发布就绪或提前解锁。
BOOST_AUTO_TEST_CASE(stop_during_worker_initialization_never_publishes_ready_or_releases_lease_early) {
    Fixture fixture;
    fixture.injected([&] { return fixture.gated(); });
    fixture.start();
    BOOST_REQUIRE(drive(fixture.loop, [&] { return fixture.entered.load(); }));
    fixture.server->requestStop();
    BOOST_CHECK(fixture.server->state() == RuntimeState::Stopping);
    BOOST_CHECK(fixture.holdsLease());
    BOOST_CHECK(!fixture.server->port());
    BOOST_CHECK_EQUAL(fixture.stoppedCalls, 0U);
    fixture.release();
    BOOST_REQUIRE(drive(fixture.loop, [&] { return fixture.stoppedCalls == 1; }));
    BOOST_CHECK(fixture.startupError == ErrorCode::Retryable);
    BOOST_CHECK(!fixture.server->port());
    fixture.stopped();
}

// 工作线程工厂抛错时启动失败且不开放 HTTP。
BOOST_AUTO_TEST_CASE(worker_factory_exception_is_a_failed_start_without_http) {
    Fixture fixture;
    fixture.injected([]() -> Result<MetadataWorkerResources> { throw std::runtime_error("worker initialization failed"); });
    fixture.start();
    BOOST_REQUIRE(drive(fixture.loop, [&] { return fixture.stoppedCalls == 1; }));
    BOOST_CHECK(fixture.startupError == ErrorCode::InternalError);
    BOOST_CHECK(!fixture.server->port());
    fixture.stopped();
}

// 就绪通知抛错应触发停机，停止通知抛错不得逃逸。
BOOST_AUTO_TEST_CASE(ready_observer_exception_stops_and_stopped_observer_exception_is_contained) {
    Fixture fixture;
    fixture.production();
    fixture.start(true, true);
    BOOST_REQUIRE(drive(fixture.loop, [&] { return fixture.server->state() == RuntimeState::Stopped; }));
    BOOST_CHECK_EQUAL(fixture.server->notificationExceptions(), 2U);
    fixture.stopped();
}

// 准备参数无效时释放租约且不启动工作线程或 HTTP。
BOOST_AUTO_TEST_CASE(invalid_prepared_configuration_releases_lease_without_worker_or_http) {
    Fixture fixture;
    auto prepared = fixture.prepared();
    prepared.configuration.developmentHttp = false;
    auto result = makeInstanceServer(fixture.loop, std::move(prepared));
    BOOST_REQUIRE(!result);
    BOOST_CHECK(result.error().code == ErrorCode::InvalidArgument);
    BOOST_CHECK(!fixture.holdsLease());
}

// 取消工作线程启动后真实实例锁仍由服务对象持有。
BOOST_AUTO_TEST_CASE(real_lease_survives_cancelled_worker_start_until_instance_destruction) {
    Fixture fixture;
    auto locks = infrastructure::system::makeLinuxInstanceLockProvider();
    BOOST_REQUIRE(locks);
    auto prepared = prepareContentInstance(fixture.root);
    BOOST_REQUIRE(prepared);
    auto tokens = infrastructure::crypto::makeSodiumSessionTokenCodec();
    auto requests = infrastructure::crypto::makeSodiumRequestIdentity();
    BOOST_REQUIRE(tokens && requests);
    fixture.server = std::make_unique<InstanceServer>(fixture.loop, std::move(prepared).value(), InstanceCrypto{ std::move(tokens).value(), std::move(requests).value() }, [&] { return fixture.gated(); }, makeInstancePasswordResources);
    const auto locked = [&] {
        const auto second = locks.value()->acquire(fixture.root);
        BOOST_REQUIRE(!second);
        BOOST_CHECK(second.error().code == ErrorCode::Conflict);
    };
    BOOST_REQUIRE(fixture.server->start([&](Result<void> ready) {
        BOOST_REQUIRE(!ready);
        BOOST_CHECK(ready.error().code == ErrorCode::Retryable);
        ++fixture.readyCalls;
    }));
    BOOST_REQUIRE(drive(fixture.loop, [&] { return fixture.entered.load(); }));
    locked();
    fixture.server->requestStop();
    BOOST_CHECK(fixture.server->state() == RuntimeState::Stopping);
    locked();
    fixture.release();
    BOOST_REQUIRE(drive(fixture.loop, [&] { return fixture.server->state() == RuntimeState::Stopped; }));
    BOOST_CHECK_EQUAL(fixture.readyCalls, 1U);
    BOOST_CHECK(!fixture.server->port());
    locked();
    fixture.server.reset();
    BOOST_CHECK(locks.value()->acquire(fixture.root));
}

// 启动前请求停止后不能再次启动。
BOOST_AUTO_TEST_CASE(stop_before_start_is_terminal) {
    Fixture fixture;
    fixture.production();
    fixture.server->requestStop();
    BOOST_CHECK(fixture.server->state() == RuntimeState::Stopped);
    BOOST_CHECK(!fixture.server->start());
    BOOST_CHECK(!fixture.server->port());
    fixture.server.reset();
    BOOST_CHECK(!fixture.holdsLease());
}

// 内容恢复失败时不监听，先排空任务再释放锁。
BOOST_AUTO_TEST_CASE(content_recovery_failure_never_listens_and_drains_before_lease_release) {
    Fixture fixture;
    const auto unknown = fixture.root / ".anof/uploads/unknown";
    {
        std::ofstream file(unknown);
        file << "preserve";
    }
    fixture.production();
    fixture.start();
    BOOST_REQUIRE(drive(fixture.loop, [&] { return fixture.stoppedCalls == 1; }));
    BOOST_CHECK(fixture.startupError == ErrorCode::IntegrityError);
    BOOST_CHECK(!fixture.server->port());
    BOOST_CHECK(fixture.holdsLease());
    BOOST_CHECK_EQUAL(std::filesystem::file_size(unknown), 8);
    fixture.stopped();
}

// 文件管理任务能在解锁前退出，停机各方不能互相等待。
BOOST_AUTO_TEST_CASE(active_drive_task_retires_before_instance_unlock_without_stop_cycle) {
    std::atomic<bool> armed{ false };
    Fixture fixture;
    struct GatedClock : Clock {
        std::unique_ptr<Clock> inner;
        Fixture& fixture;
        std::atomic<bool>& armed;
        GatedClock(std::unique_ptr<Clock> c, Fixture& f, std::atomic<bool>& a)
            : inner(std::move(c)), fixture(f), armed(a) {}
        UtcTime now() const override {
            if (armed.exchange(false)) {
                std::unique_lock<std::mutex> lock(fixture.mutex);
                fixture.entered = true;
                if (!fixture.changed.wait_for(lock, std::chrono::seconds(5), [&] { return fixture.released; }))
                    throw std::runtime_error("drive gate timeout");
            }
            return inner->now();
        }
    };
    fixture.injected([&]() -> Result<MetadataWorkerResources> {
        auto resources = fixture.resources();
        if (!resources) return resources.error();
        resources.value().clock = std::make_unique<GatedClock>(std::move(resources.value().clock), fixture, armed);
        return std::move(resources).value();
    });
    fixture.start();
    BOOST_REQUIRE(drive(fixture.loop, [&] { return fixture.server->ready(); }));
    // ready可在启动完成项的回调内发布；容量为1时须等该任务退休后再设置业务闸门。
    BOOST_REQUIRE(drive(fixture.loop, [&] { return fixture.server->metadataSnapshot().outstanding == 0; }));
    const RequestContext context{ { SessionDigest(SessionDigest::Bytes{}), CredentialMode::Bearer },
                                  RequestId::parse("10000000-0000-0000-0000-000000000001").value() };
    unsigned completed = 0;
    armed = true;
    const auto trash = TrashId::parse("10000000-0000-0000-0000-000000000001").value();
    auto task = fixture.server->driveDispatcher().submit(context,
                                                         PurgeTrashCommand{ trash, TrashCondition{ trash, {} } },
                                                         [&](TaskCompletion<void> c) {
                                                             BOOST_REQUIRE(std::holds_alternative<Result<void>>(c.outcome));
                                                             auto& result = std::get<Result<void>>(c.outcome);
                                                             BOOST_REQUIRE(!result);
                                                             BOOST_CHECK(result.error().code == ErrorCode::Unauthenticated);
                                                             BOOST_CHECK(fixture.holdsLease());
                                                             ++completed;
                                                         });
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(task));
    BOOST_REQUIRE(drive(fixture.loop, [&] { return fixture.entered.load(); }));
    fixture.server->requestStop();
    bool stopObserved = false;
    fixture.loop.queueInLoop([&] { stopObserved = true; });
    BOOST_REQUIRE(drive(fixture.loop, [&] { return stopObserved; }));
    // 上传清理也可能等待metadata；不要求worker在运行中Drive退休前进入Stopping。
    BOOST_CHECK(fixture.server->state() == RuntimeState::Stopping);
    BOOST_CHECK(fixture.holdsLease());
    BOOST_CHECK_EQUAL(fixture.stoppedCalls, 0);
    BOOST_CHECK_EQUAL(completed, 0);
    fixture.release();
    fixture.stopped();
    BOOST_CHECK_EQUAL(completed, 1);
}

}  // namespace
}  // namespace anof::testing
