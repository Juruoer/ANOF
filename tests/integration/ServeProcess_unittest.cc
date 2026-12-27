// 从进程外检查前台服务启动、信号停机与实例锁交接。

#include <tests/diagnostics/ProcessSnapshot.h>
#include <tests/diagnostics/WaitTrace.h>

#include <nlohmann/json.hpp>
#define BOOST_TEST_MODULE ServeProcess
#include <anof/infrastructure/system/LinuxInstanceLock.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <tests/integration/InitializedInstance.h>
#include <tests/integration/TestContentKey.h>
#include <unistd.h>

#include <array>
#include <boost/test/unit_test.hpp>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace anof;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

/// 从独立进程观察真实退出码和输出，测试提前退出时回收尚未停止的子进程。
struct Process {
    pid_t pid = -1;
    int output = -1;
    std::optional<int> status;
    std::string text;
    explicit Process(std::vector<std::string> arguments) {
        arguments.insert(arguments.begin(), ANOF_EXECUTABLE);
        std::vector<char*> argv;
        for (auto& argument : arguments) argv.push_back(argument.data());
        argv.push_back(nullptr);
        int pipe[2];
        if (::pipe2(pipe, O_CLOEXEC) != 0) throw std::runtime_error("pipe failed");
        pid = ::fork();
        if (pid == 0) {
            const rlimit noCore{ 0, 0 };
            (void)::setrlimit(RLIMIT_CORE, &noCore);
            ::alarm(10);
            if (::dup2(pipe[1], STDOUT_FILENO) < 0 || ::dup2(pipe[1], STDERR_FILENO) < 0) ::_exit(120);
            ::close(pipe[0]);
            ::close(pipe[1]);
            ::execv(argv[0], argv.data());
            ::_exit(121);
        }
        ::close(pipe[1]);
        if (pid < 0) {
            ::close(pipe[0]);
            throw std::runtime_error("fork failed");
        }
        output = pipe[0];
        if (::fcntl(output, F_SETFL, O_NONBLOCK) != 0) {
            ::kill(pid, SIGKILL);
            ::waitpid(pid, nullptr, 0);
            ::close(output);
            throw std::runtime_error("fcntl failed");
        }
    }
    ~Process() {
        if (!status && pid > 0) {
            ::kill(pid, SIGKILL);
            while (::waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
            }
        }
        if (output >= 0) ::close(output);
    }
    void read() {
        std::array<char, 4096> buffer{};
        for (;;) {
            const auto n = ::read(output, buffer.data(), buffer.size());
            if (n > 0) {
                text.append(buffer.data(), static_cast<std::size_t>(n));
                if (text.size() > 256 * 1024) throw std::runtime_error("process output limit");
            } else if (n == 0 || errno == EAGAIN || errno == EWOULDBLOCK)
                return;
            else if (errno == EINTR)
                continue;
            else
                throw std::runtime_error("read failed");
        }
    }
    bool wait(const std::function<bool()>& predicate, double seconds = 4) {
        const auto deadline = Clock::now() + std::chrono::duration<double>(seconds);
        do {
            read();
            if (!status) {
                int value;
                const auto child = ::waitpid(pid, &value, WNOHANG);
                if (child == pid) {
                    status = value;
                    read();
                } else if (child < 0 && errno != EINTR)
                    throw std::runtime_error("waitpid failed");
            }
            if (predicate()) return true;
            if (status) return false;
            pollfd descriptor{ output, POLLIN, 0 };
            (void)::poll(&descriptor, 1, 10);
        } while (Clock::now() < deadline);
        return false;
    }
    unsigned short ready() {
        std::optional<unsigned short> port;
        BOOST_REQUIRE_MESSAGE(wait([&] {
                                  std::istringstream lines(text);
                                  std::string line;
                                  while (std::getline(lines, line)) {
                                      auto j = nlohmann::json::parse(line, nullptr, false);
                                      if (j.is_object() && j.value("event", "") == "ANOF_READY")
                                          port = j.at("port").get<unsigned short>();
                                  }
                                  return port.has_value();
                              }),
                              text);
        return *port;
    }
    void exited(int code) {
        anof::test::WaitTrace trace(__FILE__, __LINE__);
        trace.event("process_exit_wait_begin");
        const bool done = wait([&] { return status.has_value(); });
        trace.event(done ? "process_exited" : "process_exit_timeout", done);
        if (std::getenv("ANOF_SHUTDOWN_TRACE")) std::fprintf(stderr, "CHILD_TRACE pid=%ld\n%s\n", static_cast<long>(pid), text.c_str());
        if (!done && std::getenv("ANOF_SHUTDOWN_TRACE")) anof::test::processSnapshot(pid);
        BOOST_REQUIRE_MESSAGE(done, text);
        BOOST_REQUIRE_MESSAGE(WIFEXITED(*status), text);
        BOOST_CHECK_EQUAL(WEXITSTATUS(*status), code);
    }
    void stop(int signal) {
        BOOST_REQUIRE_EQUAL(::kill(pid, signal), 0);
        exited(0);
    }
};

struct Fixture : TestKey {
    fs::path root;
    std::string config;
    explicit Fixture(bool encrypted = false) : TestKey(encrypted) {
        char name[] = "/tmp/anof-serve-process-XXXXXX";
        auto created = ::mkdtemp(name);
        if (!created) throw std::runtime_error("mkdtemp failed");
        root = created;
        auto options = anof::testing::testInitOptions(root);
        if (encrypted) options.instance.configuration.content = { anof::ContentFormat::XChaCha20Poly1305V1, key };
        BOOST_REQUIRE(anof::runtime::initializeInstance(options, anof::PasswordInput::parse("fixture-password-only").value()));
        std::ifstream input(root / ".anof/config.toml");
        config.assign(std::istreambuf_iterator<char>(input), {});
        BOOST_REQUIRE(!config.empty());
    }
    void configure(const std::string& property, const std::string& value) {
        const auto start = config.find(property + " = ");
        BOOST_REQUIRE(start != std::string::npos);
        auto updated = config;
        updated.replace(start, config.find('\n', start) - start, property + " = " + value);
        write("config.toml", updated);
    }
    ~Fixture() {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }
    void write(const char* file, const std::string& contents) {
        auto path = root / ".anof" / file;
        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        stream << contents;
        stream.close();
        BOOST_REQUIRE(stream);
        BOOST_REQUIRE_EQUAL(::chmod(path.c_str(), 0600), 0);
    }
    std::vector<std::string> arguments() const { return { "serve", "--root", root.string() }; }
    void lockAvailable(bool expected) {
        auto locks = infrastructure::system::makeLinuxInstanceLockProvider();
        BOOST_REQUIRE(locks);
        auto lease = locks.value()->acquire(root);
        BOOST_CHECK_EQUAL(bool(lease), expected);
        if (!expected && !lease) BOOST_CHECK(lease.error().code == ErrorCode::Conflict);
    }
};

/// 用实际连接保持请求在途，供测试检查信号停机期间的锁所有权。
struct Client {
    int fd = -1;
    Process* process;
    Client(unsigned short port, Process& child) : process(&child) {
        fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) throw std::runtime_error("socket failed");
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(port);
        if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof address) != 0) {
            ::close(fd);
            throw std::runtime_error("connect failed");
        }
    }
    ~Client() { ::close(fd); }
    void send(const std::string& text) {
        BOOST_REQUIRE_EQUAL(::send(fd, text.data(), text.size(), MSG_NOSIGNAL | MSG_DONTWAIT), static_cast<ssize_t>(text.size()));
    }
    std::string receive(bool interim = false) {
        const auto deadline = Clock::now() + std::chrono::seconds(3);
        std::string text;
        while (Clock::now() < deadline) {
            // 同时排空子进程日志，避免测试捕获管道阻塞服务的关闭路径。
            process->read();
            char buffer[4096];
            const auto n = ::recv(fd, buffer, sizeof buffer, MSG_DONTWAIT);
            if (n > 0)
                text.append(buffer, static_cast<std::size_t>(n));
            else if (n == 0)
                return text;
            else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
                throw std::runtime_error("recv failed");
            if (text.size() > 65536) throw std::runtime_error("HTTP output limit");
            if (interim && text.find("100 Continue\r\n\r\n") != std::string::npos) return text;
            pollfd descriptor{ fd, POLLIN, 0 };
            (void)::poll(&descriptor, 1, 10);
        }
        throw std::runtime_error("HTTP timeout");
    }
};

// 命令行拒绝未知命令和不完整参数。
BOOST_AUTO_TEST_CASE(command_line_rejects_unsupported_or_incomplete_commands) {
    for (const auto& arguments :
         std::vector<std::vector<std::string>>{ {},
                                                { "init" },
                                                { "serve" },
                                                { "login" },
                                                { "--profile", "old", "me" },
                                                { "--json", "serve", "--root", "/tmp" },
                                                { "serve", "--root", "/tmp", "--disable-auth" } }) {
        Process process(arguments);
        process.exited(2);
        BOOST_CHECK(process.text.find("ANOF_READY") == std::string::npos);
    }
    Process help({ "serve", "--help" });
    help.exited(0);
    BOOST_CHECK(help.text.find("--root") != std::string::npos);
}

// 加密实例重启时拒绝错误密钥并释放锁。
BOOST_AUTO_TEST_CASE(encrypted_restart_rejects_wrong_key_and_releases_lock) {
    Fixture fixture(true);
    for (char value : { 'k', 'x', 'k' }) {
        fixture.writeKey(value);
        Process process(fixture.arguments());
        if (value == 'x') {
            process.exited(3);
            BOOST_CHECK(process.text.find(fixture.key.string()) == std::string::npos);
        } else {
            process.ready();
            fixture.lockAvailable(false);
            process.stop(SIGTERM);
        }
        fixture.lockAvailable(true);
    }
}

// 真实实例响应两种终止信号后均可重启。
BOOST_AUTO_TEST_CASE(real_preparation_http_sigterm_and_sigint_allow_restart) {
    Fixture fixture;
    for (int signal : { SIGTERM, SIGINT }) {
        Process process(fixture.arguments());
        const auto port = process.ready();
        fixture.lockAvailable(false);
        Client client(port, process);
        client.send("GET /health/ready HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
        const auto response = client.receive();
        BOOST_CHECK(response.find("HTTP/1.1 200 OK\r\n") == 0);
        Client unauthorized(port, process);
        const std::string json = R"({"space_id":"00000000-0000-4000-8000-000000000001","parent_id":"00000000-0000-4000-8000-000000000001","name":"denied"})";
        unauthorized.send("POST /api/v1/nodes HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\nContent-Type: application/json\r\nAuthorization: Bearer " +
                          std::string(43, 'A') + "\r\nContent-Length: " + std::to_string(json.size()) + "\r\n\r\n" + json);
        BOOST_CHECK(unauthorized.receive().find("HTTP/1.1 401 Unauthorized\r\n") == 0);
        process.stop(signal);
        BOOST_CHECK(process.text.find("ANOF_STOPPED") != std::string::npos);
        fixture.lockAvailable(true);
    }
}

// 第二个进程启动失败不影响已运行实例。
BOOST_AUTO_TEST_CASE(second_process_is_rejected_without_disturbing_live_instance) {
    Fixture fixture;
    Process first(fixture.arguments());
    const auto port = first.ready();
    Process second(fixture.arguments());
    second.exited(3);
    BOOST_CHECK(second.text.find("\"stage\":\"prepare\"") != std::string::npos && second.text.find("\"code\":\"CONFLICT\"") != std::string::npos);
    BOOST_CHECK(second.text.find("ANOF_READY") == std::string::npos);
    Client client(port, first);
    client.send("GET /health/live HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
    BOOST_CHECK(client.receive().find("HTTP/1.1 200 OK\r\n") == 0);
    first.stop(SIGTERM);
    fixture.lockAvailable(true);
}

// 准备失败应释放锁且不重建缺失的元数据。
BOOST_AUTO_TEST_CASE(preparation_failure_releases_lock_and_does_not_create_missing_metadata) {
    Fixture fixture;
    fixture.write("config.toml", "development_http=true\nsecret_unknown_key='DO_NOT_LOG_THIS'\n");
    Process invalid(fixture.arguments());
    invalid.exited(3);
    BOOST_CHECK(invalid.text.find("INVALID_ARGUMENT") != std::string::npos);
    BOOST_CHECK(invalid.text.find("DO_NOT_LOG_THIS") == std::string::npos);
    fixture.lockAvailable(true);
    fixture.write("config.toml", fixture.config);
    fs::remove(fixture.root / ".anof/metadata.sqlite3");
    Process missing(fixture.arguments());
    missing.exited(3);
    BOOST_CHECK(missing.text.find("INTEGRITY_ERROR") != std::string::npos);
    BOOST_CHECK(!fs::exists(fixture.root / ".anof/metadata.sqlite3"));
    fixture.lockAvailable(true);
}

// 收到信号后需等活动 HTTP 请求清理完毕才解锁。
BOOST_AUTO_TEST_CASE(signal_waits_for_active_http_cleanup_before_unlocking) {
    Fixture fixture;
    fixture.configure("shutdown_grace_seconds", "1");
    Process process(fixture.arguments());
    const auto port = process.ready();
    Client partial(port, process);
    partial.send("POST /api/v1/nodes HTTP/1.1\r\nHost: localhost\r\nAuthorization: Bearer " + std::string(43, 'A') +
                 "\r\nContent-Type: application/json\r\nContent-Length: 100\r\nExpect: 100-continue\r\n\r\n");
    BOOST_CHECK(partial.receive(true).find("100 Continue") != std::string::npos);
    BOOST_REQUIRE_EQUAL(::kill(process.pid, SIGTERM), 0);
    BOOST_REQUIRE(process.wait([&] { return process.text.find("ANOF_STOPPING") != std::string::npos; }));
    fixture.lockAvailable(false);
    process.exited(0);
    (void)partial.receive();
    fixture.lockAvailable(true);
    BOOST_CHECK(process.text.find("ANOF_STOPPED") != std::string::npos);
}

// 绑定失败后进程能正常退出、解锁并重新启动。
BOOST_AUTO_TEST_CASE(bind_failure_exits_cleanly_releases_lock_and_allows_restart) {
    Fixture fixture;
    const int listener = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    BOOST_REQUIRE(listener >= 0);
    struct Close {
        int fd;
        ~Close() { ::close(fd); }
    } close{ listener };
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    BOOST_REQUIRE_EQUAL(::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof address), 0);
    BOOST_REQUIRE_EQUAL(::listen(listener, 1), 0);
    socklen_t length = sizeof address;
    BOOST_REQUIRE_EQUAL(::getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length), 0);
    fixture.configure("port", std::to_string(ntohs(address.sin_port)));
    Process process(fixture.arguments());
    process.exited(4);
    BOOST_CHECK(process.text.find("\"code\":\"CONFLICT\"") != std::string::npos && process.text.find("\"stage\":\"startup\"") != std::string::npos);
    BOOST_CHECK(process.text.find("ANOF_READY") == std::string::npos);
    BOOST_CHECK(process.text.find("ANOF_STOPPED") != std::string::npos);
    fixture.lockAvailable(true);
    BOOST_REQUIRE_EQUAL(::close(close.fd), 0);
    close.fd = -1;
    Process restarted(fixture.arguments());
    BOOST_CHECK_EQUAL(restarted.ready(), ntohs(address.sin_port));
    restarted.stop(SIGTERM);
    fixture.lockAvailable(true);
}

// 端口冲突不能干扰占用该端口的另一个实例。
BOOST_AUTO_TEST_CASE(port_conflict_does_not_disturb_another_live_instance) {
    Fixture firstRoot, secondRoot;
    Process first(firstRoot.arguments());
    const auto port = first.ready();
    secondRoot.configure("port", std::to_string(port));
    Process second(secondRoot.arguments());
    second.exited(4);
    BOOST_CHECK(second.text.find("\"stage\":\"startup\"") != std::string::npos && second.text.find("\"code\":\"CONFLICT\"") != std::string::npos);
    BOOST_CHECK(second.text.find("ANOF_READY") == std::string::npos);
    BOOST_CHECK(second.text.find("ANOF_STOPPED") != std::string::npos);
    secondRoot.lockAvailable(true);
    firstRoot.lockAvailable(false);
    Client client(port, first);
    client.send("GET /health/ready HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
    BOOST_CHECK(client.receive().find("HTTP/1.1 200 OK\r\n") == 0);
    first.stop(SIGTERM);
    firstRoot.lockAvailable(true);
}
}  // namespace
