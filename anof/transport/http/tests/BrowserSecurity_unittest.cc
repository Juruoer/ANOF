// 通过可信代理回环入口检查凭据、同源保护、管理员资源和异步秘密交付。

#include <tests/support/BatchDispatcherFixture.h>
#include <tests/support/EventLoopWait.h>
#include <tests/support/InviteHistoryFixture.h>
#define BOOST_TEST_MODULE BrowserSecurity
#include <anof/transport/http/BrowserSecurity.h>
#include <anof/transport/http/IdentityResponse.h>
#include <anof/transport/http/RequestCredentials.h>
#include <muduox/net/EventLoop.h>

#include <boost/test/unit_test.hpp>
#include <nlohmann/json.hpp>
#include <tuple>

#include "HttpTestSupport.h"
#include "IdentityDispatcherFixture.h"
#include "UploadTestSupport.h"

using namespace anof;
using namespace anof::http;
using namespace anof::http::testing;
using namespace muduox::net;
namespace {
using Json = nlohmann::json;
using Fake = IdentityDispatcherFixture;
using RegisterJob = Fake::TypedJob<RegisterCommand, UserProfile, RequestId>;
using LoginJob = Fake::TypedJob<LoginCommand, LoginResult, RequestId>;
using LogoutJob = Fake::TypedJob<LogoutCommand, void>;
using CreateJob = Fake::TypedJob<CreateInviteCommand, CreatedInvite>;
using ListJob = Fake::TypedJob<BrowseInvitesCommand, InviteListingPage>;
using RevokeJob = Fake::TypedJob<RevokeInviteCommand, void>;
const auto uid = UserId::parse("40000000-0000-4000-8000-000000000001").value();
const auto iid = InviteId::parse("50000000-0000-4000-8000-000000000001").value();
const std::string token(43, 'A');
const std::string inviteToken = "anof_invite_" + token;
const std::string auth = "Authorization: Bearer test-token\r\n";
const std::string registration = Json{
    { "login", "Alice" }, { "display_name", "家庭" }, { "password", "..password.." }, { "invite_token", inviteToken }
}.dump();
const std::string login = R"({"login":"Alice","password":"..password..","credential_mode":"bearer"})";
const std::string registerPath = "/api/v1/auth/register";
const std::string loginPath = "/api/v1/auth/sessions";
const std::string logoutPath = "/api/v1/auth/session";
const std::string invitesPath = "/api/v1/admin/invites";
const std::string revokePath = invitesPath + "/" + iid.toString();
UserProfile user() {
    return { uid, LoginName::parse("alice").value(), DisplayName::parse("家庭").value(), UserRole::Member,
             true, AuthEpoch::from(1).value(), Revision::from(1).value(), UtcTime{},
             UtcTime{} };
}

LoginResult loggedIn() { return { SecretToken::session(token).value(), UtcTime{} + std::chrono::hours(168), user() }; }

std::string request(const std::string& method, const std::string& path, const std::string& headers = auth,
                    const std::optional<std::string>& data = std::nullopt) {
    return method + " " + path +
           " HTTP/1.1\r\nHost: drive.example\r\nX-Forwarded-For: 203.0.113.7\r\nX-Forwarded-Proto: https\r\nX-Request-ID: untrusted\r\nConnection: close\r\n" +
           headers +
           (data ? "Content-Type: application/json\r\nContent-Length: " + std::to_string(data->size()) + "\r\n" : "") +
           "\r\n" + data.value_or("");
}
void status(const std::string& wire, const char* value) {
    BOOST_CHECK_MESSAGE(wire.find(std::string("HTTP/1.1 ") + value + "\r\n") == 0,
                        "Expected " << value << ", received " << wire.substr(0, wire.find("\r\n")));
}
Json body(const std::string& wire) { return Json::parse(wire.substr(wire.find("\r\n\r\n") + 4)); }
InstanceConfiguration formalConfiguration() {
    InstanceConfiguration c;
    c.developmentHttp = false;
    c.webEnabled = true;
    c.publicOrigin = "https://drive.example";
    c.trustedProxies = { "127.0.0.1" };
    return c;
}
/// 仅识别测试令牌，记录摘要调用次数以定位拒绝阶段。
class BrowserCodec final : public SessionTokenCodec {
public:
    mutable int calls = 0;
    Result<SessionDigest> digestBearer(std::string_view input) const override {
        ++calls;
        if (input != token && input != "test-token") return ErrorCode::Unauthenticated;
        return SessionDigest(SessionDigest::Bytes{});
    }
};
const std::string cookie = "Cookie: __Host-anof_session=" + token + "\r\n";
const std::string userCondition = "If-Match: \"user-" + uid.toString() + "-1\"\r\n";
const std::string same = "Origin: https://drive.example\r\nX-ANOF-Request: 1\r\n";
const std::string cookieLogin = R"({"login":"Alice","password":"..password..","credential_mode":"cookie"})";
void cleared(const std::string& wire, bool expected = true) {
    BOOST_CHECK_EQUAL(wire.find("set-cookie:") != std::string::npos, expected);
    if (expected) BOOST_CHECK(wire.find(std::string("set-cookie: ") + std::string(kClearSessionCookie) + "\r\n") != std::string::npos);
}
/// 在正式代理策略下组织回环服务和可控端口，分别观察接纳与终止。
class Fixture {
public:
    EventLoop loop;
    BrowserCodec codec;
    Identity identity;
    Fake dispatcher{ loop };
    bool ready = true;
    std::vector<HttpTraceRecord> committed, finished;
    UploadFake uploadDispatcher{ loop };
    UnexpectedDriveDispatcher driveDispatcher;
    anof::testing::BatchDispatcherFixture batches;
    anof::testing::InviteHistoryDispatcherFixture invitesDispatcher;
    PolicyFixture policy;
    CursorFixture cursors;
    UnexpectedBrowseDispatcher unexpectedBrowse;
    HttpApi api;
    HttpServer server{ &loop, InetAddress(0, true), "http-identity-test" };
    bool stopped = false;
    explicit Fixture(HttpApiOptions options = {})
        : api(
              codec, identity, [this] { return ready; },
              [](auto, const auto&, const auto&) -> HttpStreamCallbacks {
                  BOOST_ERROR("Identity routed to mkdir");
                  return {};
              },
              dispatcher, invitesDispatcher, dispatcher, uploadDispatcher, driveDispatcher, dispatcher, batches,
              batches, policy, policy.capacity, policy.resources, policy.shares, policy.actions, policy.deletion, policy.overview,
              cursors, formalConfiguration(), policy.sessions, policy.activity, { true, true, true, false, true, true, true, true, true, true },
              { [this](auto record) { committed.push_back(std::move(record)); },
                [this](auto record) { finished.push_back(std::move(record)); } },
              options) {
        auto accept = [this](auto ctx, auto cmd, auto completion) {
            return dispatcher.accept(ctx, std::move(cmd), std::move(completion));
        };
        policy.resources.getQuotaDefaults = accept;
        policy.resources.setQuotaDefaults = accept;
        policy.getUploadConcurrency = accept;
        policy.setUploadConcurrency = accept;
        policy.getRateDefaults = accept;
        policy.setRateDefaults = accept;
        policy.getUserRates = accept;
        policy.setUserRates = accept;
        policy.activity.security = accept;
        policy.activity.audit = accept;
        policy.activity.stats = accept;
        policy.sessions.list = accept;
        policy.sessions.revoke = accept;
        policy.sessions.others = accept;
        batches.list = accept;
        batches.deleteUsers = accept;
        batches.disableUsers = accept;
        batches.revokeInvites = accept;
        invitesDispatcher.reveal = accept;
        policy.deletion.invite = accept;
        policy.deletion.invites = accept;
        policy.deletion.upload = accept;
        policy.shares.create = accept;
        policy.shares.list = accept;
        policy.shares.get = accept;
        policy.shares.reveal = accept;
        policy.shares.revoke = accept;
        policy.shares.erase = accept;
        policy.shares.batch = accept;
        policy.actions.exchange = accept;
        policy.actions.save = accept;
        policy.shares.visit = accept;
        policy.shares.children = accept;
        policy.shares.download = accept;
        batches.move = accept;
        batches.trash = accept;
        batches.restore = accept;
        batches.purge = accept;
        api.configure(server);
        server.start();
    }
    void until(const std::function<bool()>& done,
               const char* file = __builtin_FILE(), int line = __builtin_LINE()) {
        BOOST_REQUIRE(anof::test::waitFor(loop, done, 3, file, line));
    }
    ~Fixture() {
        server.stop(0, [this] { stopped = true; });
        dispatcher.releaseAll();
        for (auto& job : uploadDispatcher.jobs) uploadDispatcher.release(job);
        until([&] {
            return stopped && dispatcher.deliveries == dispatcher.jobs.size() &&
                   uploadDispatcher.deliveries == uploadDispatcher.jobs.size();
        });
    }
    template <typename Job>
    std::shared_ptr<Job> job(std::size_t index = 0) {
        auto value = std::dynamic_pointer_cast<Job>(dispatcher.jobs.at(index));
        BOOST_REQUIRE(value);
        return value;
    }
    std::string exchange(const std::string& input) {
        Client client(server.listenAddress());
        client.send(input);
        until([&] { client.read(); return client.eof; });
        return client.bytes;
    }
    /// 等待指定类型的任务并安排一次完成，允许注入失败而无需真实事务。
    template <typename Job, typename Value>
    std::string success(const std::string& input, Value value) {
        const auto index = dispatcher.jobs.size();
        Client client(server.listenAddress());
        client.send(input);
        until([&] { return dispatcher.jobs.size() == index + 1; });
        auto task = job<Job>(index);
        if constexpr (std::is_same_v<Job, LoginJob> || std::is_same_v<Job, RegisterJob> ||
                      std::is_same_v<Job, Fake::TypedJob<ChangePasswordCommand, void>>)
            BOOST_CHECK(task->command->source == AuthenticationSource::ipv4({ 203, 0, 113, 7 }));
        task->result.emplace(std::move(value));
        dispatcher.release(task);
        until([&] { client.read(); return client.eof; });
        return client.bytes;
    }
};
}  // namespace

// 验证 Cookie 长度、数量和重复键约束，排除混合凭据。
BOOST_AUTO_TEST_CASE(cookieParsingBoundsAmbiguityAndModes) {
    BrowserCodec codec;
    HttpHeaders h;
    h.append("Cookie", "theme=dark; preference=yes");
    h.append("Authorization", "Bearer test-token");
    auto credentials = readRequestCredentials(h, codec);
    BOOST_REQUIRE(std::holds_alternative<RequestCredentials>(credentials));
    BOOST_CHECK(std::get<RequestCredentials>(credentials).mode == CredentialMode::Bearer);
    h.clear();
    h.append("Cookie", "other=x; __Host-anof_session=" + token);
    credentials = readRequestCredentials(h, codec);
    BOOST_REQUIRE(std::holds_alternative<RequestCredentials>(credentials));
    BOOST_CHECK(std::get<RequestCredentials>(credentials).mode == CredentialMode::Cookie);
    for (const auto& value : { std::string{}, "\"" + token + "\"", "%41" + token.substr(1), std::string(43, 'B') }) {
        h.clear();
        h.append("Cookie", "__Host-anof_session=" + value);
        BOOST_CHECK(std::get<ProtocolError>(readRequestCredentials(h, codec)) == ProtocolError::Unauthenticated);
        h.append("Authorization", "invalid");
        BOOST_CHECK(std::get<ProtocolError>(readRequestCredentials(h, codec)) == ProtocolError::InvalidArgument);
    }
    for (const auto& value :
         { std::string("a=x; a=y"), "a=x; __Host-anof_session=" + token + "; a=z", std::string("bad name=x"),
           std::string("a=x\x01"), std::string("a=x;"), "a=" + std::string(8191, 'x') }) {
        h.clear();
        h.append("Cookie", value);
        BOOST_CHECK(std::holds_alternative<ProtocolError>(readCookieSession(h)));
    }
    std::string pairs;
    for (int i = 0; i < 64; ++i) pairs += (i ? "; " : "") + std::string("c") + std::to_string(i) + "=v";
    h.clear();
    h.append("Cookie", pairs);
    BOOST_CHECK(std::holds_alternative<std::optional<std::string_view>>(readCookieSession(h)));
    h.clear();
    h.append("Cookie", pairs + "; overflow=v");
    BOOST_CHECK(std::holds_alternative<ProtocolError>(readCookieSession(h)));
    h.clear();
    h.append("Cookie", "a=" + std::string(8190, 'x'));
    BOOST_CHECK(std::holds_alternative<std::optional<std::string_view>>(readCookieSession(h)));
    h.append("Cookie", "b=x");
    BOOST_CHECK(std::holds_alternative<ProtocolError>(readCookieSession(h)));
}
// 非法代理策略应在启动时失败，原配置变化不能改变已构造的策略。
BOOST_AUTO_TEST_CASE(policyValidationAndOwnedConfiguration) {
    auto c = formalConfiguration();
    BrowserSecurity security(c);
    c.publicOrigin = "https://changed.example";
    c.trustedProxies.clear();
    HttpRequest r;
    const std::string method = "GET", path = "/api/v1/users/me";
    r.setMethod(method.data(), method.data() + method.size());
    r.setTarget(path.data(), path.data() + path.size());
    r.headers().append("Host", "drive.example");
    r.headers().append("X-Forwarded-For", "203.0.113.7");
    r.headers().append("X-Forwarded-Proto", "https");
    HttpRequestMetadata metadata;
    metadata.connection.peer = HttpEndpoint{ HttpEndpoint::Family::IPv4, "127.0.0.1", 100 };
    auto inspected = security.inspect(r, metadata);
    BOOST_REQUIRE(std::holds_alternative<BrowserRequest>(inspected));
    BOOST_CHECK(std::get<BrowserRequest>(inspected).source == AuthenticationSource::ipv4({ 203, 0, 113, 7 }));
    for (const auto& origin : { "http://drive.example", "https://Drive.example", "https://drive.example/",
                                "https://drive.example:443", "https://u@drive.example" }) {
        c = formalConfiguration();
        c.publicOrigin = origin;
        BOOST_CHECK_THROW(BrowserSecurity{ c }, std::invalid_argument);
    }
    c = formalConfiguration();
    c.trustedProxies = { "10.0.0.1" };
    BOOST_CHECK_THROW(BrowserSecurity{ c }, std::invalid_argument);
    c = formalConfiguration();
    c.trustedProxies = { "::1", "::1" };
    BOOST_CHECK_THROW(BrowserSecurity{ c }, std::invalid_argument);
    c = formalConfiguration();
    c.listenAddress = "0.0.0.0";
    BOOST_CHECK_THROW(BrowserSecurity{ c }, std::invalid_argument);
    c = formalConfiguration();
    c.developmentHttp = true;
    BOOST_CHECK_THROW(BrowserSecurity{ c }, std::invalid_argument);
    BOOST_CHECK_NO_THROW(BrowserSecurity{ developmentConfiguration() });
    metadata.connection.peer->ip = "127.0.0.2";
    BOOST_CHECK(std::get<ProtocolError>(security.inspect(r, metadata)) == ProtocolError::InvalidArgument);
    r.headers().clear();
    r.headers().append("Host", "drive.example");
    BOOST_CHECK(std::get<ProtocolError>(security.inspect(r, metadata)) == ProtocolError::RequestOriginRejected);
}
// 不可信代理字段、Host、Origin 或确认头必须在摘要计算前拒绝。
BOOST_AUTO_TEST_CASE(proxyHostOriginAndCsrfRejectBeforeIdentity) {
    Fixture f;
    for (const auto& headers :
         { "Forwarded: for=203.0.113.2\r\n", "X-Real-IP: 203.0.113.2\r\n", "X-Forwarded-Port: 443\r\n",
           "X-Forwarded-For: 203.0.113.2\r\n", "Origin: https://drive.example\r\nOrigin: https://drive.example\r\n",
           "Origin: https://drive.example,https://drive.example\r\n", "X-ANOF-Request: 1\r\nX-ANOF-Request: 1\r\n" })
        status(f.exchange(request("GET", "/api/v1/users/me", auth + headers)), "400 Bad Request");
    for (const auto& origin : { "null", "http://drive.example", "https://evil.example", "https://drive.example/" }) {
        auto wire = f.exchange(request("DELETE", logoutPath, cookie + "Origin: " + origin + "\r\nX-ANOF-Request: 1\r\n"));
        status(wire, "403 Forbidden");
        cleared(wire, false);
    }
    for (const auto& headers :
         { cookie, cookie + "Origin: https://drive.example\r\n", auth + "Origin: https://drive.example\r\n",
           cookie + "Origin: https://drive.example\r\nX-ANOF-Request: 0\r\n" }) {
        auto wire = f.exchange(request("DELETE", logoutPath, headers));
        status(wire, "403 Forbidden");
        cleared(wire, false);
        BOOST_CHECK_EQUAL(body(wire)["error"]["code"].get<std::string>(), headers == cookie ? "REQUEST_ORIGIN_REJECTED" : "CSRF_REQUIRED");
    }
    auto wire = request("GET", "/api/v1/users/me", cookie);
    wire.replace(wire.find("Host: drive.example"), 19, "Host: evil.example");
    status(f.exchange(wire), "403 Forbidden");
    for (const auto& forwarded : { "203.0.113.7, 203.0.113.8", "203.0.113.7:42", "2001:0DB8::1", "unknown" }) {
        wire = request("GET", "/api/v1/users/me", cookie);
        wire.replace(wire.find("203.0.113.7"), 11, forwarded);
        status(f.exchange(wire), "400 Bad Request");
    }
    BOOST_CHECK(f.dispatcher.jobs.empty());
    BOOST_CHECK_EQUAL(f.codec.calls, 0);
}
// 注册与登录不能借旧 Cookie 继承身份，模式仍须通过同源复核。
BOOST_AUTO_TEST_CASE(cookieLoginAndRegistrationIgnoreOldIdentity) {
    Fixture f;
    const auto old = same + "Cookie: __Host-anof_session=" + token + "; theme=dark\r\n";
    auto malformed = f.exchange(request("POST", loginPath, same + "Cookie: __Host-anof_session=expired\r\n", cookieLogin));
    status(malformed, "401 Unauthorized");
    cleared(malformed, false);
    auto wire = f.success<LoginJob>(request("POST", loginPath, old, cookieLogin), loggedIn());
    status(wire, "201 Created");
    BOOST_CHECK(wire.find("set-cookie: __Host-anof_session=" + token +
                          "; Path=/; Secure; HttpOnly; SameSite=Strict; Max-Age=0\r\n") != std::string::npos);
    BOOST_CHECK(wire.find("Domain=") == std::string::npos);
    auto json = body(wire);
    BOOST_CHECK_EQUAL(json.size(), 3);
    BOOST_CHECK_EQUAL(json["credential_mode"], "cookie");
    BOOST_CHECK(json.dump().find(token) == std::string::npos);
    BOOST_CHECK(!json.contains("token_type"));
    BOOST_CHECK_EQUAL(f.codec.calls, 0);
    auto data = Json::parse(registration);
    data["credential_mode"] = "cookie";
    wire = f.success<RegisterJob>(request("POST", registerPath, old, data.dump()), user());
    status(wire, "201 Created");
    cleared(wire, false);
    BOOST_CHECK_EQUAL(body(wire).size(), 8);
    status(f.exchange(request("POST", loginPath, old, login)), "400 Bad Request");
    status(f.exchange(request("POST", registerPath, old, registration)), "400 Bad Request");
    status(f.exchange(request("POST", loginPath, same + auth, cookieLogin)), "400 Bad Request");
    status(f.exchange(request("POST", loginPath, "", cookieLogin)), "403 Forbidden");
    status(f.exchange(request("POST", loginPath, "Origin: https://drive.example\r\n", cookieLogin)), "403 Forbidden");
    wire = f.success<LoginJob>(request("POST", loginPath, "Cookie: theme=dark\r\n", login), loggedIn());
    status(wire, "201 Created");
    cleared(wire, false);
    BOOST_CHECK_EQUAL(body(wire)["access_token"], token);
}
// 本人查询保留凭据模式，实例标识仅出现在约定的档案表示中。
BOOST_AUTO_TEST_CASE(meCarriesModeAndInstanceOnlyInMe) {
    Fixture f;
    using MeJob = Fake::TypedJob<GetMeCommand, CurrentUserView>;
    for (const auto& headers : { cookie, auth + "Cookie: theme=dark\r\n", cookie + "Origin: https://DRIVE.example:443\r\n" }) {
        const auto index = f.dispatcher.jobs.size();
        Client client(f.server.listenAddress());
        client.send(request("GET", "/api/v1/users/me", headers));
        f.until([&] { return f.dispatcher.jobs.size() == index + 1; });
        auto job = f.job<MeJob>(index);
        BOOST_CHECK(job->context.credential.mode ==
                    (headers == auth + "Cookie: theme=dark\r\n" ? CredentialMode::Bearer : CredentialMode::Cookie));
        job->result.emplace(CurrentUserView{ user(), instanceId });
        f.dispatcher.release(job);
        f.until([&] { client.read(); return client.eof; });
        status(client.bytes, "200 OK");
        cleared(client.bytes, false);
        BOOST_CHECK_EQUAL(body(client.bytes)["instance_id"], instanceId.toString());
        BOOST_CHECK_EQUAL(body(client.bytes).size(), 9);
        BOOST_CHECK(client.bytes.find("etag: \"user-" + uid.toString() + "-1\"\r\n") != std::string::npos);
    }
    auto wire = f.success<MeJob>(request("GET", "/api/v1/users/me", cookie), ErrorCode::Unauthenticated);
    status(wire, "401 Unauthorized");
}
// 登录失败保留旧 Cookie，受保护的退出与改密按规则清除。
BOOST_AUTO_TEST_CASE(failedLoginPreservesCookieWhileLogoutAndPasswordChangeClearIt) {
    Fixture f;
    using PasswordJob = Fake::TypedJob<ChangePasswordCommand, void>;
    for (auto error : { ErrorCode::Unauthenticated, ErrorCode::CommitOutcomeUnknown, ErrorCode::Forbidden, ErrorCode::SessionLimitReached }) {
        auto wire = f.success<LoginJob>(request("POST", loginPath, cookie + same, cookieLogin), error);
        cleared(wire, false);
        BOOST_CHECK(wire.find(token) == std::string::npos);
        wire = f.success<LogoutJob>(request("DELETE", logoutPath, cookie + same), error);
        cleared(wire);
        wire = f.success<PasswordJob>(request("POST", "/api/v1/users/me/password", cookie + same + userCondition,
                                              R"({"current_password":"old-password","new_password":"new-password"})"),
                                      error);
        cleared(wire);
        wire = f.success<LogoutJob>(request("DELETE", logoutPath, auth), error);
        cleared(wire, false);
    }
    auto wire = f.exchange(request("DELETE", logoutPath, same));
    status(wire, "401 Unauthorized");
    cleared(wire);
    wire = f.exchange(request("DELETE", logoutPath, "Cookie: __Host-anof_session=invalid\r\n" + same));
    status(wire, "401 Unauthorized");
    cleared(wire, false);
    wire = f.success<LogoutJob>(request("DELETE", logoutPath, cookie + same), Result<void>{});
    status(wire, "204 No Content");
    cleared(wire);
    f.dispatcher.rejection = SubmitError::QueueFull;
    wire = f.exchange(request("POST", loginPath, cookie + same, cookieLogin));
    status(wire, "503 Service Unavailable");
    cleared(wire, false);
    wire = f.exchange(request("DELETE", logoutPath, cookie + same));
    status(wire, "503 Service Unavailable");
    cleared(wire);
    f.ready = false;
    wire = f.exchange(request("DELETE", logoutPath, cookie + same));
    status(wire, "503 Service Unavailable");
    cleared(wire);
    wire = f.exchange(request("POST", loginPath, same, cookieLogin));
    status(wire, "503 Service Unavailable");
    cleared(wire, false);
}
// 正文超时、框架提前拒绝及迟到完成时分别核对清除策略。
BOOST_AUTO_TEST_CASE(cookieTimeoutFrameworkEarlyResponseAndLateCompletion) {
    Fixture f({ 1, 0.03, 0.03 });
    Client client(f.server.listenAddress());
    client.send(request("POST", loginPath, same, cookieLogin));
    f.until([&] { return f.dispatcher.jobs.size() == 1; });
    auto job = f.job<LoginJob>();
    BOOST_REQUIRE(f.dispatcher.startPassword(job));
    BOOST_REQUIRE(f.dispatcher.startFinal(job));
    auto wire = f.exchange(request("DELETE", logoutPath, cookie + same));
    status(wire, "503 Service Unavailable");
    cleared(wire);
    f.until([&] { client.read(); return client.eof; });
    cleared(client.bytes, false);
    const auto before = client.bytes;
    job->result.emplace(loggedIn());
    f.dispatcher.release(job);
    f.until([&] { return f.dispatcher.deliveries == 1; });
    client.read();
    BOOST_CHECK_EQUAL(client.bytes, before);
    BOOST_CHECK(client.bytes.find(token) == std::string::npos);
    wire = f.exchange(request("DELETE", logoutPath, cookie + same + "Content-Length: 1\r\n"));
    status(wire, "413 Content Too Large");
    cleared(wire);
    wire = f.exchange(
        request("POST", "/api/v1/users/me/password",
                cookie + same + userCondition + "Content-Type: application/json\r\nContent-Length: 100\r\n") +
        "{");
    status(wire, "408 Request Timeout");
    cleared(wire);
    // 正文尚未解析，不能断言登录模式；不得误清 Bearer 登录的 Cookie。
    wire = f.exchange(request("POST", loginPath, same + "Content-Type: application/json\r\nContent-Length: 100\r\n") + "{");
    status(wire, "408 Request Timeout");
    cleared(wire, false);
}
// 文件传输与控制路由使用相同的来源策略及凭据模式。
BOOST_AUTO_TEST_CASE(uploadAndDownloadUseSameSecurityAndCredentialMode) {
    Fixture f;
    const std::string content = "/api/v1/nodes/" + uploadParent.toString() + "/content";
    for (const auto& method : { "GET", "HEAD" }) {
        const auto index = f.uploadDispatcher.jobs.size();
        Client client(f.server.listenAddress());
        client.send(request(method, content, cookie));
        f.until([&] { return f.uploadDispatcher.jobs.size() == index + 1; });
        auto job = std::dynamic_pointer_cast<UploadTypedJob<OpenDownloadCommand, OpenedDownload>>(f.uploadDispatcher.jobs[index]);
        BOOST_REQUIRE(job);
        BOOST_CHECK(job->context.credential.mode == CredentialMode::Cookie);
        job->result.emplace(ErrorCode::IntegrityError);
        f.uploadDispatcher.release(job);
        f.until([&] { client.read(); return client.eof; });
        status(client.bytes, "500 Internal Server Error");
        if (std::string(method) == "GET") BOOST_CHECK_EQUAL(body(client.bytes)["error"]["code"], "INTEGRITY_ERROR");
    }
    const auto headers = cookie + "Content-Type: application/offset+octet-stream\r\nUpload-Offset: 0\r\nContent-Length: 3\r\n";
    status(f.exchange(request("PATCH", uploadPath, headers) + "abc"), "403 Forbidden");
    Client client(f.server.listenAddress());
    client.send(request("PATCH", uploadPath, headers + same) + "abc");
    f.until([&] { return f.uploadDispatcher.jobs.size() == 3; });
    auto job = std::dynamic_pointer_cast<UploadTypedJob<PreparePatchCommand, PatchPreparation>>(f.uploadDispatcher.jobs.back());
    BOOST_REQUIRE(job);
    BOOST_CHECK(job->context.credential.mode == CredentialMode::Cookie);
    job->result.emplace(ErrorCode::Unauthenticated);
    f.uploadDispatcher.release(job);
    f.until([&] { client.read(); return client.eof; });
    status(client.bytes, "401 Unauthorized");
}
// 关闭 Cookie 时拒绝浏览器会话，代理 IPv6 地址须规范。
BOOST_AUTO_TEST_CASE(disabledCookiesAndCanonicalIpv6Sources) {
    HttpRequest r;
    std::string method = "GET", path = "/api/v1/users/me";
    r.setMethod(method.data(), method.data() + method.size());
    r.setTarget(path.data(), path.data() + path.size());
    r.headers().append("Host", "drive.example");
    r.headers().append("X-Forwarded-For", "2001:db8::1");
    r.headers().append("X-Forwarded-Proto", "https");
    HttpRequestMetadata m;
    m.connection.peer = HttpEndpoint{ HttpEndpoint::Family::IPv6, "::1", 100 };
    auto c = formalConfiguration();
    c.trustedProxies = { "::1" };
    auto inspected = BrowserSecurity(c).inspect(r, m);
    BOOST_REQUIRE(std::holds_alternative<BrowserRequest>(inspected));
    std::array<std::uint8_t, 16> bytes{};
    bytes[0] = 0x20;
    bytes[1] = 1;
    bytes[2] = 0x0d;
    bytes[3] = 0xb8;
    bytes[15] = 1;
    BOOST_CHECK(std::get<BrowserRequest>(inspected).source == AuthenticationSource::ipv6(bytes));
    r.headers().append("Cookie", "__Host-anof_session=" + token);
    c.webEnabled = false;
    BOOST_CHECK(std::get<ProtocolError>(BrowserSecurity(c).inspect(r, m)) == ProtocolError::CookieModeDisabled);
    r.headers().clear();
    r.headers().append("Cookie", "__Host-anof_session=" + token);
    BOOST_CHECK(std::get<ProtocolError>(BrowserSecurity(developmentConfiguration()).inspect(r, m)) == ProtocolError::CookieModeDisabled);
    r.headers().clear();
    r.headers().append("Cookie", "unrelated=x");
    BOOST_CHECK(std::holds_alternative<BrowserRequest>(BrowserSecurity(developmentConfiguration()).inspect(r, m)));
    const auto src = AuthenticationSource::ipv4({ 127, 0, 0, 1 });
    for (const auto& mode : { "cookie", "bearer" }) {
        auto data = Json::parse(registration);
        data["credential_mode"] = mode;
        auto parsed = parseRegisterJson(data.dump(), src);
        BOOST_REQUIRE(std::holds_alternative<RegistrationRequest>(parsed));
        BOOST_CHECK(std::get<RegistrationRequest>(parsed).mode ==
                    (std::string(mode) == "cookie" ? CredentialMode::Cookie : CredentialMode::Bearer));
    }
    for (const auto& mode : { Json("Cookie"), Json(""), Json(nullptr), Json(1) }) {
        auto data = Json::parse(registration);
        data["credential_mode"] = mode;
        BOOST_CHECK(std::holds_alternative<ProtocolError>(parseRegisterJson(data.dump(), src)));
    }
}

// 逐项确认来源拒绝不触发业务工作，两次观测只携带静态模板。
BOOST_AUTO_TEST_CASE(allOperationsShareOriginProtectionBeforeDispatch) {
    Fixture f;
    struct Route {
        const char* method;
        const char* path;
        const char* pattern;
    };
    const Route routes[] = {
        { "GET", "/api/v1/users/me/security-events", "/api/v1/users/me/security-events" },
        { "GET", "/api/v1/admin/users/40000000-0000-4000-8000-000000000001/security-events", "/api/v1/admin/users/:user_id/security-events" },
        { "GET", "/api/v1/admin/audit-events", "/api/v1/admin/audit-events" },
        { "GET", "/api/v1/admin/storage/statistics", "/api/v1/admin/storage/statistics" },
        { "GET", "/api/v1/server/info", "/api/v1/server/info" },
        { "GET", "/api/v1/auth/sessions", "/api/v1/auth/sessions" },
        { "DELETE", "/api/v1/auth/sessions/40000000-0000-4000-8000-000000000001", "/api/v1/auth/sessions/:session_id" },
        { "POST", "/api/v1/auth/sessions/revoke-others", "/api/v1/auth/sessions/revoke-others" },
        { "HEAD", "/api/v1/shared/40000000-0000-4000-8000-000000000001/nodes/40000000-0000-4000-8000-000000000002/preview", "/api/v1/shared/:share_id/nodes/:node_id/preview" },
        { "GET", "/api/v1/shared/40000000-0000-4000-8000-000000000001/nodes/40000000-0000-4000-8000-000000000002/preview", "/api/v1/shared/:share_id/nodes/:node_id/preview" },
        { "HEAD", "/api/v1/nodes/40000000-0000-4000-8000-000000000002/preview", "/api/v1/nodes/:node_id/preview" },
        { "GET", "/api/v1/nodes/40000000-0000-4000-8000-000000000002/preview", "/api/v1/nodes/:node_id/preview" },
        { "POST", "/api/v1/shared/40000000-0000-4000-8000-000000000001/save", "/api/v1/shared/:share_id/save" },
        { "DELETE", "/api/v1/admin/invites/40000000-0000-4000-8000-000000000001/history",
          "/api/v1/admin/invites/:invite_id/history" },
        { "DELETE", "/api/v1/auth/session", "/api/v1/auth/session" },
        { "DELETE", "/api/v1/nodes/40000000-0000-4000-8000-000000000001", "/api/v1/nodes/:node_id" },
        { "DELETE", "/api/v1/shares/40000000-0000-4000-8000-000000000001/history", "/api/v1/shares/:share_id/history" },
        { "DELETE", "/api/v1/trash/40000000-0000-4000-8000-000000000001", "/api/v1/trash/:node_id" },
        { "DELETE", "/api/v1/uploads/40000000-0000-4000-8000-000000000001", "/api/v1/uploads/:upload_id" },
        { "DELETE", "/api/v1/uploads/40000000-0000-4000-8000-000000000001/history",
          "/api/v1/uploads/:upload_id/history" },
        { "GET", "/api/v1/admin/invites", "/api/v1/admin/invites" },
        { "GET", "/api/v1/admin/overview", "/api/v1/admin/overview" },
        { "GET", "/api/v1/admin/quota-defaults", "/api/v1/admin/quota-defaults" },
        { "GET", "/api/v1/admin/runtime", "/api/v1/admin/runtime" },
        { "GET",
          "/api/v1/admin/spaces/40000000-0000-4000-8000-000000000001/contributions/40000000-0000-4000-8000-000000000001/quota",
          "/api/v1/admin/spaces/:space_id/contributions/:user_id/quota" },
        { "GET", "/api/v1/admin/spaces/40000000-0000-4000-8000-000000000001/quota",
          "/api/v1/admin/spaces/:space_id/quota" },
        { "GET", "/api/v1/admin/storage", "/api/v1/admin/storage" },
        { "GET", "/api/v1/admin/transfer-rate-defaults", "/api/v1/admin/transfer-rate-defaults" },
        { "GET", "/api/v1/admin/user-deletions", "/api/v1/admin/user-deletions" },
        { "GET", "/api/v1/admin/users", "/api/v1/admin/users" },
        { "GET", "/api/v1/admin/users/40000000-0000-4000-8000-000000000001", "/api/v1/admin/users/:user_id" },
        { "GET", "/api/v1/admin/users/40000000-0000-4000-8000-000000000001/deletion",
          "/api/v1/admin/users/:user_id/deletion" },
        { "GET", "/api/v1/admin/users/40000000-0000-4000-8000-000000000001/download-concurrency",
          "/api/v1/admin/users/:user_id/download-concurrency" },
        { "GET", "/api/v1/admin/users/40000000-0000-4000-8000-000000000001/transfer-rates",
          "/api/v1/admin/users/:user_id/transfer-rates" },
        { "GET", "/api/v1/admin/users/40000000-0000-4000-8000-000000000001/upload-concurrency",
          "/api/v1/admin/users/:user_id/upload-concurrency" },
        { "GET", "/api/v1/nodes/40000000-0000-4000-8000-000000000001", "/api/v1/nodes/:node_id" },
        { "GET", "/api/v1/nodes/40000000-0000-4000-8000-000000000001/children", "/api/v1/nodes/:node_id/children" },
        { "GET", "/api/v1/nodes/40000000-0000-4000-8000-000000000001/content", "/api/v1/nodes/:node_id/content" },
        { "GET", "/api/v1/search", "/api/v1/search" },
        { "GET", "/api/v1/shared/40000000-0000-4000-8000-000000000001", "/api/v1/shared/:share_id" },
        { "GET",
          "/api/v1/shared/40000000-0000-4000-8000-000000000001/nodes/40000000-0000-4000-8000-000000000001/children",
          "/api/v1/shared/:share_id/nodes/:node_id/children" },
        { "GET",
          "/api/v1/shared/40000000-0000-4000-8000-000000000001/nodes/40000000-0000-4000-8000-000000000001/content",
          "/api/v1/shared/:share_id/nodes/:node_id/content" },
        { "GET", "/api/v1/shares", "/api/v1/shares" },
        { "GET", "/api/v1/shares/40000000-0000-4000-8000-000000000001", "/api/v1/shares/:share_id" },
        { "GET", "/api/v1/spaces", "/api/v1/spaces" },
        { "GET", "/api/v1/trash", "/api/v1/trash" },
        { "GET", "/api/v1/trash/40000000-0000-4000-8000-000000000001", "/api/v1/trash/:node_id" },
        { "GET", "/api/v1/uploads", "/api/v1/uploads" },
        { "GET", "/api/v1/uploads/40000000-0000-4000-8000-000000000001", "/api/v1/uploads/:upload_id" },
        { "GET", "/api/v1/users/me", "/api/v1/users/me" },
        { "GET", "/api/v1/users/me/download-concurrency", "/api/v1/users/me/download-concurrency" },
        { "GET", "/api/v1/users/me/transfer-rates", "/api/v1/users/me/transfer-rates" },
        { "GET", "/api/v1/users/me/upload-capacity", "/api/v1/users/me/upload-capacity" },
        { "GET", "/api/v1/users/me/upload-concurrency", "/api/v1/users/me/upload-concurrency" },
        { "GET", "/health/live", "/health/live" },
        { "GET", "/health/ready", "/health/ready" },
        { "HEAD", "/api/v1/nodes/40000000-0000-4000-8000-000000000001/content", "/api/v1/nodes/:node_id/content" },
        { "HEAD",
          "/api/v1/shared/40000000-0000-4000-8000-000000000001/nodes/40000000-0000-4000-8000-000000000001/content",
          "/api/v1/shared/:share_id/nodes/:node_id/content" },
        { "HEAD", "/api/v1/uploads/40000000-0000-4000-8000-000000000001", "/api/v1/uploads/:upload_id" },
        { "PATCH", "/api/v1/admin/users/40000000-0000-4000-8000-000000000001", "/api/v1/admin/users/:user_id" },
        { "PATCH", "/api/v1/nodes/40000000-0000-4000-8000-000000000001", "/api/v1/nodes/:node_id" },
        { "PATCH", "/api/v1/uploads/40000000-0000-4000-8000-000000000001", "/api/v1/uploads/:upload_id" },
        { "PATCH", "/api/v1/users/me", "/api/v1/users/me" },
        { "POST", "/api/v1/admin/invites", "/api/v1/admin/invites" },
        { "POST", "/api/v1/admin/invites/batch/delete", "/api/v1/admin/invites/batch/delete" },
        { "POST", "/api/v1/admin/invites/batch/revoke", "/api/v1/admin/invites/batch/revoke" },
        { "POST", "/api/v1/admin/invites/40000000-0000-4000-8000-000000000001/reveal",
          "/api/v1/admin/invites/:invite_id/reveal" },
        { "POST", "/api/v1/admin/invites/40000000-0000-4000-8000-000000000001/revoke",
          "/api/v1/admin/invites/:invite_id/revoke" },
        { "POST", "/api/v1/admin/user-deletions/batch", "/api/v1/admin/user-deletions/batch" },
        { "POST", "/api/v1/admin/users/batch/disable", "/api/v1/admin/users/batch/disable" },
        { "POST", "/api/v1/admin/users/40000000-0000-4000-8000-000000000001/deletion",
          "/api/v1/admin/users/:user_id/deletion" },
        { "POST", "/api/v1/auth/register", "/api/v1/auth/register" },
        { "POST", "/api/v1/auth/sessions", "/api/v1/auth/sessions" },
        { "POST", "/api/v1/nodes", "/api/v1/nodes" },
        { "POST", "/api/v1/nodes/batch/move", "/api/v1/nodes/batch/move" },
        { "POST", "/api/v1/nodes/batch/trash", "/api/v1/nodes/batch/trash" },
        { "POST", "/api/v1/nodes/40000000-0000-4000-8000-000000000001/copy", "/api/v1/nodes/:node_id/copy" },
        { "POST", "/api/v1/shared/40000000-0000-4000-8000-000000000001/access", "/api/v1/shared/:share_id/access" },
        { "POST", "/api/v1/shares", "/api/v1/shares" },
        { "POST", "/api/v1/shares/batch/delete", "/api/v1/shares/batch/delete" },
        { "POST", "/api/v1/shares/batch/revoke", "/api/v1/shares/batch/revoke" },
        { "POST", "/api/v1/shares/40000000-0000-4000-8000-000000000001/reveal", "/api/v1/shares/:share_id/reveal" },
        { "POST", "/api/v1/shares/40000000-0000-4000-8000-000000000001/revoke", "/api/v1/shares/:share_id/revoke" },
        { "POST", "/api/v1/trash/batch/purge", "/api/v1/trash/batch/purge" },
        { "POST", "/api/v1/trash/batch/restore", "/api/v1/trash/batch/restore" },
        { "POST", "/api/v1/trash/40000000-0000-4000-8000-000000000001/restore", "/api/v1/trash/:node_id/restore" },
        { "POST", "/api/v1/uploads", "/api/v1/uploads" },
        { "POST", "/api/v1/uploads/40000000-0000-4000-8000-000000000001/complete",
          "/api/v1/uploads/:upload_id/complete" },
        { "POST", "/api/v1/users/me/deletion", "/api/v1/users/me/deletion" },
        { "POST", "/api/v1/users/me/password", "/api/v1/users/me/password" },
        { "PUT", "/api/v1/admin/quota-defaults", "/api/v1/admin/quota-defaults" },
        { "PUT",
          "/api/v1/admin/spaces/40000000-0000-4000-8000-000000000001/contributions/40000000-0000-4000-8000-000000000001/quota",
          "/api/v1/admin/spaces/:space_id/contributions/:user_id/quota" },
        { "PUT", "/api/v1/admin/spaces/40000000-0000-4000-8000-000000000001/quota",
          "/api/v1/admin/spaces/:space_id/quota" },
        { "PUT", "/api/v1/admin/storage", "/api/v1/admin/storage" },
        { "PUT", "/api/v1/admin/transfer-rate-defaults", "/api/v1/admin/transfer-rate-defaults" },
        { "PUT", "/api/v1/admin/users/40000000-0000-4000-8000-000000000001/download-concurrency",
          "/api/v1/admin/users/:user_id/download-concurrency" },
        { "PUT", "/api/v1/admin/users/40000000-0000-4000-8000-000000000001/transfer-rates",
          "/api/v1/admin/users/:user_id/transfer-rates" },
        { "PUT", "/api/v1/admin/users/40000000-0000-4000-8000-000000000001/upload-concurrency",
          "/api/v1/admin/users/:user_id/upload-concurrency" },
    };
    BOOST_REQUIRE_EQUAL(std::size(routes), 98u);
    for (const auto& route : routes) {
        auto wire = f.exchange(request(route.method, route.path, "Origin: https://evil.example\r\n"));
        status(wire, "403 Forbidden");
        cleared(wire, false);
        BOOST_CHECK(wire.find("access-control-") == std::string::npos);
        BOOST_REQUIRE(!f.committed.empty() && !f.finished.empty());
        BOOST_CHECK_EQUAL(f.committed.back().route, route.pattern);
        BOOST_CHECK_EQUAL(f.finished.back().route, route.pattern);
        BOOST_CHECK(f.finished.back().requestId == f.committed.back().requestId);
    }
    BOOST_CHECK(f.dispatcher.jobs.empty());
    BOOST_CHECK(f.uploadDispatcher.jobs.empty());
    BOOST_CHECK_EQUAL(f.codec.calls, 0);
    BOOST_CHECK(!f.policy.overview.full.start() && !f.policy.overview.usage.start());
}

namespace {
using DeleteJob = Fake::TypedJob<RequestAccountDeletion, AccountDeletionStatus>;
using QueryDeletionJob = Fake::TypedJob<GetAccountDeletion, AccountDeletionStatus>;
const std::string ownDeletion = "/api/v1/users/me/deletion";
const std::string managedDeletion = "/api/v1/admin/users/" + uid.toString() + "/deletion";
const std::string deletionBody = R"({"current_password":"secret.pass"})";
AccountDeletionStatus acceptedDeletion() { return { uid, ProcessingDeletion{ DeletionPhase::Transfers }, UtcTime{}, UtcTime{} }; }
}  // namespace

// 注销使用操作者的凭据，仅本人 Cookie 注销获确认才清除。
BOOST_AUTO_TEST_CASE(deletionAcceptUsesActorCredentialAndClearsOnlyOwnConfirmedCookie) {
    Fixture f;
    for (bool own : { true, false })
        for (bool browser : { true, false }) {
            const auto index = f.dispatcher.jobs.size();
            Client c(f.server.listenAddress());
            c.send(request("POST", own ? ownDeletion : managedDeletion, (browser ? cookie + same : auth) + userCondition, deletionBody));
            f.until([&] { return f.dispatcher.jobs.size() > index; });
            auto job = f.job<DeleteJob>(index);
            BOOST_REQUIRE(job->command);
            const auto& cmd = *job->command;
            BOOST_CHECK(job->context.credential.mode == (browser ? CredentialMode::Cookie : CredentialMode::Bearer));
            BOOST_CHECK(cmd.currentPassword.view() == "secret.pass");
            BOOST_CHECK(cmd.source == AuthenticationSource::ipv4({ 203, 0, 113, 7 }));
            BOOST_CHECK(std::holds_alternative<DeleteOwnAccount>(cmd.scope) == own);
            if (!own) BOOST_CHECK(std::get<DeleteManagedAccount>(cmd.scope).target == uid);
            BOOST_CHECK(std::get<UserCondition>(cmd.expected).id == uid);
            BOOST_CHECK_EQUAL(std::get<UserCondition>(cmd.expected).revision.value(), 1);
            job->result.emplace(acceptedDeletion());
            f.dispatcher.release(job);
            f.until([&] {c.read();return c.eof; });
            status(c.bytes, "202 Accepted");
            cleared(c.bytes, own && browser);
            Json expected{ { "user_id", uid.toString() },
                           { "state", "PROCESSING" },
                           { "phase", "TRANSFERS" },
                           { "reason", nullptr },
                           { "accepted_at", "1970-01-01T00:00:00.000000Z" },
                           { "updated_at", "1970-01-01T00:00:00.000000Z" } };
            BOOST_CHECK(body(c.bytes) == expected);
            BOOST_CHECK(c.bytes.find("secret.pass") == std::string::npos);
            BOOST_CHECK(c.bytes.find(token) == std::string::npos);
            BOOST_REQUIRE(!f.finished.empty());
            BOOST_CHECK(f.finished.back().route == (own ? "/api/v1/users/me/deletion" : "/api/v1/admin/users/:user_id/deletion"));
            BOOST_CHECK(c.bytes.find("cache-control: no-store") != std::string::npos);
            BOOST_CHECK(c.bytes.find(job->context.requestId.toString()) != std::string::npos);
        }
}
// 注销的路径、媒体、条件和密码不合法时不得投递。
BOOST_AUTO_TEST_CASE(deletionRejectsMalformedInputBeforeSubmission) {
    Fixture f;
    auto reject = [&](std::string input, int code) {
        auto wire = f.exchange(input);
        BOOST_CHECK_EQUAL(wire.substr(0, 12), "HTTP/1.1 " + std::to_string(code));
        cleared(wire, false);
        BOOST_CHECK(wire.find("secret.pass") == std::string::npos);
    };
    for (const auto& path : { ownDeletion, managedDeletion }) {
        for (auto invalid : { "{}", "[]", R"({"current_password":7})", R"({"current_password":"short"})",
                              R"({"current_password":"secret.pass","current_password":"secret.pass"})",
                              R"({"current_password":"secret.pass","target":"x"})" })
            reject(request("POST", path, cookie + same + userCondition, invalid), 400);
        reject(request("POST", path, cookie + same, deletionBody), 428);
        reject(request("POST", path, cookie + same + "If-Match: *\r\n", deletionBody), 400);
        reject(request("POST", path, cookie + same + userCondition + userCondition, deletionBody), 400);
        reject(request("POST", path, cookie + "Origin: https://drive.example\r\n" + userCondition, deletionBody), 403);
        reject(request("POST", path, auth + cookie + same + userCondition, deletionBody), 400);
        reject(request("POST", path, userCondition, deletionBody), 401);
        reject(request("POST", path + "?x=1", auth + userCondition, deletionBody), 400);
        reject(request("POST", path, auth + userCondition, std::string(65537, 'x')), 413);
        auto media = request("POST", path, auth + userCondition, deletionBody);
        media.replace(media.find("application/json"), 16, "text/plain");
        reject(media, 415);
    }
    reject(request("GET", managedDeletion + "?x=1", auth), 400);
    reject(request("GET", managedDeletion, auth, "x"), 413);
    reject(request("GET", managedDeletion, auth + "Trailer: X-Test\r\n"), 400);
    reject(request("GET", "/api/v1/admin/users/bad/deletion", auth), 400);
    BOOST_CHECK_EQUAL(f.dispatcher.submissions, 0);
}
// 拒绝、异常受理和提交未知都不能被当作已确认注销来清除 Cookie。
BOOST_AUTO_TEST_CASE(deletionBusinessErrorsAndInvalidAcceptanceNeverClearCookie) {
    Fixture f;
    for (const auto& path : { ownDeletion, managedDeletion }) {
        struct Failure {
            ErrorCode code;
            const char* statusLine;
            const char* wireCode;
        };
        for (auto failure : { Failure{ ErrorCode::Unauthenticated, "401 Unauthorized", "UNAUTHENTICATED" },
                              Failure{ ErrorCode::Forbidden, "403 Forbidden", "FORBIDDEN" },
                              Failure{ ErrorCode::PreconditionFailed, "412 Precondition Failed", "PRECONDITION_FAILED" },
                              Failure{ ErrorCode::RateLimited, "429 Too Many Requests", "RATE_LIMITED" },
                              Failure{ ErrorCode::CommitOutcomeUnknown, "500 Internal Server Error", "COMMIT_OUTCOME_UNKNOWN" } }) {
            auto wire = f.success<DeleteJob>(request("POST", path, cookie + same + userCondition, deletionBody), failure.code);
            status(wire, failure.statusLine);
            BOOST_CHECK_EQUAL(body(wire)["error"]["code"], failure.wireCode);
            cleared(wire, false);
        }
        auto invalid = acceptedDeletion();
        invalid.progress = CompletedDeletion{};
        auto wire = f.success<DeleteJob>(request("POST", path, cookie + same + userCondition, deletionBody), invalid);
        status(wire, "500 Internal Server Error");
        cleared(wire, false);
    }
    const auto index = f.dispatcher.jobs.size();
    Client c(f.server.listenAddress());
    c.send(request("POST", managedDeletion, auth + "If-Match: \"quota-space-" + uid.toString() + "-9\"\r\n", deletionBody));
    f.until([&] { return f.dispatcher.jobs.size() > index; });
    auto job = f.job<DeleteJob>(index);
    BOOST_CHECK(std::holds_alternative<QuotaCondition>(job->command->expected));
    job->result.emplace(ErrorCode::Forbidden);
    f.dispatcher.release(job);
    f.until([&] {c.read();return c.eof; });
    status(c.bytes, "403 Forbidden");
    f.dispatcher.rejection = SubmitError::QueueFull;
    status(f.exchange(request("POST", ownDeletion, auth + userCondition, deletionBody)), "503 Service Unavailable");
    BOOST_CHECK_EQUAL(f.dispatcher.jobs.size(), index + 1);
}
// 管理员只应看到允许公开的注销进度字段。
BOOST_AUTO_TEST_CASE(deletionAdminQueryReturnsPublicSnapshot) {
    Fixture f;
    auto check = [&](DeletionProgress progress, const char* state, const char* phase, Json reason) {
        auto value = acceptedDeletion();
        value.progress = progress;
        value.updatedAt += std::chrono::microseconds(1);
        auto wire = f.success<QueryDeletionJob>(request("GET", managedDeletion, cookie + "If-None-Match: *\r\n"), value);
        status(wire, "200 OK");
        cleared(wire, false);
        auto obj = body(wire);
        BOOST_CHECK_EQUAL(obj.size(), 6);
        BOOST_CHECK_EQUAL(obj["user_id"], uid.toString());
        BOOST_CHECK_EQUAL(obj["state"], state);
        BOOST_CHECK_EQUAL(obj["phase"], phase);
        BOOST_CHECK(obj["reason"] == reason);
        BOOST_CHECK_EQUAL(obj["updated_at"], "1970-01-01T00:00:00.000001Z");
    };
    check(ProcessingDeletion{ DeletionPhase::PrivateTree }, "PROCESSING", "PRIVATE_TREE", nullptr);
    check(BlockedDeletion{ DeletionPhase::Transfers, DeletionBlockReason::StorageUnavailable }, "BLOCKED", "TRANSFERS",
          "STORAGE_UNAVAILABLE");
    check(BlockedDeletion{ DeletionPhase::Finalize, DeletionBlockReason::IntegrityError }, "BLOCKED", "FINALIZE", "INTEGRITY_ERROR");
    check(CompletedDeletion{}, "COMPLETED", "DONE", nullptr);
    for (auto [code, http] : { std::pair{ ErrorCode::NotFound, "404 Not Found" }, { ErrorCode::Forbidden, "403 Forbidden" } })
        status(f.success<QueryDeletionJob>(request("GET", managedDeletion, auth), code), http);
}
// 超时或断连后再交付受理结果，不能重复结束交换。
BOOST_AUTO_TEST_CASE(deletionTimeoutAndDisconnectRetireLateAdmissionExactlyOnce) {
    for (bool disconnect : { false, true }) {
        Fixture f({ 1, 1, 0.08 });
        Client c(f.server.listenAddress());
        c.send(request("POST", ownDeletion, cookie + same + userCondition, deletionBody));
        f.until([&] { return !f.dispatcher.jobs.empty(); });
        auto job = f.job<DeleteJob>();
        BOOST_REQUIRE(f.dispatcher.startFinal(job));
        job->result.emplace(acceptedDeletion());
        if (disconnect) {
            // 发送 RST；单纯半关闭仍允许服务器等待任务结果。
            linger reset{ 1, 0 };
            BOOST_REQUIRE_EQUAL(::setsockopt(c.fd, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset)), 0);
            ::close(c.fd);
            c.fd = -1;
        }
        if (!disconnect) {
            f.until([&] { c.read(); return !f.finished.empty() && c.eof; });
            BOOST_CHECK(f.finished.back().reason == HttpCancelReason::ResponseTimeout);
            cleared(c.bytes, false);
            BOOST_CHECK(c.bytes.find("202 Accepted") == std::string::npos);
        }
        const auto wire = c.bytes;
        f.dispatcher.release(job);
        f.until([&] { return f.dispatcher.deliveries == 1 && !f.finished.empty(); });
        BOOST_CHECK(!job->cancelled);
        if (!disconnect) c.read();
        BOOST_CHECK_EQUAL(wire, c.bytes);
        BOOST_CHECK_EQUAL(f.finished.size(), 1);
        BOOST_CHECK(!job->command);
        BOOST_CHECK_EQUAL(f.dispatcher.submissions, 1);
        status(f.success<QueryDeletionJob>(request("GET", managedDeletion), acceptedDeletion()), "200 OK");
    }
}

namespace {
const std::string deletionsPath = "/api/v1/admin/user-deletions";
const std::string disablePath = "/api/v1/admin/users/batch/disable";
const std::string passwordMarker = "batch-password-marker";
using PageJob = Fake::TypedJob<ListDeletions, BoundDeletionPage>;
using DisableJob = Fake::TypedJob<DisableUsersBatch, BatchReply<UserId>>;
using BatchDeletionJob = Fake::TypedJob<DeleteUsersBatch, BatchReply<UserId, AccountDeletionStatus>>;
std::string targetId(unsigned n) {
    auto id = uid.toString();
    const auto suffix = std::to_string(n);
    id.replace(id.size() - suffix.size(), suffix.size(), suffix);
    return id;
}
Json userBatch(unsigned count) {
    Json items = Json::array();
    for (unsigned i = 0; i < count; ++i) {
        auto id = targetId(i + 1);
        items.push_back({ { "user_id", id }, { "if_match", "\"user-" + id + "-1\"" } });
    }
    return { { "items", std::move(items) } };
}
}  // namespace

// 批次中有非法输入时整批拒绝，不先执行合法前缀。
BOOST_AUTO_TEST_CASE(batchRejectsWholeInputBeforeAdmission) {
    Fixture f;
    const auto valid = userBatch(1);
    auto reject = [&](const std::string& data, const std::string& path = disablePath, const std::string& headers = auth) {
        status(f.exchange(request("POST", path, headers, data)), "400 Bad Request");
    };
    reject(valid.dump(), disablePath + "?x=1");
    reject(valid.dump(), disablePath, auth + userCondition);
    reject(valid.dump() + std::string(1, '\0') + "trailing");
    reject(userBatch(0).dump());
    reject(userBatch(101).dump());
    for (auto tag : std::vector<std::string>{ "*", "W/\"user-x\"", "\"user-" + uid.toString() + "-9223372036854775808\"" }) {
        auto invalid = valid;
        invalid["items"][0]["if_match"] = tag;
        reject(invalid.dump());
    }
    auto late = userBatch(100);
    late["items"][99].erase("if_match");
    reject(late.dump());
    auto duplicate = userBatch(2);
    duplicate["items"][0]["user_id"] = "abcdef00-0000-4000-8000-000000000001";
    duplicate["items"][1]["user_id"] = "ABCDEF00-0000-4000-8000-000000000001";
    reject(duplicate.dump());
    reject("{\"items\":" + valid["items"].dump() + ",\"items\":" + valid["items"].dump() + "}");
    auto missing = valid;
    reject(missing.dump(), deletionsPath + "/batch");
    missing["current_password"] = "x";
    reject(missing.dump(), deletionsPath + "/batch");
    auto text = valid.dump();
    text.insert(text.find("\"if_match\""), "\"if_match\":" + valid["items"][0]["if_match"].dump() + ",");
    reject(text);
    auto unknown = valid;
    unknown["items"][0]["extra"] = true;
    reject(unknown.dump());
    status(f.exchange(request("POST", disablePath, cookie + "Origin: https://drive.example\r\n", valid.dump())), "403 Forbidden");
    status(f.exchange(request("POST", disablePath, "", valid.dump())), "401 Unauthorized");
    status(f.exchange(request("POST", disablePath, auth, std::string(kMaxJsonBytes + 1, ' '))), "413 Content Too Large");
    BOOST_CHECK_EQUAL(f.dispatcher.submissions, 0u);
}

// 最大批次的混合结果按请求顺序保留，未知项与未执行项分开。
BOOST_AUTO_TEST_CASE(batchDeletionMaximumAndOrderedMixedReply) {
    Fixture f;
    auto input = userBatch(100);
    input["current_password"] = passwordMarker;
    BatchReply<UserId, AccountDeletionStatus> reply;
    for (const auto& target : input["items"]) {
        auto task = acceptedDeletion();
        task.userId = UserId::parse(target["user_id"].get<std::string>()).value();
        reply.push_back({ task.userId, task });
    }
    auto data = input.dump();
    data.resize(kMaxJsonBytes, ' ');
    auto forward = f.batches.deleteUsers;
    f.batches.deleteUsers = [forward](auto ctx, DeleteUsersBatch cmd, auto complete) {
        BOOST_CHECK(cmd.currentPassword.view() == passwordMarker);
        BOOST_CHECK(cmd.source == AuthenticationSource::ipv4({ 203, 0, 113, 7 }));
        return forward(ctx, std::move(cmd), std::move(complete));
    };
    auto wire = f.success<BatchDeletionJob>(request("POST", deletionsPath + "/batch", cookie + same, data), reply);
    status(wire, "200 OK");
    cleared(wire, false);
    BOOST_CHECK(wire.find(passwordMarker) == std::string::npos);
    BOOST_CHECK_EQUAL(f.finished.back().route, deletionsPath + "/batch");
    auto items = body(wire)["items"];
    BOOST_REQUIRE_EQUAL(items.size(), 100u);
    BOOST_CHECK(body(wire).dump().size() <= kMaxJsonBytes);
    for (std::size_t i = 0; i < items.size(); ++i) {
        BOOST_CHECK(items[i]["task"]["user_id"] == input["items"][i]["user_id"]);
        BOOST_CHECK(items[i]["task"]["phase"] == "TRANSFERS");
    }
    input = userBatch(4);
    input["current_password"] = passwordMarker;
    reply.resize(4, reply.front());
    reply[1].outcome = BatchRejected{ ErrorCode::PreconditionFailed };
    reply[2].outcome = BatchCommitUnknown{};
    reply[3].outcome = BatchUnexecuted{ BatchStop::CommitUnknown };
    wire = f.success<BatchDeletionJob>(request("POST", deletionsPath + "/batch", auth, input.dump()), reply);
    items = body(wire)["items"];
    BOOST_REQUIRE_EQUAL(items.size(), 4u);
    for (std::size_t i = 0; i < 4; ++i) BOOST_CHECK(items[i]["id"] == input["items"][i]["user_id"]);
    BOOST_CHECK(items[1]["outcome"] == "REJECTED" && items[1]["code"] == "PRECONDITION_FAILED");
    BOOST_CHECK(items[2]["outcome"] == "UNKNOWN" && items[2]["code"] == "COMMIT_OUTCOME_UNKNOWN");
    BOOST_CHECK(items[3]["outcome"] == "NOT_EXECUTED" && items[3]["code"] == "COMMIT_OUTCOME_UNKNOWN");
    for (auto [error, expected, code] : { std::tuple{ ErrorCode::Forbidden, "403 Forbidden", "FORBIDDEN" },
                                          { ErrorCode::RateLimited, "429 Too Many Requests", "RATE_LIMITED" },
                                          { ErrorCode::CommitOutcomeUnknown, "500 Internal Server Error", "COMMIT_OUTCOME_UNKNOWN" } }) {
        wire = f.success<BatchDeletionJob>(request("POST", deletionsPath + "/batch", cookie + same, input.dump()), error);
        status(wire, expected);
        cleared(wire, false);
        BOOST_CHECK(body(wire)["error"]["code"] == code);
        BOOST_CHECK(wire.find(passwordMarker) == std::string::npos);
    }
    std::swap(reply[0], reply[1]);
    status(f.success<BatchDeletionJob>(request("POST", deletionsPath + "/batch", auth, input.dump()), reply), "500 Internal Server Error");
}

// 逐类检查批量成功字段及每个目标的独立条件。
BOOST_AUTO_TEST_CASE(batchSuccessShapesAndPerItemConditions) {
    Fixture f;
    auto call = [&](const std::string& path, const Json& input, auto jobTag, auto reply) {
        using Job = std::remove_pointer_t<decltype(jobTag)>;
        const auto wire = f.success<Job>(request("POST", path, auth, input.dump()), std::move(reply));
        status(wire, "200 OK");
        return body(wire)["items"].at(0);
    };
    Json bare{ { "id", uid.toString() }, { "outcome", "SUCCEEDED" } };
    auto users = userBatch(1);
    users["items"][0]["if_match"] = "\"quota-space-" + uid.toString() + "-9\"";
    Client client(f.server.listenAddress());
    client.send(request("POST", disablePath, auth, users.dump()));
    f.until([&] { return !f.dispatcher.jobs.empty(); });
    auto job = f.job<DisableJob>();
    BOOST_CHECK(std::holds_alternative<QuotaCondition>(job->command->targets.items()[0].expected));
    job->result.emplace(BatchReply<UserId>{ { uid, {} } });
    f.dispatcher.release(job);
    f.until([&] {client.read();return client.eof; });
    BOOST_CHECK(body(client.bytes)["items"][0] == bare);
    using InviteJob = Fake::TypedJob<RevokeInvitesBatch, BatchReply<InviteId>>;
    const auto invite = InviteId::parse(uid.toString()).value();
    Json invites{ { "items", Json::array({ { { "invite_id", uid.toString() } } }) } };
    BOOST_CHECK(call("/api/v1/admin/invites/batch/revoke", invites, (InviteJob*)nullptr, BatchReply<InviteId>{ { invite, {} } }) == bare);
    const auto node = NodeId::parse(uid.toString()).value();
    const auto trash = TrashId::parse(uid.toString()).value();
    Json nodes{ { "items", Json::array({ { { "node_id", uid.toString() }, { "if_match", "\"trash-" + uid.toString() + "-1\"" } } }) } };
    auto move = nodes;
    move["parent_id"] = targetId(2);
    using MoveJob = Fake::TypedJob<MoveNodesBatch, BatchReply<NodeId>>;
    BOOST_CHECK(call("/api/v1/nodes/batch/move", move, (MoveJob*)nullptr, BatchReply<NodeId>{ { node, {} } }) == bare);
    using TrashJob = Fake::TypedJob<TrashNodesBatch, BatchReply<NodeId, TrashId>>;
    auto trashed = bare;
    trashed["trash_id"] = targetId(2);
    BOOST_CHECK(call("/api/v1/nodes/batch/trash", nodes, (TrashJob*)nullptr,
                     BatchReply<NodeId, TrashId>{ { node, TrashId::parse(targetId(2)).value() } }) == trashed);
    Json entries{ { "items", Json::array({ { { "trash_id", uid.toString() }, { "if_match", "\"node-" + uid.toString() + "-2\"" } } }) } };
    using RestoreJob = Fake::TypedJob<RestoreTrashBatch, BatchReply<TrashId, NodeId>>;
    auto restored = bare;
    restored["node_id"] = targetId(2);
    BOOST_CHECK(call("/api/v1/trash/batch/restore", entries, (RestoreJob*)nullptr,
                     BatchReply<TrashId, NodeId>{ { trash, NodeId::parse(targetId(2)).value() } }) == restored);
    using PurgeJob = Fake::TypedJob<PurgeTrashBatch, BatchReply<TrashId>>;
    BOOST_CHECK(call("/api/v1/trash/batch/purge", entries, (PurgeJob*)nullptr, BatchReply<TrashId>{ { trash, {} } }) == bare);
}

// 注销任务分页先校验游标签名，再由应用核对权限与绑定。
BOOST_AUTO_TEST_CASE(deletionPagesAuthorizeAndVerifySignedCursor) {
    Fixture f;
    const auto instance = InstanceId::parse(targetId(9)).value();
    const auto path = deletionsPath + "?state=PROCESSING&limit=1";
    const auto statusValue = acceptedDeletion();
    DeletionListCursor cursor{ instance, uid, DeletionState::Processing, PageSize::from(1).value(), { statusValue.acceptedAt, uid } };
    BoundDeletionPage page{ { { statusValue, LoginName::parse("alice").value() } }, cursor };
    auto wire = f.success<PageJob>(request("GET", path), page);
    status(wire, "200 OK");
    BOOST_CHECK(body(wire)["items"][0]["login_name"] == "alice");
    const auto tokenValue = body(wire)["next_cursor"].get<std::string>();
    auto tampered = tokenValue;
    tampered[0] = tampered[0] == 'A' ? 'B' : 'A';
    const auto submissions = f.dispatcher.submissions;
    for (const auto& query : std::vector<std::string>{ "limit=0", "limit=201", "limit=1&limit=1", "sort_by=accepted_at",
                                                       "state=bad", "cursor=" + tampered })
        status(f.exchange(request("GET", deletionsPath + "?" + query)), "400 Bad Request");
    const auto wrong = encodeListingCursor(listingCursor(uid, ListingScope::Users, kUserOrder, std::string("alice"), uid), f.cursors);
    BOOST_REQUIRE(wrong);
    status(f.exchange(request("GET", deletionsPath + "?cursor=" + wrong.value())), "400 Bad Request");
    BOOST_CHECK_EQUAL(f.dispatcher.submissions, submissions);
    // 应用先授权，再在同一读视图中核对游标与本次请求；HTTP 完整传递绑定。
    auto continuation = [&](const std::string& query, InstanceId current, UserId actor, bool valid) {
        const auto index = f.dispatcher.jobs.size();
        Client client(f.server.listenAddress());
        client.send(request("GET", query + "&cursor=" + tokenValue));
        f.until([&] { return f.dispatcher.jobs.size() > index; });
        auto job = f.job<PageJob>(index);
        auto position = deletionListAfter(*job->command, current, actor);
        BOOST_REQUIRE_EQUAL(bool(position), valid);
        if (valid) {
            BOOST_REQUIRE(position.value());
            BOOST_CHECK(position.value()->userId == uid);
            job->result.emplace(BoundDeletionPage{});
        } else
            job->result.emplace(position.error());
        f.dispatcher.release(job);
        f.until([&] {client.read();return client.eof; });
        status(client.bytes, valid ? "200 OK" : "400 Bad Request");
        if (valid) BOOST_CHECK(body(client.bytes) == (Json{ { "items", Json::array() }, { "next_cursor", nullptr } }));
    };
    continuation(path, instance, uid, true);
    continuation(path, InstanceId::parse(targetId(8)).value(), uid, false);
    continuation(path, instance, UserId::parse(targetId(8)).value(), false);
    continuation(deletionsPath + "?limit=1", instance, uid, false);
    continuation(deletionsPath + "?state=PROCESSING&limit=2", instance, uid, false);
    for (auto [error, expected] : { std::pair{ ErrorCode::Forbidden, "403 Forbidden" },
                                    { ErrorCode::Unauthenticated, "401 Unauthorized" },
                                    { ErrorCode::QueryLimitExceeded, "503 Service Unavailable" } })
        status(f.success<PageJob>(request("GET", path), error), expected);
    page.next.reset();
    page.items.clear();
    for (unsigned i = 0; i < 200; ++i) {
        auto task = statusValue;
        task.userId = UserId::parse(targetId(i + 1)).value();
        task.progress = BlockedDeletion{ DeletionPhase::PrivateTree, DeletionBlockReason::StorageUnavailable };
        page.items.push_back({ task, LoginName::parse(std::string(32, 'a')).value() });
    }
    page.items.back().status.progress = CompletedDeletion{};
    page.items.back().loginName.reset();
    wire = f.success<PageJob>(request("GET", deletionsPath + "?limit=200"), page);
    status(wire, "200 OK");
    BOOST_CHECK_EQUAL(body(wire)["items"].size(), 200u);
    BOOST_CHECK(body(wire)["items"].front()["reason"] == "STORAGE_UNAVAILABLE");
    BOOST_CHECK(body(wire)["items"].back()["login_name"].is_null());
    BOOST_CHECK(body(wire).dump().size() <= 128 * 1024);
    page.items.push_back(page.items.front());
    status(f.success<PageJob>(request("GET", deletionsPath + "?limit=200"), page), "500 Internal Server Error");
}

// 取消已运行批次时通知停止后续目标，迟到结果仍须交付。
BOOST_AUTO_TEST_CASE(batchCancellationStopsLaterTargetsAndRetiresLateCompletion) {
    for (bool disconnect : { false, true }) {
        Fixture f({ 1, 1, 0.08 });
        Client client(f.server.listenAddress());
        client.send(request("POST", disablePath, auth, userBatch(2).dump()));
        f.until([&] { return !f.dispatcher.jobs.empty(); });
        auto job = f.job<DisableJob>();
        auto stop = job->command->stop;
        BOOST_REQUIRE(f.dispatcher.startFinal(job));
        BOOST_CHECK(!stop.requested());
        if (disconnect) {
            linger reset{ 1, 0 };
            BOOST_REQUIRE_EQUAL(::setsockopt(client.fd, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset)), 0);
            ::close(client.fd);
            client.fd = -1;
        }
        f.until([&] { return stop.requested() && !f.finished.empty(); });
        if (!disconnect) {
            BOOST_CHECK(f.finished.back().reason == HttpCancelReason::ResponseTimeout);
            f.until([&] {client.read();return client.eof; });
        }
        const auto wire = client.bytes;
        job->result.emplace(BatchReply<UserId>{
            { uid, {} },
            { UserId::parse(targetId(2)).value(), BatchUnexecuted{ BatchStop::ServiceUnavailable } } });
        f.dispatcher.release(job);
        f.until([&] { return f.dispatcher.deliveries == 1; });
        BOOST_CHECK(!job->command && !job->cancelled);
        BOOST_CHECK_EQUAL(f.dispatcher.submissions, 1u);
        BOOST_CHECK_EQUAL(f.finished.size(), 1u);
        BOOST_CHECK_EQUAL(client.bytes, wire);
    }
}

// 传输策略按返回快照生成标签，错误条件和未授权分开处理。
BOOST_AUTO_TEST_CASE(transferPolicyRepresentationsConditionsAndAuthorization) {
    Fixture f;
    const auto user = "/api/v1/admin/users/" + uid.toString();
    const auto concurrency = user + "/upload-concurrency";
    const auto ratesPath = user + "/transfer-rates";
    const std::string defaultsPath = "/api/v1/admin/transfer-rate-defaults";
    const auto count = TransferCount::from(3).value();
    const auto max = TransferCount::from(5).value();
    const auto revision = Revision::from(2).value();
    const TransferRates pair{ TransferRate{}, TransferRate::from(512).value() };
    const UploadConcurrencyView limit{ { instanceId, uid, revision, count, max }, {}, count };
    const RateDefaultsView defaults{ { instanceId, revision, pair }, {}, pair };
    const UserRatesView ratesView{ { defaults.tag, uid, revision }, pair, {}, pair };
    const std::string uc = "\"uc." + instanceId.toString() + "." + uid.toString() + ".2.3.5\"";
    const std::string rd = "\"rd." + instanceId.toString() + ".2.0.512\"";
    const std::string ur = "\"ur." + instanceId.toString() + "." + uid.toString() + ".2.2.0.512\"";
    using GetCount = Fake::TypedJob<GetUploadConcurrency, UploadConcurrencyView>;
    using PutCount = Fake::TypedJob<SetUploadConcurrency, UploadConcurrencyView>;
    using GetDefaults = Fake::TypedJob<GetRateDefaults, RateDefaultsView>;
    using PutDefaults = Fake::TypedJob<SetRateDefaults, RateDefaultsView>;
    using GetRates = Fake::TypedJob<GetUserRates, UserRatesView>;
    using PutRates = Fake::TypedJob<SetUserRates, UserRatesView>;
    auto check = [&](const auto& wire, const auto& tag) {
        status(wire, "200 OK");
        BOOST_CHECK(wire.find("etag: " + tag + "\r\n") != std::string::npos);
        cleared(wire, false);
    };
    std::optional<UserId> expectedTarget;
    auto checkTarget = [&](auto ctx, auto cmd, auto done) {
        BOOST_CHECK(cmd.target == expectedTarget);
        return f.dispatcher.accept(ctx, std::move(cmd), std::move(done));
    };
    f.policy.getUploadConcurrency = checkTarget;
    f.policy.getUserRates = checkTarget;
    for (bool self : { false, true }) {
        expectedTarget = self ? std::nullopt : std::optional<UserId>{ uid };
        auto wire = f.success<GetCount>(
            request("GET", self ? "/api/v1/users/me/upload-concurrency" : concurrency, self ? cookie : auth), limit);
        check(wire, uc);
        BOOST_CHECK(body(wire) == (Json{ { "user_id", uid.toString() },
                                         { "default", 3 },
                                         { "override", nullptr },
                                         { "instance_max", 5 },
                                         { "effective", 3 } }));
        wire = f.success<GetRates>(request("GET", self ? "/api/v1/users/me/transfer-rates" : ratesPath, auth), ratesView);
        check(wire, ur);
        BOOST_CHECK(body(wire)["effective"]["download_kib_s"] == 512);
        BOOST_CHECK(body(wire)["override"]["upload_kib_s"].is_null());
    }
    auto wire = f.success<GetDefaults>(request("GET", defaultsPath), defaults);
    check(wire, rd);
    BOOST_CHECK(body(wire)["configured"]["upload_kib_s"] == 0);
    auto put = [&](const auto& path, const auto& tag, const auto& data) {
        return request("PUT", path, cookie + same + "If-Match: " + tag + "\r\n", data);
    };
    const std::string inherit = R"({"override":null})";
    const std::string ratesBody = R"({"upload_kib_s":0,"download_kib_s":null})";
    auto admitted = f.policy.setUserRates;
    f.policy.setUserRates = [&](auto ctx, auto cmd, auto done) {
        BOOST_CHECK(cmd.target == uid && cmd.value.upload && cmd.value.upload->value() == 0 && !cmd.value.download);
        BOOST_CHECK(std::holds_alternative<UserRatesTag>(cmd.expected));
        return admitted(ctx, std::move(cmd), std::move(done));
    };
    auto explicitRates = ratesView;
    explicitRates.overrides.upload = TransferRate{};
    check(f.success<PutRates>(put(ratesPath, ur, ratesBody), explicitRates), ur);
    auto explicitDefaults = defaults;
    explicitDefaults.overrides.upload = TransferRate{};
    check(f.success<PutDefaults>(put(defaultsPath, rd, ratesBody), explicitDefaults), rd);
    check(f.success<PutCount>(put(concurrency, uc, inherit), limit), uc);
    auto setCount = f.policy.setUploadConcurrency;
    std::optional<TransferCount> requested = TransferCount::from(16).value();
    f.policy.setUploadConcurrency = [&](auto ctx, auto cmd, auto done) {
        BOOST_CHECK(cmd.target == uid && cmd.value == requested);
        return setCount(ctx, std::move(cmd), std::move(done));
    };
    auto changed = limit;
    changed.overrideValue = TransferCount::from(16).value();
    changed.effective = max;
    changed.tag.revision = Revision::from(3).value();
    wire = f.success<PutCount>(put(concurrency, uc, R"({"override":16})"), changed);
    status(wire, "200 OK");
    BOOST_CHECK(body(wire)["effective"] == 5 && body(wire)["override"] == 16);
    BOOST_CHECK(wire.find(uc) == std::string::npos);
    const auto changedTag = "\"uc." + instanceId.toString() + "." + uid.toString() + ".3.3.5\"";
    check(f.success<PutCount>(put(concurrency, changedTag, R"({"override":16})"), changed), changedTag);
    requested.reset();
    auto reset = limit;
    reset.tag.revision = Revision::from(4).value();
    const auto resetTag = "\"uc." + instanceId.toString() + "." + uid.toString() + ".4.3.5\"";
    check(f.success<PutCount>(put(concurrency, changedTag, inherit), reset), resetTag);
    status(f.success<PutCount>(put(concurrency, changedTag, inherit), ErrorCode::PreconditionFailed), "412 Precondition Failed");
    status(f.success<PutCount>(put(concurrency, rd, inherit), ErrorCode::PreconditionFailed), "412 Precondition Failed");
    expectedTarget = uid;
    status(f.success<GetRates>(request("GET", ratesPath), ErrorCode::Forbidden), "403 Forbidden");
    wire = f.success<PutDefaults>(put(defaultsPath, rd, ratesBody), ErrorCode::CommitOutcomeUnknown);
    BOOST_CHECK(body(wire)["error"]["code"] == "COMMIT_OUTCOME_UNKNOWN");

    const auto before = f.dispatcher.submissions;
    for (auto invalid : { "{}", R"({"override":0})", R"({"override":17})", R"({"override":1.0})",
                          R"({"override":true})", R"({"override":null,"override":1})", R"({"override":1,"x":2})" })
        status(f.exchange(put(concurrency, uc, invalid)), "400 Bad Request");
    for (auto invalid : { R"({"upload_kib_s":0})", R"({"upload_kib_s":-1,"download_kib_s":1})",
                          R"({"upload_kib_s":0,"download_kib_s":1048577})",
                          R"({"upload_kib_s":0,"upload_kib_s":null,"download_kib_s":null})" })
        status(f.exchange(put(defaultsPath, rd, invalid)), "400 Bad Request");
    for (const auto& tag : std::vector<std::string>{ "*", "W/" + uc, uc + ", " + uc, "\"rd." + instanceId.toString() + ".01.0.512\"" })
        status(f.exchange(put(concurrency, tag, inherit)), "400 Bad Request");
    status(f.exchange(request("PUT", concurrency, auth, inherit)), "428 Precondition Required");
    status(f.exchange(request("PUT", concurrency, cookie + "Origin: https://drive.example\r\nIf-Match: " + uc + "\r\n",
                              inherit)),
           "403 Forbidden");
    status(f.exchange(request("GET", defaultsPath + "?unused=1")), "400 Bad Request");
    status(f.exchange(request("GET", "/api/v1/admin/users/ABCDEF00-0000-4000-8000-000000000001/transfer-rates")), "400 Bad Request");
    BOOST_CHECK_EQUAL(before, f.dispatcher.submissions);
}

// 以不同凭据追加数据时都必须实际扣减打开结果提供的预算。
BOOST_AUTO_TEST_CASE(cookieAndBearerPatchSpendTheBudgetReturnedByTheDispatcher) {
    Fixture f({ 128, 15, 30, 1, 1 });
    Client browser(f.server.listenAddress()), bearer(f.server.listenAddress());
    auto balance = std::make_shared<std::size_t>(2);
    auto open = [&](Client& client, const std::string& path, const std::string& credentials, CredentialMode mode) {
        const auto index = f.uploadDispatcher.jobs.size();
        client.send(
            request("PATCH", path,
                    credentials +
                        "Content-Type: application/offset+octet-stream\r\nUpload-Offset: 0\r\nContent-Length: 2\r\n") +
            "xy");
        f.until([&] { return f.uploadDispatcher.jobs.size() > index; });
        using Job = UploadTypedJob<PreparePatchCommand, PatchPreparation>;
        auto job = std::dynamic_pointer_cast<Job>(f.uploadDispatcher.jobs.at(index));
        BOOST_REQUIRE(job && job->context.credential.mode == mode);
        auto gate = std::make_shared<PatchGate>(f.loop);
        auto credit = std::make_shared<CreditGate>();
        credit->sharedBytes = balance;
        job->result.emplace(PatchPreparation{ PreparedPatch{ job->command.offset, UploadGeneration::from(1).value(),
                                                             std::make_unique<GatePatch>(gate), std::make_unique<GateAllowance>(credit) } });
        f.uploadDispatcher.release(job);
        return std::pair{ gate, credit };
    };
    auto [first, firstCredit] = open(browser, uploadPath, cookie + same, CredentialMode::Cookie);
    f.until([&] { return bool(first->feedCallback); });
    BOOST_REQUIRE_EQUAL(*balance, 0u);
    std::string another = uploadPath;
    another.back() = '8';
    auto [second, secondCredit] = open(bearer, another, auth, CredentialMode::Bearer);
    f.until([&] { return bool(secondCredit->wake); });
    BOOST_CHECK_EQUAL(second->feeds, 0u);
    linger reset{ 1, 0 };
    BOOST_REQUIRE_EQUAL(::setsockopt(browser.fd, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset)), 0);
    ::close(browser.fd);
    browser.fd = -1;
    // 暂停读事件时 RST 可能等到 PATCH 期限才被观察，另一条连接仍可继续。
    *balance = 2;
    secondCredit->resume(2);
    f.until([&] { return bool(second->feedCallback); });
    second->deliverFeed();
    f.until([&] { return bool(second->finishCallback); });
    second->deliverFinish(UploadOffset::from(2).value());
    f.until([&] {bearer.read();return bearer.eof; });
    status(bearer.bytes, "204 No Content");
    f.until([&] { return first->cancelled; });
    first->deliverFeed();
    f.until([&] { return first->task->delivered; });
    BOOST_CHECK(firstCredit->cancelled && secondCredit->cancelled);
    BOOST_CHECK_EQUAL(first->finishes, 0u);
    BOOST_CHECK_EQUAL(*balance, 0u);
}

// 登记容量和正文并发分别查询，上传与下载的条件不能混用。
BOOST_AUTO_TEST_CASE(capacitySnapshotAndDirectionalConcurrency) {
    Fixture f;
    using Snapshot = Fake::TypedJob<GetMyUploadCapacity, UploadCapacityView>;
    using Read = Fake::TypedJob<GetDownloadConcurrency, DownloadConcurrencyView>;
    using Write = Fake::TypedJob<SetDownloadConcurrency, DownloadConcurrencyView>;
    const std::string capacity = "/api/v1/users/me/upload-capacity";
    const std::string self = "/api/v1/users/me/download-concurrency";
    const auto admin = "/api/v1/admin/users/" + uid.toString() + "/download-concurrency";
    auto& dispatch = f.policy.capacity;
    dispatch.getMyUploadCapacity = [&](auto ctx, auto cmd, auto done) {
        return f.dispatcher.accept(ctx, cmd, std::move(done));
    };
    const UploadCapacityView snapshot{ 7, 9007199254740993ULL, {}, {} };
    for (const auto& headers : { auth, cookie }) {
        auto wire = f.success<Snapshot>(request("GET", capacity, headers), snapshot);
        status(wire, "200 OK");
        BOOST_CHECK(body(wire) == (Json{
                                      { "active_count", "7" },
                                      { "record_count", "9007199254740993" },
                                      { "max_active_uploads_per_user", 128 },
                                      { "max_active_uploads_total", 0 },
                                      { "max_upload_records_per_user", 0 },
                                      { "max_upload_records_total", 0 },
                                      { "upload_idle_timeout_days", 7 },
                                      { "upload_max_lifetime_days", 30 },
                                      { "upload_history_retention_days", 7 } }));
    }
    const UploadCapacityView configured{
        0,
        42,
        { UserActiveLimit::from(12).value(), InstanceActiveLimit::from(24).value(),
          UploadRecordLimit::from(60).value(), UploadRecordLimit::from(100).value() },
        { UploadDays::from(3).value(), UploadDays::from(20).value(), UploadDays::from(9).value() }
    };
    auto snapshotWire = f.success<Snapshot>(request("GET", capacity), configured);
    BOOST_CHECK(snapshotWire.find("cache-control: no-store") != std::string::npos);
    BOOST_CHECK(snapshotWire.find("x-request-id: ") != std::string::npos);
    BOOST_CHECK(body(snapshotWire) == (Json{
                                          { "active_count", "0" },
                                          { "record_count", "42" },
                                          { "max_active_uploads_per_user", 12 },
                                          { "max_active_uploads_total", 24 },
                                          { "max_upload_records_per_user", 60 },
                                          { "max_upload_records_total", 100 },
                                          { "upload_idle_timeout_days", 3 },
                                          { "upload_max_lifetime_days", 20 },
                                          { "upload_history_retention_days", 9 } }));
    std::optional<UserId> target;
    dispatch.getDownloadConcurrency = [&](auto ctx, auto cmd, auto done) {
        BOOST_CHECK(cmd.target == target);
        return f.dispatcher.accept(ctx, cmd, std::move(done));
    };
    const auto two = TransferCount::from(2).value();
    const auto five = TransferCount::from(5).value();
    DownloadConcurrencyView view{ { instanceId, uid, Revision::from(1).value(), two, five }, {}, two };
    auto tag = [](std::string revision) {
        return "\"dc." + instanceId.toString() + "." + uid.toString() + "." + revision + ".2.5\"";
    };
    auto check = [&](const auto& wire, const auto& revision) {
        status(wire, "200 OK");
        BOOST_CHECK(wire.find("etag: " + tag(revision) + "\r\n") != std::string::npos);
        BOOST_CHECK(body(wire)["instance_max"] == 5);
        BOOST_CHECK(body(wire)["effective"] == view.effective.value());
        cleared(wire, false);
    };
    check(f.success<Read>(request("GET", self, cookie), view), "1");
    target = uid;
    check(f.success<Read>(request("GET", admin), view), "1");
    status(f.success<Read>(request("GET", admin), ErrorCode::Forbidden), "403 Forbidden");
    auto put = [&](const std::string& condition, const std::string& data) {
        return request("PUT", admin, cookie + same + "If-Match: " + condition + "\r\n", data);
    };
    const std::string set = R"({"override":8})";
    const std::string reset = R"({"override":null})";
    const auto before = f.dispatcher.submissions;
    for (const auto& path : { self, admin, capacity }) {
        status(f.exchange(request("GET", path + "?unused=1")), "400 Bad Request");
        status(f.exchange(request("GET", path, "")), "401 Unauthorized");
    }
    for (const auto& bad : std::vector<std::string>{ "*", "W/" + tag("1"), tag("1") + ", " + tag("2"),
                                                     tag("01"), tag("0"), tag("9223372036854775808") })
        status(f.exchange(put(bad, set)), "400 Bad Request");
    for (auto bad : { "{}", R"({"override":17})", R"({"override":0})", R"({"override":null,"override":1})", R"({"override":3,"x":1})" })
        status(f.exchange(put(tag("1"), bad)), "400 Bad Request");
    status(f.exchange(request("PUT", admin, auth, set)), "428 Precondition Required");
    status(f.exchange(request("PUT", admin, cookie + "Origin: https://drive.example\r\n", set)), "403 Forbidden");
    BOOST_CHECK_EQUAL(before, f.dispatcher.submissions);
    bool uploadTag = false;
    dispatch.setDownloadConcurrency = [&](auto ctx, auto cmd, auto done) {
        BOOST_CHECK(cmd.target == uid && cmd.value == view.overrideValue);
        BOOST_CHECK(std::holds_alternative<UploadConcurrencyTag>(cmd.expected) == uploadTag);
        if (!uploadTag) BOOST_CHECK(std::holds_alternative<DownloadConcurrencyTag>(cmd.expected));
        return f.dispatcher.accept(ctx, cmd, std::move(done));
    };
    view.overrideValue = TransferCount::from(8).value();
    view.effective = five;
    view.tag.revision = Revision::from(2).value();
    status(f.success<Write>(put(tag("1"), set), ErrorCode::Forbidden), "403 Forbidden");
    auto result = f.success<Write>(put(tag("1"), set), view);
    check(result, "2");
    BOOST_CHECK(body(result)["override"] == 8);
    status(f.success<Write>(put(tag("1"), set), ErrorCode::PreconditionFailed), "412 Precondition Failed");
    uploadTag = true;
    status(f.success<Write>(put("\"uc" + tag("1").substr(3), set), ErrorCode::PreconditionFailed), "412 Precondition Failed");
    uploadTag = false;
    view.overrideValue.reset();
    view.effective = two;
    view.tag.revision = Revision::from(3).value();
    check(f.success<Write>(request("PUT", admin, auth + "If-Match: " + tag("2") + "\r\n", reset), view), "3");
    check(f.success<Read>(request("GET", admin), view), "3");
    auto unknown = f.success<Write>(put(tag("3"), reset), ErrorCode::CommitOutcomeUnknown);
    BOOST_CHECK(body(unknown)["error"]["code"] == "COMMIT_OUTCOME_UNKNOWN");
}

namespace {
using RevealJob = Fake::TypedJob<RevealInviteCommand, RevealedInvite>;
using InviteDeleteJob = Fake::TypedJob<DeleteInviteCommand, void>;
using DeleteBatchJob = Fake::TypedJob<DeleteInvitesBatch, BatchReply<InviteId>>;
const auto revealPath = revokePath + "/reveal";
const auto historyPath = revokePath + "/history";
const auto batchDeletePath = invitesPath + "/batch/delete";

RevealedInvite revealed() {
    return { { iid, uid, UtcTime{}, UtcTime{} + std::chrono::hours(24), InviteUseLimit::from(2).value(),
               InviteUseCount::from(1).value(), UtcTime{} + std::chrono::hours(1) },
             SecretToken::invite(inviteToken).value() };
}
Json inviteBatch(unsigned count) {
    Json items = Json::array();
    for (unsigned i = 1; i <= count; ++i) items.push_back({ { "invite_id", targetId(i) } });
    return { { "items", std::move(items) } };
}
void checkInviteHeaders(const Fixture& f, const std::string& wire, std::string_view path) {
    BOOST_REQUIRE(!f.finished.empty());
    BOOST_CHECK(f.finished.back().route == path);
    BOOST_CHECK(wire.find("x-request-id: " + f.finished.back().requestId.toString()) != std::string::npos);
    BOOST_CHECK(wire.find("cache-control: no-store") != std::string::npos);
    cleared(wire, false);
}
}  // namespace

// 登录被禁用、限流或凭据错误时保留原 Cookie 并核对挑战头。
BOOST_AUTO_TEST_CASE(loginBusinessFailuresPreserveOldCookieAndChallenge) {
    Fixture f;
    for (bool browser : { false, true }) {
        auto input = request("POST", loginPath, browser ? cookie + same : "", browser ? cookieLogin : login);
        for (auto [error, expected, code] : { std::tuple{ ErrorCode::InvalidCredentials, "401 Unauthorized", "INVALID_CREDENTIALS" },
                                              { ErrorCode::AccountDisabled, "403 Forbidden", "ACCOUNT_DISABLED" },
                                              { ErrorCode::SessionLimitReached, "409 Conflict", "SESSION_LIMIT_REACHED" },
                                              { ErrorCode::RateLimited, "429 Too Many Requests", "RATE_LIMITED" } }) {
            auto wire = f.success<LoginJob>(input, error);
            status(wire, expected);
            cleared(wire, false);
            BOOST_CHECK(body(wire)["error"]["code"] == code);
            BOOST_CHECK(body(wire)["error"]["details"] == Json::object());
            BOOST_CHECK(wire.find(token) == std::string::npos && wire.find("..password..") == std::string::npos);
            BOOST_CHECK((wire.find("www-authenticate: Bearer realm=\"anof\"") != std::string::npos) ==
                        (error == ErrorCode::InvalidCredentials));
        }
    }
    using Me = Fake::TypedJob<GetMeCommand, CurrentUserView>;
    auto wire = f.success<Me>(request("GET", "/api/v1/users/me"), ErrorCode::Unauthenticated);
    BOOST_CHECK(body(wire)["error"]["code"] == "UNAUTHENTICATED");
}

// 回看只有在成功确认后才交付邀请码，提交未知不得回显。
BOOST_AUTO_TEST_CASE(inviteHistoryOnlyRevealsConfirmedSecret) {
    Fixture f;
    f.invitesDispatcher.reveal = [&](auto ctx, auto cmd, auto done) {
        BOOST_CHECK(cmd.id == iid);
        return f.dispatcher.accept(ctx, cmd, std::move(done));
    };
    f.policy.deletion.invite = [&](auto ctx, auto cmd, auto done) {
        BOOST_CHECK(cmd.id == iid);
        return f.dispatcher.accept(ctx, cmd, std::move(done));
    };
    for (const auto& headers : { auth, cookie + same }) {
        auto input = request("POST", revealPath, headers, "{}");
        auto wire = f.success<RevealJob>(input, revealed());
        status(wire, "200 OK");
        checkInviteHeaders(f, wire, "/api/v1/admin/invites/:invite_id/reveal");
        auto json = body(wire);
        BOOST_CHECK(json.size() == 2 && json["token"] == inviteToken);
        BOOST_CHECK(json["invite"]["id"] == iid.toString() && json["invite"]["used_count"] == 1);
        BOOST_CHECK(!json["invite"]["revoked_at"].is_null() && json["invite"].size() == 7);
        for (auto [error, expected, code] : { std::tuple{ ErrorCode::Forbidden, "403 Forbidden", "FORBIDDEN" },
                                              { ErrorCode::NotFound, "404 Not Found", "NOT_FOUND" },
                                              { ErrorCode::CommitOutcomeUnknown, "500 Internal Server Error", "COMMIT_OUTCOME_UNKNOWN" } }) {
            wire = f.success<RevealJob>(input, error);
            status(wire, expected);
            BOOST_CHECK(body(wire)["error"]["code"] == code);
            BOOST_CHECK(wire.find(inviteToken) == std::string::npos && wire.find(iid.toString()) == std::string::npos);
            cleared(wire, false);
        }
        auto wrongTarget = revealed();
        wrongTarget.invite.id = InviteId::parse(uid.toString()).value();
        wire = f.success<RevealJob>(input, std::move(wrongTarget));
        status(wire, "500 Internal Server Error");
        BOOST_CHECK(wire.find(inviteToken) == std::string::npos);
        auto invalid = revealed();
        invalid.token = SecretToken::session(token).value();
        wire = f.success<RevealJob>(input, std::move(invalid));
        status(wire, "500 Internal Server Error");
        BOOST_CHECK(wire.find(token) == std::string::npos);
        input = request("DELETE", historyPath, headers);
        wire = f.success<InviteDeleteJob>(input, Result<void>{});
        checkInviteHeaders(f, wire, "/api/v1/admin/invites/:invite_id/history");
        status(wire, "204 No Content");
        status(f.success<InviteDeleteJob>(input, ErrorCode::CommitOutcomeUnknown), "500 Internal Server Error");
        status(f.success<InviteDeleteJob>(input, ErrorCode::NotFound), "404 Not Found");
        status(f.success<RevokeJob>(request("POST", revokePath + "/revoke", headers), ErrorCode::NotFound),
               "404 Not Found");
    }
}

// 非法回看和删除请求必须在投递前整项失败。
BOOST_AUTO_TEST_CASE(inviteHistoryRejectsEntireInvalidRequestBeforeDispatch) {
    Fixture f;
    for (const auto& path : { revealPath, historyPath, batchDeletePath }) {
        const auto method = path == historyPath ? "DELETE" : "POST";
        const auto data = path == historyPath ? "" : path == batchDeletePath ? inviteBatch(1).dump()
                                                                             : "{}";
        status(f.exchange(request(method, path, "", data)), "401 Unauthorized");
        status(f.exchange(request(method, path, cookie, data)), "403 Forbidden");
        status(f.exchange(request(method, path, cookie + "Origin: https://drive.example\r\n", data)), "403 Forbidden");
        status(f.exchange(request(method, path, cookie + same + auth, data)), "400 Bad Request");
        status(f.exchange(request(method, path + "?q=1", auth, data)), "400 Bad Request");
        status(f.exchange(request(method, path, auth + userCondition, data)), "400 Bad Request");
        if (path == historyPath) continue;
        status(f.exchange(request(method, path, auth + "Content-Type: text/plain\r\nContent-Length: 2\r\n") + "{}"),
               "415 Unsupported Media Type");
        status(f.exchange(request(method, path, auth, std::string(kMaxJsonBytes + 1, ' '))), "413 Content Too Large");
    }
    for (auto invalid : { "", "null", "[]", R"({"token":"x"})", "{}{}" })
        status(f.exchange(request("POST", revealPath, auth, invalid)), "400 Bad Request");
    for (auto invalid : { "{}", R"({"hidden":false})", R"({"hidden":1})", R"({"hidden":true,"hidden":true})", R"({"hidden":true,"x":1})" })
        status(f.exchange(request("DELETE", historyPath, auth, invalid)), "413 Content Too Large");
    status(f.exchange(request("POST", invitesPath + "/bad/reveal", auth, "{}")), "400 Bad Request");
    status(f.exchange(request("DELETE", invitesPath + "/bad/history", auth)), "400 Bad Request");
    auto late = inviteBatch(100);
    late["items"][99]["extra"] = 1;
    for (const auto& invalid : std::vector<std::string>{
             inviteBatch(0).dump(), inviteBatch(101).dump(), late.dump(),
             R"({"items":[{"invite_id":"abcdef00-0000-4000-8000-000000000001"},{"invite_id":"ABCDEF00-0000-4000-8000-000000000001"}]})",
             R"({"items":[{"invite_id":"abcdef00-0000-4000-8000-000000000001","invite_id":"abcdef00-0000-4000-8000-000000000002"}]})" })
        status(f.exchange(request("POST", batchDeletePath, auth, invalid)), "400 Bad Request");
    BOOST_CHECK_EQUAL(f.dispatcher.submissions, 0u);
}

// 批量删除保持逐项顺序，整批拒绝时不能伪造部分成功。
BOOST_AUTO_TEST_CASE(batchDeleteOrderedOutcomesAndWholeBatchDenial) {
    Fixture f;
    auto data = inviteBatch(100).dump();
    data.resize(kMaxJsonBytes, ' ');
    BatchReply<InviteId> reply;
    for (unsigned i = 1; i <= 100; ++i) reply.push_back({ InviteId::parse(targetId(i)).value(), {} });
    reply[0].outcome = BatchRejected{ ErrorCode::Forbidden };
    reply[1].outcome = BatchRejected{ ErrorCode::NotFound };
    reply[98].outcome = BatchCommitUnknown{};
    reply[99].outcome = BatchUnexecuted{ BatchStop::CommitUnknown };
    auto input = request("POST", batchDeletePath, cookie + same, data);
    auto wire = f.success<DeleteBatchJob>(input, reply);
    status(wire, "200 OK");
    checkInviteHeaders(f, wire, batchDeletePath);
    BOOST_CHECK(wire.find(inviteToken) == std::string::npos && body(wire).dump().size() <= kMaxJsonBytes);
    auto items = body(wire)["items"];
    BOOST_REQUIRE_EQUAL(items.size(), 100u);
    for (unsigned i = 0; i < 100; ++i) BOOST_CHECK(items[i]["id"] == targetId(i + 1));
    BOOST_CHECK(items[0]["outcome"] == "REJECTED" && items[0]["code"] == "FORBIDDEN");
    BOOST_CHECK(items[1]["outcome"] == "REJECTED" && items[1]["code"] == "NOT_FOUND");
    BOOST_CHECK(items[2].size() == 2 && items[2]["outcome"] == "SUCCEEDED");
    BOOST_CHECK(items[98]["outcome"] == "UNKNOWN" && items[98]["code"] == "COMMIT_OUTCOME_UNKNOWN");
    BOOST_CHECK(items[99]["outcome"] == "NOT_EXECUTED" && items[99]["code"] == "COMMIT_OUTCOME_UNKNOWN");
    auto one = request("POST", batchDeletePath, auth, inviteBatch(1).dump());
    status(f.success<DeleteBatchJob>(one, ErrorCode::Forbidden), "403 Forbidden");
    std::swap(reply[0], reply[1]);
    status(f.success<DeleteBatchJob>(input, reply), "500 Internal Server Error");
}

// 超时、断连或停机后交回邀请码，只清理结果不再发送。
BOOST_AUTO_TEST_CASE(lateInviteSecretRetiresAfterTimeoutDisconnectOrShutdown) {
    enum class End { Timeout,
                     Disconnect,
                     Shutdown };
    for (auto end : { End::Timeout, End::Disconnect, End::Shutdown }) {
        Fixture f({ 1, 1, 0.12 });
        Client client(f.server.listenAddress());
        client.send(request("POST", revealPath, cookie + same, "{}"));
        f.until([&] { return !f.dispatcher.jobs.empty(); });
        auto job = f.job<RevealJob>();
        BOOST_REQUIRE(f.dispatcher.startFinal(job));
        if (end == End::Disconnect) {
            linger reset{ 1, 0 };
            BOOST_REQUIRE_EQUAL(::setsockopt(client.fd, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset)), 0);
            ::close(client.fd);
            client.fd = -1;
        }
        if (end == End::Shutdown) f.server.stop(0, [&] { f.stopped = true; });
        f.until([&] { return !f.finished.empty(); });
        if (end == End::Timeout) BOOST_CHECK(f.finished.back().reason == HttpCancelReason::ResponseTimeout);
        if (end != End::Disconnect) f.until([&] { client.read(); return client.eof; });
        job->result.emplace(revealed());
        f.dispatcher.release(job);
        f.until([&] { return f.dispatcher.deliveries == 1; });
        BOOST_CHECK(!job->result && !job->command && !job->cancelled);
        BOOST_CHECK_EQUAL(f.finished.size(), 1u);
        BOOST_CHECK_EQUAL(f.dispatcher.submissions, 1u);
        BOOST_CHECK(client.bytes.find(inviteToken) == std::string::npos);
        BOOST_CHECK(f.finished.back().route == "/api/v1/admin/invites/:invite_id/reveal");
    }
}

// 运行中的批量删除必须收到停止信号，不能只取消队列句柄。
BOOST_AUTO_TEST_CASE(deleteBatchCancellationNotifiesRunningCommand) {
    Fixture f({ 1, 1, 0.1 });
    Client client(f.server.listenAddress());
    client.send(request("POST", batchDeletePath, auth, inviteBatch(2).dump()));
    f.until([&] { return !f.dispatcher.jobs.empty(); });
    auto job = f.job<DeleteBatchJob>();
    BOOST_REQUIRE(f.dispatcher.startFinal(job));
    auto stop = job->command->stop;
    BOOST_CHECK(!stop.requested());
    ::shutdown(client.fd, SHUT_RDWR);
    f.until([&] { return stop.requested() && !f.finished.empty(); });
    job->result.emplace(BatchReply<InviteId>{
        { InviteId::parse(targetId(1)).value(), {} },
        { InviteId::parse(targetId(2)).value(), BatchUnexecuted{ BatchStop::ServiceUnavailable } } });
    f.dispatcher.release(job);
    f.until([&] { return f.dispatcher.deliveries == 1; });
    BOOST_CHECK_EQUAL(f.finished.size(), 1u);
    BOOST_CHECK_EQUAL(f.dispatcher.submissions, 1u);
}

namespace {
using DefaultsRead = Fake::TypedJob<GetQuotaDefaults, QuotaDefaultsView>;
using DefaultsWrite = Fake::TypedJob<SetQuotaDefaults, QuotaDefaultsView>;
const std::string quotaPath = "/api/v1/admin/quota-defaults";
const std::string limitsPath = "/api/v1/admin/overview";
const std::string defaultsBody =
    R"({"private":{"bytes":"0","nodes":"1"},"contribution":{"bytes":"9223372036854775807","nodes":"9223372036854775807"}})";
const std::string qd = "\"qd." + instanceId.toString() + ".7\"";
const std::string matchDefaults = "If-Match: \t" + qd + " \t\r\n";
QuotaDefaultsView defaultsView(std::int64_t revision) {
    return { { instanceId, Revision::from(revision).value() },
             QuotaDefaults::from({ ByteCount{}, NodeCount::from(1).value() },
                                 { ByteCount::from(INT64_MAX).value(), NodeCount::from(INT64_MAX).value() })
                 .value() };
}
void resourceError(const std::string& wire, const char* expected, const char* code) {
    status(wire, expected);
    cleared(wire, false);
    BOOST_CHECK(wire.find("etag:") == std::string::npos);
    BOOST_CHECK(wire.find("cache-control: no-store\r\n") != std::string::npos);
    BOOST_CHECK(wire.find("test-token") == std::string::npos);
    BOOST_CHECK(wire.find(instanceId.toString()) == std::string::npos);
    const auto error = body(wire).at("error");
    BOOST_CHECK(error.at("code") == code);
    BOOST_CHECK(error.at("details") == Json::object());
    BOOST_CHECK(wire.find("x-request-id: " + error.at("request_id").get<std::string>() + "\r\n") != std::string::npos);
}
}  // namespace

// 同值和变化的成功回执都使用任务返回的配额与标签。
BOOST_AUTO_TEST_CASE(adminQuotaDefaultsUseTheReturnedSnapshot) {
    Fixture f;
    for (const auto& headers : { auth, cookie + same }) {
        auto wire = f.success<DefaultsRead>(request("GET", quotaPath, headers + "If-None-Match: " + qd + "\r\n"), defaultsView(7));
        status(wire, "200 OK");
        BOOST_CHECK(body(wire) == Json::parse(defaultsBody));
        BOOST_CHECK(wire.find("etag: " + qd + "\r\n") != std::string::npos);
        BOOST_CHECK(f.finished.back().route == quotaPath);
        cleared(wire, false);
        auto data = defaultsBody;
        data.resize(kMaxJsonBytes, ' ');
        const auto index = f.dispatcher.jobs.size();
        Client client(f.server.listenAddress());
        client.send(request("PUT", quotaPath, headers + matchDefaults, data));
        f.until([&] { return f.dispatcher.jobs.size() > index; });
        auto job = f.job<DefaultsWrite>(index);
        BOOST_CHECK(job->command->expected == defaultsView(7).tag);
        BOOST_CHECK(job->command->value == defaultsView(7).value);
        BOOST_CHECK(job->context.credential.mode == (headers == auth ? CredentialMode::Bearer : CredentialMode::Cookie));
        const auto revision = headers == auth ? 8 : 7;
        job->result.emplace(defaultsView(revision));
        f.dispatcher.release(job);
        f.until([&] { client.read(); return client.eof; });
        status(client.bytes, "200 OK");
        BOOST_CHECK(body(client.bytes) == Json::parse(defaultsBody));
        BOOST_CHECK(client.bytes.find("etag: \"qd." + instanceId.toString() + "." + std::to_string(revision) +
                                      "\"\r\n") != std::string::npos);
        BOOST_CHECK(client.bytes.find("cache-control: no-store\r\n") != std::string::npos);
        cleared(client.bytes, false);
    }
}

// 使用具名端口交付一次概况快照，保持完成通知晚于提交。
std::string overviewRequest(Fixture& f, const std::string& headers, Result<AdminOverview> result) {
    Client c(f.server.listenAddress());
    c.send(request("GET", limitsPath, headers));
    f.until([&] { return f.policy.overview.full.start(); });
    BOOST_REQUIRE(f.policy.overview.full.finish(std::move(result)));
    f.until([&] {
        c.read();
        return c.eof;
    });
    return c.bytes;
}
// 直接使用领域默认值时，概况应分别返回实例、账户与匿名下载上限。
BOOST_AUTO_TEST_CASE(adminOverviewDownloadDefaults) {
    Fixture f;
    auto wire = overviewRequest(f, auth, anof::testing::OverviewDispatcherFixture::sample());
    status(wire, "200 OK");
    const auto limits = body(wire)["transfer_limits"];
    BOOST_CHECK(limits["max_concurrent_downloads_total"] == 8);
    BOOST_CHECK(limits["default_concurrent_downloads"] == 4);
    BOOST_CHECK(limits["max_concurrent_anonymous_downloads"] == 3);
}
// 概况保留十三项原有整数和两项匿名限制。
BOOST_AUTO_TEST_CASE(adminOverviewPreservesTransferLimits) {
    TransferPolicySettings config;
    config.totalRates = { TransferRate{}, TransferRate::from(1048576).value() };
    config.instanceMax = TransferCount::from(1).value();
    config.instanceDownloads = TransferCount::from(2).value();
    config.defaultUploads = TransferCount::from(16).value();
    config.downloadsPerUser = TransferCount::from(15).value();
    UploadSettings uploads;
    uploads.capacity = { UserActiveLimit::from(100000).value(), InstanceActiveLimit{},
                         UploadRecordLimit::from(123).value(), UploadRecordLimit::from(2147483647).value() };
    uploads.time = { UploadDays::from(3).value(), UploadDays::from(3650).value(), UploadDays::from(9).value() };
    const auto limits = InstanceTransferLimits::from(config, uploads).value();
    const Json expected = { { "max_upload_rate_kib_s_total", 0 },
                            { "max_download_rate_kib_s_total", 1048576 },
                            { "max_concurrent_uploads_total", 1 },
                            { "max_concurrent_downloads_total", 2 },
                            { "default_concurrent_uploads", 16 },
                            { "default_concurrent_downloads", 15 },
                            { "max_active_uploads_per_user", 100000 },
                            { "max_active_uploads_total", 0 },
                            { "max_upload_records_per_user", 123 },
                            { "max_upload_records_total", 2147483647 },
                            { "upload_idle_timeout_days", 3 },
                            { "upload_max_lifetime_days", 3650 },
                            { "upload_history_retention_days", 9 },
                            { "max_concurrent_anonymous_downloads", 3 },
                            { "max_anonymous_download_rate_kib_s", 1024 } };
    for (const auto& headers : { auth, cookie }) {
        Fixture sample;
        auto overview = anof::testing::OverviewDispatcherFixture::sample();
        overview.transferLimits = limits;
        auto wire = overviewRequest(sample, headers, overview);
        status(wire, "200 OK");
        auto payload = body(wire);
        BOOST_CHECK_EQUAL(payload.size(), 9u);
        BOOST_CHECK_EQUAL(payload["sharing_limits"].size(), 6u);
        BOOST_CHECK(payload["storage"]["disk_status"] == "UNAVAILABLE");
        const auto json = payload["transfer_limits"];
        BOOST_CHECK(json == expected);
        for (const auto& field : json) BOOST_CHECK(field.is_number_integer());
        BOOST_CHECK(wire.find("etag:") == std::string::npos);
        BOOST_CHECK(wire.find("cache-control: no-store\r\n") != std::string::npos);
        BOOST_CHECK(sample.finished.back().route == limitsPath);
        cleared(wire, false);
    }
}

// 管理员资源在来源、条件或两层额度解析失败时不得入队。
BOOST_AUTO_TEST_CASE(adminResourcesRejectInvalidRequestsBeforeDispatch) {
    Fixture f;
    for (const auto& path : { quotaPath, limitsPath }) {
        status(f.exchange(request("GET", path, "")), "401 Unauthorized");
        status(f.exchange(request("GET", path, auth + cookie)), "400 Bad Request");
        status(f.exchange(request("GET", path, cookie + "Origin: https://evil.example\r\n")), "403 Forbidden");
        status(f.exchange(request("GET", path, auth + "X-Forwarded-Proto: https\r\n")), "400 Bad Request");
        status(f.exchange(request("GET", path + "?key=secret")), "400 Bad Request");
        status(f.exchange(request("GET", path, auth, "{}")), "413 Content Too Large");
        auto badHost = request("GET", path);
        badHost.replace(badHost.find("drive.example"), 13, "evil.example");
        status(f.exchange(badHost), "403 Forbidden");
    }
    status(f.exchange(request("PUT", limitsPath, auth, "{}")), "405 Method Not Allowed");
    status(f.exchange(request("POST", quotaPath, auth, "{}")), "405 Method Not Allowed");
    for (const auto& headers : { cookie, auth + "X-ANOF-Request: 1\r\n", cookie + "Origin: https://drive.example\r\n" })
        status(f.exchange(request("PUT", quotaPath, headers + matchDefaults, defaultsBody)), "403 Forbidden");
    status(f.exchange(request("PUT", quotaPath + "?x=1", auth + "Content-Encoding: gzip\r\n", "{}")), "400 Bad Request");
    status(f.exchange(request("PUT", quotaPath, auth + "Content-Encoding: gzip\r\n", "{}")), "415 Unsupported Media Type");
    status(f.exchange(request("PUT", quotaPath, auth, "{}")), "428 Precondition Required");
    status(f.exchange(request("PUT", quotaPath, auth + matchDefaults + matchDefaults, defaultsBody)), "400 Bad Request");
    for (const auto& tag : std::vector<std::string>{
             "*", "W/" + qd, qd + ", " + qd, qd.substr(1, qd.size() - 2), "\"rd." + instanceId.toString() + ".7\"",
             "\"qd.00000000-0000-0000-0000-000000000000.1\"", "\"qd.A0000000-0000-4000-8000-000000000001.1\"",
             "\"qd." + instanceId.toString() + ".0\"", "\"qd." + instanceId.toString() + ".07\"",
             "\"qd." + instanceId.toString() + ".9223372036854775808\"" })
        status(f.exchange(request("PUT", quotaPath, auth + "If-Match: " + tag + "\r\n", defaultsBody)), "400 Bad Request");
    auto put = [&](const std::string& data) { return f.exchange(request("PUT", quotaPath, auth + matchDefaults, data)); };
    status(put(std::string(kMaxJsonBytes + 1, ' ')), "413 Content Too Large");
    for (auto invalid : { "0", "false", "null", "[]", "\"-1\"", "\"+1\"", "\" 1\"", "\"01\"", "\"1.0\"", "\"1e1\"",
                          "\"9223372036854775808\"", "\"\\ud800\"" }) {
        auto data = defaultsBody;
        data.replace(data.find("\"0\""), 3, invalid);
        status(put(data), "400 Bad Request");
    }
    for (auto invalid : { "{}", R"({"private":{"bytes":"0","nodes":"1"}})", R"({"private":{},"contribution":{"bytes":"0","nodes":"1"}})" })
        status(put(invalid), "400 Bad Request");
    for (auto field : { "private", "contribution" }) {
        auto data = Json::parse(defaultsBody);
        data[field]["nodes"] = "0";
        status(put(data.dump()), "400 Bad Request");
    }
    for (auto prefix : { R"("extra":{},)", R"("priv\u0061te":{"bytes":"2","nodes":"1"},)" })
        status(put("{" + std::string(prefix) + defaultsBody.substr(1)), "400 Bad Request");
    auto duplicate = defaultsBody;
    duplicate.insert(duplicate.find("\"bytes\""), R"("byt\u0065s":"2",)");
    status(put(duplicate), "400 Bad Request");
    status(put(defaultsBody + "{}"), "400 Bad Request");
    status(f.exchange(request("PUT", quotaPath, auth + cookie + same + matchDefaults, defaultsBody)), "400 Bad Request");
    status(f.exchange(request("PUT", quotaPath, auth + "Content-Type: text/plain\r\n" + matchDefaults)), "415 Unsupported Media Type");
    status(put(defaultsBody + '\0'), "400 Bad Request");
    f.ready = false;
    resourceError(f.exchange(request("GET", limitsPath)), "503 Service Unavailable", "TEMPORARILY_UNAVAILABLE");
    BOOST_CHECK_EQUAL(f.dispatcher.submissions, 0u);
}

// 合法的异实例条件仍交给应用，失败不泄露版本也不重试写入。
BOOST_AUTO_TEST_CASE(adminResourceFailuresNeverExposeTheCurrentTagOrRetry) {
    Fixture f;
    const auto foreign = "If-Match: \"qd." + uid.toString() + ".9223372036854775807\"\r\n";
    const auto input = request("PUT", quotaPath, cookie + same + foreign, defaultsBody);
    resourceError(f.success<DefaultsRead>(request("GET", quotaPath), ErrorCode::Forbidden), "403 Forbidden", "FORBIDDEN");
    resourceError(overviewRequest(f, auth, ErrorCode::Forbidden), "403 Forbidden", "FORBIDDEN");
    for (auto [error, expected, code] : std::vector<std::tuple<ErrorCode, const char*, const char*>>{
             { ErrorCode::Unauthenticated, "401 Unauthorized", "UNAUTHENTICATED" },
             { ErrorCode::Forbidden, "403 Forbidden", "FORBIDDEN" },
             { ErrorCode::PreconditionFailed, "412 Precondition Failed", "PRECONDITION_FAILED" },
             { ErrorCode::StorageFull, "507 Insufficient Storage", "STORAGE_FULL" },
             { ErrorCode::Retryable, "503 Service Unavailable", "TEMPORARILY_UNAVAILABLE" },
             { ErrorCode::IntegrityError, "500 Internal Server Error", "INTERNAL_ERROR" },
             { ErrorCode::CommitOutcomeUnknown, "500 Internal Server Error", "COMMIT_OUTCOME_UNKNOWN" } }) {
        const auto before = f.dispatcher.submissions;
        resourceError(f.success<DefaultsWrite>(input, error), expected, code);
        BOOST_CHECK_EQUAL(f.dispatcher.submissions, before + 1);
    }
    for (auto error : { SubmitError::Stopping, SubmitError::QueueFull, SubmitError::InternalError }) {
        f.dispatcher.rejection = error;
        if (error == SubmitError::InternalError)
            resourceError(f.exchange(input), "500 Internal Server Error", "INTERNAL_ERROR");
        else
            resourceError(f.exchange(input), "503 Service Unavailable", "TEMPORARILY_UNAVAILABLE");
    }
    BOOST_CHECK_EQUAL(f.dispatcher.jobs.size(), f.dispatcher.deliveries);
}

// 先交付启动前取消，再注入重复成功，交换只能返回一次失败。
BOOST_AUTO_TEST_CASE(adminQuotaCancellationAndDuplicateCompletionAreTerminal) {
    Fixture f;
    Client client(f.server.listenAddress());
    client.send(request("PUT", quotaPath, auth + matchDefaults, defaultsBody));
    f.until([&] { return !f.dispatcher.jobs.empty(); });
    auto job = f.job<DefaultsWrite>();
    auto duplicate = job->completion;
    job->cancelled = true;
    f.dispatcher.release(job);
    f.loop.queueInLoop([duplicate, id = job->id] { duplicate({ id, Result<QuotaDefaultsView>(defaultsView(8)) }); });
    f.until([&] { client.read(); return client.eof; });
    resourceError(client.bytes, "503 Service Unavailable", "TEMPORARILY_UNAVAILABLE");
    BOOST_CHECK_EQUAL(f.finished.size(), 1u);
    BOOST_CHECK_EQUAL(f.dispatcher.deliveries, 1u);
}

// 最终写入开始后让交换先结束，迟到的成功只释放任务资源。
BOOST_AUTO_TEST_CASE(adminQuotaLateCommitRetiresOnce) {
    enum class End { Timeout,
                     Disconnect,
                     Shutdown };
    for (auto end : { End::Timeout, End::Disconnect, End::Shutdown }) {
        Fixture f({ 1, 1, 0.12 });
        Client client(f.server.listenAddress());
        client.send(request("PUT", quotaPath, auth + matchDefaults, defaultsBody));
        f.until([&] { return !f.dispatcher.jobs.empty(); });
        auto job = f.job<DefaultsWrite>();
        BOOST_REQUIRE(f.dispatcher.startFinal(job));
        if (end == End::Disconnect) {
            linger reset{ 1, 0 };
            BOOST_REQUIRE_EQUAL(::setsockopt(client.fd, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset)), 0);
            ::close(client.fd);
            client.fd = -1;
        }
        if (end == End::Shutdown) f.server.stop(0, [&] { f.stopped = true; });
        f.until([&] { return !f.finished.empty(); });
        if (end == End::Timeout) BOOST_CHECK(f.finished.back().reason == HttpCancelReason::ResponseTimeout);
        if (end != End::Disconnect) f.until([&] { client.read(); return client.eof; });
        job->result.emplace(defaultsView(8));
        f.dispatcher.release(job);
        f.until([&] { return f.dispatcher.deliveries == 1; });
        BOOST_CHECK(!job->result && !job->command && !job->cancelled);
        BOOST_CHECK_EQUAL(f.finished.size(), 1u);
        BOOST_CHECK_EQUAL(f.dispatcher.submissions, 1u);
        BOOST_CHECK(client.bytes.find("etag:") == std::string::npos);
    }
}

namespace {
using ShareCreateJob = Fake::TypedJob<CreateShare, ShareLink>;
using ShareListJob = Fake::TypedJob<ListShares, Page<ShareInfo, SharePosition>>;
using GrantJob = Fake::TypedJob<OpenShare, ShareExchange, VisitorContext>;
using VisitJob = Fake::TypedJob<ShareAccess, ShareVisit, VisitorContext>;
using ChildJob = Fake::TypedJob<ListSharedChildren, Page<SharedNode, ChildPosition>, VisitorContext>;
using ChangeShares = Fake::TypedJob<ShareBatch, BatchReply<ShareId>>;
const auto sampleShare = anof::testing::SharingClock{}.sample();
const std::string sharesPath = "/api/v1/shares", ownerPath = sharesPath + "/" + sampleShare.id.toString();
const std::string rootPath = "/api/v1/shared/" + sampleShare.id.toString(), accessPath = rootPath + "/access";
const std::string childrenPath = rootPath + "/nodes/" + sampleShare.node.toString() + "/children";
const std::string temporary = std::string(42, 'B') + "A";
const auto visitHeader = "X-ANOF-Share: " + temporary + "\r\n";
const auto visitCookie = "Cookie: __Secure-anof_share=" + temporary + "\r\n";
const auto grantBody = Json{ { "mode", "cookie" }, { "token", token } };
ShareVisit visit(bool member = false) {
    return { member,
             { sampleShare.node, "目录", NodeKind::Directory, {} },
             std::chrono::time_point_cast<std::chrono::microseconds>(std::chrono::system_clock::now()) +
                 std::chrono::minutes(5) };
}
ShareGrant granted() { return { visit(), VisitToken::parse(temporary).value() }; }
ShareLink linked() { return { sampleShare, ShareToken::parse(token).value() }; }
}  // namespace
// 所有者凭据仅在成功创建和回看交付，精确查找和分页不能混用。
BOOST_AUTO_TEST_CASE(shareOwnerCommandsAndBoundPages) {
    Fixture f;
    Json j{ { "client_share_id", sampleShare.clientShareId.toString() },
            { "node_id", sampleShare.node.toString() },
            { "password", "secret.pass" },
            { "expiration_days", 3 } };
    auto input = request("POST", sharesPath, cookie + same, j.dump());
    auto wire = f.success<ShareCreateJob>(input, linked());
    status(wire, "201 Created");
    BOOST_CHECK(body(wire)["token"] == token);
    BOOST_CHECK(wire.find("secret.pass") == std::string::npos);
    auto detail = body(wire)["share"];
    BOOST_CHECK(!detail.contains("owner") && detail["access_count"] == "0");
    for (auto [error, code] : { std::pair{ ErrorCode::ShareKeyConflict, "SHARE_KEY_CONFLICT" },
                                std::pair{ ErrorCode::ShareLimitReached, "SHARE_LIMIT_REACHED" } }) {
        wire = f.success<ShareCreateJob>(input, error);
        status(wire, "409 Conflict");
        BOOST_CHECK(body(wire)["error"]["code"] == code);
    }
    wire = f.success<ShareCreateJob>(input, ErrorCode::CommitOutcomeUnknown);
    BOOST_CHECK(body(wire)["error"]["code"] == "COMMIT_OUTCOME_UNKNOWN");
    using Detail = Fake::TypedJob<GetShare, ShareInfo>;
    BOOST_CHECK(body(f.success<Detail>(request("GET", ownerPath), sampleShare)) == detail);
    using Reveal = Fake::TypedJob<RevealShare, ShareLink>;
    auto reveal = request("POST", ownerPath + "/reveal", auth, "{}");
    BOOST_CHECK(body(f.success<Reveal>(reveal, linked()))["token"] == token);
    status(f.success<Reveal>(reveal, ErrorCode::NotFound), "404 Not Found");
    Page<ShareInfo, SharePosition> page{ { sampleShare }, SharePosition{ sampleShare.createdAt, sampleShare.id } };
    wire = f.success<ShareListJob>(request("GET", sharesPath + "?limit=1"), page);
    auto cursor = body(wire)["next_cursor"].get<std::string>();
    BOOST_CHECK(wire.find(token) == std::string::npos);
    page.next.reset();
    status(f.success<ShareListJob>(request("GET", sharesPath + "?cursor=" + cursor), page), "200 OK");
    auto key = sampleShare.clientShareId.toString();
    status(f.success<ShareListJob>(request("GET", sharesPath + "?client_share_id=" + key), page), "200 OK");
    auto count = f.dispatcher.submissions;
    for (auto query :
         { "?limit=2&cursor=" + cursor, "?client_share_id=" + key + "&limit=1", "?cursor=" + cursor + "x" })
        status(f.exchange(request("GET", sharesPath + query)), "400 Bad Request");
    status(f.exchange(request("GET", childrenPath + "?cursor=" + cursor, visitHeader)), "400 Bad Request");
    for (auto invalid : { "", "short" }) {
        j["password"] = invalid;
        status(f.exchange(request("POST", sharesPath, auth, j.dump())), "400 Bad Request");
    }
    j.erase("password");
    j["expiration_days"] = 3651;
    status(f.exchange(request("POST", sharesPath, auth, j.dump())), "400 Bad Request");
    status(f.exchange(request("POST", ownerPath + "/reveal", auth, j.dump())), "400 Bad Request");
    BOOST_CHECK_EQUAL(count, f.dispatcher.submissions);
    using Revoke = Fake::TypedJob<RevokeShare, void>;
    using Erase = Fake::TypedJob<DeleteShareHistory, void>;
    status(f.success<Revoke>(request("POST", ownerPath + "/revoke"), Result<void>{}), "204 No Content");
    status(f.success<Erase>(request("DELETE", ownerPath + "/history"), Result<void>{}), "204 No Content");
}
// 分享批次必须按目标顺序区分已提交、未知和未执行。
BOOST_AUTO_TEST_CASE(shareBatchesRejectDuplicatesAndPreserveUnknown) {
    Fixture f;
    Json items = Json::array();
    BatchReply<ShareId> reply;
    for (unsigned n = 1; n <= 3; ++n) {
        items.push_back({ { "share_id", targetId(n) } });
        reply.push_back({ ShareId::parse(targetId(n)).value(), {} });
    }
    reply[1].outcome = BatchCommitUnknown{};
    reply[2].outcome = BatchUnexecuted{ BatchStop::CommitUnknown };
    for (auto op : { "delete", "revoke" }) {
        auto path = sharesPath + "/batch/" + op;
        auto wire = f.success<ChangeShares>(request("POST", path, auth, Json{ { "items", items } }.dump()), reply);
        status(wire, "200 OK");
        auto rows = body(wire)["items"];
        BOOST_CHECK(rows[0]["outcome"] == "SUCCEEDED" && rows[1]["outcome"] == "UNKNOWN" &&
                    rows[2]["outcome"] == "NOT_EXECUTED");
        items.push_back(items.front());
        status(f.exchange(request("POST", path, auth, Json{ { "items", items } }.dump())), "400 Bad Request");
        items.erase(3);
    }
    BOOST_CHECK_EQUAL(f.dispatcher.submissions, 2u);
}
// 同源兑换隔离账户和分享 Cookie，后续每次访问重新提取账户身份。
BOOST_AUTO_TEST_CASE(shareAccessSeparatesCredentialsAndProtectsCookies) {
    Fixture f;
    auto input = request("POST", accessPath, same, grantBody.dump());
    auto wire = f.success<GrantJob>(input, ShareExchange{ granted() });
    status(wire, "200 OK");
    BOOST_CHECK(body(wire)["sharer_masked_name"] == "****");
    BOOST_CHECK(body(wire)["access_token"].is_null());
    BOOST_CHECK(wire.find("cache-control: no-store\r\n") != std::string::npos);
    BOOST_CHECK(wire.find("set-cookie: __Secure-anof_share=" + temporary +
                          "; Secure; HttpOnly; SameSite=Strict; Path=" + rootPath + "; Max-Age=") != std::string::npos);
    BOOST_CHECK(wire.find("__Host-anof_session") == std::string::npos && wire.find(token) == std::string::npos);
    auto data = grantBody;
    data["mode"] = "token";
    data["password"] = "secret.pass";
    wire = f.success<GrantJob>(request("POST", accessPath, visitCookie, data.dump()), ShareExchange{ granted() });
    BOOST_CHECK(body(wire)["access_token"] == temporary);
    cleared(wire, false);
    for (auto [headers, member] :
         { std::pair{ visitCookie, false }, std::pair{ visitHeader + auth, true },
           std::pair{ cookie + visitHeader, true },
           std::pair{ "Cookie: __Host-anof_session=" + token + "; __Secure-anof_share=" + temporary + "\r\n",
                      true } }) {
        auto index = f.dispatcher.jobs.size();
        wire = f.success<VisitJob>(request("GET", rootPath, headers), visit(member));
        BOOST_CHECK(bool(f.job<VisitJob>(index)->context.account) == member);
        BOOST_CHECK(body(wire)["sharer_masked_name"] == "****");
        BOOST_CHECK(body(wire)["viewer"] == (member ? "member" : "anonymous"));
        BOOST_CHECK(body(wire)["root"]["size"].is_null());
        BOOST_CHECK(wire.find(temporary) == std::string::npos);
    }
    auto count = f.dispatcher.submissions;
    status(f.exchange(request("POST", accessPath, "", grantBody.dump())), "403 Forbidden");
    status(f.exchange(request("POST", accessPath, "Origin: https://drive.example\r\n", grantBody.dump())),
           "403 Forbidden");
    status(f.exchange(request("POST", accessPath, same + visitHeader, grantBody.dump())), "400 Bad Request");
    status(f.exchange(request("POST", accessPath, same,
                              grantBody.dump().substr(0, grantBody.dump().size() - 1) + ",\"mode\":\"token\"}")),
           "400 Bad Request");
    status(f.exchange(request("POST", accessPath, same, std::string(kMaxJsonBytes + 1, ' '))), "413 Content Too Large");
    for (auto headers : { visitHeader + visitCookie, visitHeader + visitHeader, visitCookie + visitCookie,
                          visitHeader + auth + cookie })
        status(f.exchange(request("GET", rootPath, headers)), "400 Bad Request");
    status(f.exchange(request("GET", rootPath, "")), "404 Not Found");
    status(f.exchange(request("GET", rootPath, visitHeader + "Authorization: Bearer bad\r\n")), "401 Unauthorized");
    status(f.exchange(request("GET", rootPath + "?token=" + token, visitHeader)), "400 Bad Request");
    BOOST_CHECK_EQUAL(count, f.dispatcher.submissions);
}
// 浏览器原生下载只携带 Cookie。每次 HEAD 和续传都要重新核对访问资格与账户。
BOOST_AUTO_TEST_CASE(nativeDownloadForwardsBothCookiesOnEveryOpen) {
    Fixture f;
    using Open = Fake::TypedJob<OpenSharedDownload, OpenedDownload, VisitorContext>;
    auto path = rootPath + "/nodes/" + uploadParent.toString() + "/content";
    auto headers = "Cookie: __Host-anof_session=" + token + "; __Secure-anof_share=" + temporary + "\r\n";
    for (bool head : { true, false }) {
        Client client(f.server.listenAddress());
        auto index = f.dispatcher.jobs.size();
        client.send(request(head ? "HEAD" : "GET", path, headers + (head ? "" : "Range: bytes=1-\r\n")));
        f.until([&] { return f.dispatcher.jobs.size() == index + 1; });
        auto task = f.job<Open>(index);
        BOOST_REQUIRE(task->context.account && task->command);
        BOOST_CHECK(task->command->metadataOnly == head && task->command->node == uploadParent);
        BOOST_CHECK(task->command->access.id == sampleShare.id && task->command->access.token.view() == temporary);
        task->result.emplace(ErrorCode::NotFound);
        f.dispatcher.release(task);
        f.until([&] { client.read(); return client.eof; });
        status(client.bytes, "404 Not Found");
        cleared(client.bytes, false);
        BOOST_CHECK(client.bytes.find(temporary) == std::string::npos);
    }
    BOOST_CHECK(f.policy.shares.downloads.empty());
}
// 访问资格限额与账户会话冲突使用不同状态码，所有失败均不交付令牌。
BOOST_AUTO_TEST_CASE(shareAccessFailureDoesNotIssueCookieOrRetry) {
    Fixture f;
    auto input = request("POST", accessPath, cookie + same, grantBody.dump());
    auto challenge = f.success<GrantJob>(input, ShareExchange{ SharePasswordChallenge{ MaskedSharerName{ DisplayName::parse("测姓名").value() } } });
    status(challenge, "403 Forbidden");
    cleared(challenge, false);
    auto error = body(challenge)["error"];
    BOOST_CHECK(error["code"] == "SHARE_PASSWORD_REQUIRED");
    BOOST_CHECK(error["details"] == Json({ { "sharer_masked_name", "测***" } }));
    BOOST_CHECK(challenge.find("姓名") == std::string::npos && challenge.find("access_token") == std::string::npos && challenge.find("root") == std::string::npos);
    for (auto [e, s, c] : { std::tuple{ ErrorCode::SharePasswordInvalid, "403 Forbidden", "SHARE_PASSWORD_INVALID" },
                            { ErrorCode::SessionLimitReached, "429 Too Many Requests", "SESSION_LIMIT_REACHED" },
                            { ErrorCode::NotFound, "404 Not Found", "NOT_FOUND" },
                            { ErrorCode::Unauthenticated, "401 Unauthorized", "UNAUTHENTICATED" } }) {
        auto wire = f.success<GrantJob>(input, e);
        status(wire, s);
        cleared(wire, false);
        BOOST_CHECK(body(wire)["error"]["code"] == c);
        BOOST_CHECK(wire.find("sharer_masked_name") == std::string::npos);
        BOOST_CHECK(wire.find(token) == std::string::npos);
    }
    f.dispatcher.rejection = SubmitError::RateLimited;
    auto wire = f.exchange(input);
    status(wire, "429 Too Many Requests");
    BOOST_CHECK(body(wire)["error"]["code"] == "RATE_LIMITED");
    BOOST_CHECK_EQUAL(f.dispatcher.submissions, 6u);
}
// 子项游标绑定分享、父目录和页大小，签名通过也不能跨范围复用。
BOOST_AUTO_TEST_CASE(sharedChildPageRejectsCrossScope) {
    Fixture f;
    Page<SharedNode, ChildPosition> page{ { { uploadParent, "a", NodeKind::File, FileLength::from(7).value() } },
                                          ChildPosition{ "a", uploadParent } };
    auto wire = f.success<ChildJob>(request("GET", childrenPath + "?limit=1", visitHeader), page);
    auto j = body(wire);
    BOOST_CHECK(j["items"][0]["size"] == "7");
    auto suffix = "?cursor=" + j["next_cursor"].get<std::string>();
    page.next.reset();
    status(f.success<ChildJob>(request("GET", childrenPath + suffix, visitHeader), page), "200 OK");
    for (auto path : { rootPath + "/nodes/" + uploadParent.toString() + "/children",
                       "/api/v1/shared/" + uid.toString() + "/nodes/" + sampleShare.node.toString() + "/children",
                       childrenPath + "?limit=2&cursor=" + j["next_cursor"].get<std::string>() })
        status(f.exchange(request("GET", path + (path.find('?') == std::string::npos ? suffix : ""), visitHeader)),
               "400 Bad Request");
    BOOST_CHECK_EQUAL(f.dispatcher.submissions, 2u);
}
// 轻量请求只进入占用端口，不读取完整概况或生成条件标签。
BOOST_AUTO_TEST_CASE(runtimeRefreshIsIndependent) {
    Fixture f;
    Client c(f.server.listenAddress());
    c.send(request("GET", "/api/v1/admin/runtime"));
    f.until([&] { return f.policy.overview.usage.start(); });
    BOOST_REQUIRE(f.policy.overview.usage.finish(RuntimeUsage{ 1, 3, 2, UtcTime{} }));
    f.until([&] {
        c.read();
        return c.eof;
    });
    auto j = body(c.bytes);
    BOOST_CHECK(j.size() == 4 && j["anonymous_downloads"] == 2 && j["concurrent_downloads"] == 3);
    BOOST_CHECK(c.bytes.find("etag:") == std::string::npos && !f.policy.overview.full.start());
}
// 退场入口不会投递，匿名混合凭据和无正文操作的尾部字段必须提前拒绝。
BOOST_AUTO_TEST_CASE(retiredRoutesAndBodylessBoundaries) {
    Fixture f;
    for (const auto& input : { request("GET", "/api/v1/admin/transfer-limits"), request("DELETE", revokePath),
                               request("POST", invitesPath + "/batch/hide", auth, "{}") })
        status(f.exchange(input), "404 Not Found");
    status(f.exchange(request("PUT", historyPath, auth, "{}")), "405 Method Not Allowed");
    status(f.exchange(request("POST", loginPath, auth + cookie, login)), "400 Bad Request");
    status(f.exchange(request("POST", registerPath, auth + cookie, registration)), "400 Bad Request");
    status(f.exchange(request("DELETE", historyPath, auth + "Content-Length: 1\r\n")), "413 Content Too Large");
    for (auto headers : { "Trailer: X-Test\r\n", "Transfer-Encoding: chunked\r\nTrailer: X-Test\r\n" })
        status(f.exchange(request("DELETE", historyPath, auth + headers)), "400 Bad Request");
    BOOST_CHECK_EQUAL(f.dispatcher.submissions, 0u);
}

namespace {
using SaveJob = Fake::TypedJob<SaveSharedNodes, SaveSharedNodesReply>;
const std::string savePath = rootPath + "/save";
const std::string dualCookies = "Cookie: __Host-anof_session=" + token +
                                "; __Secure-anof_share=" + temporary + "\r\n";
Json saveBody(unsigned count) {
    Json rows = Json::array();
    for (unsigned n = 1; n <= count; ++n)
        rows.push_back({ { "node_id", targetId(n) } });
    return Json{ { "parent_id", targetId(500) }, { "items", rows } };
}
NodeId savedNode(unsigned n) { return NodeId::parse(targetId(n)).value(); }
}  // namespace

// 每次访问使用当前快照的来源，只有明确的密码挑战能在错误中携带提示。
BOOST_AUTO_TEST_CASE(shareSourceIsReadFromEachAuthorizedResult) {
    Fixture f;
    auto grant = granted();
    grant.visit.sharerMaskedName =
        MaskedSharerName(DisplayName::parse("😀姓名").value());
    auto wire =
        f.success<GrantJob>(request("POST", accessPath, same, grantBody.dump()),
                            ShareExchange{ std::move(grant) });
    BOOST_CHECK(body(wire)["sharer_masked_name"] == "😀***");
    BOOST_CHECK(wire.find("姓名") == std::string::npos);
    auto current = visit(true);
    current.sharerMaskedName =
        MaskedSharerName(DisplayName::parse("新名称").value());
    wire = f.success<VisitJob>(request("GET", rootPath, dualCookies), current);
    BOOST_CHECK(body(wire)["sharer_masked_name"] == "新***");
    BOOST_CHECK(wire.find("cache-control: no-store") != std::string::npos &&
                wire.find("名称") == std::string::npos);
    wire = f.success<VisitJob>(request("GET", rootPath, dualCookies),
                               ErrorCode::NotFound);
    status(wire, "404 Not Found");
    BOOST_CHECK(wire.find("sharer_masked_name") == std::string::npos);
}

// 保存始终携带两份独立凭据，逐项回执不把源 ID 当作副本 ID。
BOOST_AUTO_TEST_CASE(saveCredentialPairsAndOrderedReceipts) {
    Fixture f;
    SaveSharedNodesReply reply{
        { savedNode(1), savedNode(501) },
        { savedNode(2), BatchRejected{ ErrorCode::NameConflict } },
        { savedNode(3), BatchCommitUnknown{} },
        { savedNode(4), BatchUnexecuted{ BatchStop::CommitUnknown } }
    };
    for (auto [headers, mode] :
         { std::pair{ auth + visitHeader, CredentialMode::Bearer },
           { auth + visitCookie + same, CredentialMode::Bearer },
           { cookie + visitHeader + same, CredentialMode::Cookie },
           { dualCookies + same, CredentialMode::Cookie } }) {
        auto index = f.dispatcher.jobs.size();
        auto wire = f.success<SaveJob>(
            request("POST", savePath, headers, saveBody(4).dump()), reply);
        status(wire, "200 OK");
        cleared(wire, false);
        BOOST_CHECK(f.job<SaveJob>(index)->context.credential.mode == mode);
        auto rows = body(wire)["items"];
        BOOST_REQUIRE_EQUAL(rows.size(), 4u);
        for (unsigned n = 0; n < 4; ++n)
            BOOST_CHECK(rows[n]["id"] == targetId(n + 1));
        BOOST_CHECK(rows[0]["result_node_id"] == targetId(501) &&
                    rows[0]["outcome"] == "SUCCEEDED" &&
                    !rows[0].contains("node_id"));
        BOOST_CHECK(rows[1]["code"] == "NAME_CONFLICT" &&
                    rows[1]["outcome"] == "REJECTED" &&
                    !rows[1].contains("result_node_id"));
        BOOST_CHECK(rows[2]["outcome"] == "UNKNOWN" &&
                    rows[2]["code"] == "COMMIT_OUTCOME_UNKNOWN");
        BOOST_CHECK(rows[3]["outcome"] == "NOT_EXECUTED" &&
                    rows[3]["code"] == "COMMIT_OUTCOME_UNKNOWN");
        BOOST_CHECK(wire.find(temporary) == std::string::npos &&
                    wire.find("sharer_masked_name") == std::string::npos);
        BOOST_CHECK(f.finished.back().route == "/api/v1/shared/:share_id/save");
    }
    BOOST_CHECK_EQUAL(f.dispatcher.submissions, 4u);
    auto input =
        request("POST", savePath, auth + visitHeader, saveBody(4).dump());
    std::swap(reply[0], reply[1]);
    status(f.success<SaveJob>(input, reply), "500 Internal Server Error");
    reply.pop_back();
    status(f.success<SaveJob>(input, reply), "500 Internal Server Error");
}

// 账户为 Bearer 时分享 Cookie 仍受保护。格式错误或凭据不全不能启动整批预检。
BOOST_AUTO_TEST_CASE(saveRejectsUnsafeOrInvalidRequestsBeforeDispatch) {
    Fixture f;
    auto valid = saveBody(1);
    auto reject = [&](std::string headers, std::string data, std::string expected,
                      std::string query = "") {
        auto wire = f.exchange(request("POST", savePath + query, headers, data));
        status(wire, expected.c_str());
        cleared(wire, false);
        BOOST_CHECK(wire.find(temporary) == std::string::npos);
    };
    auto pair = auth + visitHeader;
    for (auto headers :
         { auth + visitCookie, cookie + visitHeader, dualCookies,
           auth + visitCookie + "Origin: https://drive.example\r\n" })
        reject(headers, valid.dump(), "403 Forbidden");
    for (auto headers : { pair + visitCookie + same, pair + cookie + same,
                          pair + visitHeader, pair + userCondition })
        reject(headers, valid.dump(), "400 Bad Request");
    reject(visitHeader, valid.dump(), "401 Unauthorized");
    reject(auth, valid.dump(), "404 Not Found");
    reject(auth + "X-ANOF-Share: bad\r\n", valid.dump(), "404 Not Found");
    reject(pair, valid.dump(), "400 Bad Request", "?token=bad");
    reject(pair, std::string(kMaxJsonBytes + 1, 'x'), "413 Content Too Large");
    auto duplicate = saveBody(2);
    duplicate["items"][1] = duplicate["items"][0];
    auto extra = valid;
    extra["items"][0]["if_match"] = "*";
    auto upper = valid;
    upper["items"][0]["node_id"] = "A0000000-0000-4000-8000-000000000001";
    auto nil = valid;
    nil["parent_id"] = "00000000-0000-0000-0000-000000000000";
    auto secret = valid;
    secret["password"] = "bad-input";
    for (auto data :
         { saveBody(0), saveBody(101), duplicate, extra, upper, nil, secret })
        reject(pair, data.dump(), "400 Bad Request");
    reject(pair, "{\"items\":[]," + valid.dump().substr(1), "400 Bad Request");
    BOOST_CHECK_EQUAL(f.dispatcher.submissions, 0u);
}

// 预检错误不产生逐项结果，不泄露来源或令牌。
BOOST_AUTO_TEST_CASE(savePreflightFailureCodes) {
    Fixture f;
    for (auto [err, expected, code] :
         { std::tuple{ ErrorCode::NotFound, "404 Not Found", "NOT_FOUND" },
           { ErrorCode::Unauthenticated, "401 Unauthorized", "UNAUTHENTICATED" },
           { ErrorCode::Forbidden, "403 Forbidden", "FORBIDDEN" },
           { ErrorCode::TreeLimitExceeded, "409 Conflict", "TREE_LIMIT_EXCEEDED" },
           { ErrorCode::DirectoryCycle, "409 Conflict", "DIRECTORY_CYCLE" },
           { ErrorCode::ParentNotDirectory, "409 Conflict", "PARENT_NOT_DIRECTORY" },
           { ErrorCode::IntegrityError, "500 Internal Server Error",
             "INTEGRITY_ERROR" },
           { ErrorCode::StorageFull, "507 Insufficient Storage", "STORAGE_FULL" },
           { ErrorCode::Retryable, "503 Service Unavailable",
             "TEMPORARILY_UNAVAILABLE" } }) {
        auto wire = f.success<SaveJob>(
            request("POST", savePath, dualCookies + same, saveBody(1).dump()), err);
        status(wire, expected);
        cleared(wire, false);
        auto j = body(wire);
        BOOST_CHECK(!j.contains("items") && j["error"]["code"] == code &&
                    j["error"]["details"].empty());
    }
}

// 100 项只投递一次，断连后停止新项，迟到完成不重放。
BOOST_AUTO_TEST_CASE(saveBoundedBatchRetiresAfterDisconnect) {
    // 收体结束后框架暂停读事件，静默等待任务时由响应期限保证停止信号最终送达。
    Fixture f({ 1, 1, 0.12 });
    Client c(f.server.listenAddress());
    c.send(request("POST", savePath, auth + visitHeader, saveBody(100).dump()));
    f.until([&] { return !f.dispatcher.jobs.empty(); });
    auto job = f.job<SaveJob>();
    BOOST_REQUIRE(f.dispatcher.startFinal(job));
    auto& cmd = *job->command;
    BOOST_CHECK(cmd.access.id == sampleShare.id &&
                cmd.access.token.view() == temporary);
    BOOST_CHECK(cmd.parent == savedNode(500));
    BOOST_REQUIRE_EQUAL(cmd.targets.items().size(), 100u);
    BOOST_CHECK(cmd.targets.items().back().id == savedNode(100));
    auto stop = cmd.stop;
    linger reset{ 1, 0 };
    BOOST_REQUIRE_EQUAL(::setsockopt(c.fd, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset)), 0);
    ::close(c.fd);
    c.fd = -1;
    f.until([&] { return stop.requested() && f.finished.size() == 1; });
    job->result.emplace(ErrorCode::Retryable);
    f.dispatcher.release(job);
    f.until([&] { return f.dispatcher.deliveries == 1; });
    BOOST_CHECK_EQUAL(f.finished.size(), 1u);
    BOOST_CHECK_EQUAL(f.dispatcher.submissions, 1u);
}

// 原生媒体请求无需自定义头，拒绝后不披露类型、摘要和长度。
BOOST_AUTO_TEST_CASE(nativePreviewUsesCookieOnlyAndKeepsScope) {
    Fixture f;
    using Open =
        Fake::TypedJob<OpenSharedDownload, OpenedDownload, VisitorContext>;
    auto path = rootPath + "/nodes/" + uploadParent.toString() + "/preview";
    for (bool head : { true, false }) {
        auto index = f.dispatcher.jobs.size();
        auto wire = f.success<Open>(
            request(head ? "HEAD" : "GET", path, head ? visitCookie : dualCookies),
            ErrorCode::NotFound);
        status(wire, "404 Not Found");
        cleared(wire, false);
        BOOST_CHECK(bool(f.job<Open>(index)->context.account) == !head);
        for (auto field : { "etag:", "content-range:", "content-disposition:",
                            "accept-ranges:", "video/" })
            BOOST_CHECK(wire.find(field) == std::string::npos);
    }
    status(f.exchange(request("GET", path, visitHeader + visitCookie)),
           "400 Bad Request");
    status(f.exchange(request("GET", path + "?token=bad", visitHeader)),
           "400 Bad Request");
    status(f.exchange(request("GET", path, "")), "404 Not Found");
    BOOST_CHECK_EQUAL(f.dispatcher.submissions, 2u);
    BOOST_CHECK(f.policy.shares.downloads.empty());
}

// 即使凭据格式正确但调度替身不认识，也只返回注入的能力，不进行摘要或数据库查询。
BOOST_AUTO_TEST_CASE(serverInfoIsIndependentOfIdentity) {
    Fixture f;
    const std::string path = "/api/v1/server/info";
    const std::string bearer = "Authorization: Bearer " + std::string(42, 'B') + "A\r\n";
    const Json flags{ { "sharing", true },
                      { "share_save", true },
                      { "preview", true },
                      { "preview_utf16", false },
                      { "preview_quicktime", true },
                      { "session_management", true },
                      { "security_events", true },
                      { "admin_audit_events", true },
                      { "storage_statistics", true },
                      { "cookie_login", true } };
    const Json expected{ { "api_version", "v1" }, { "capabilities", flags } };
    for (const auto& headers : { std::string{}, cookie, bearer }) {
        auto wire = f.exchange(request("GET", path, headers));
        status(wire, "200 OK");
        BOOST_CHECK(body(wire) == expected);
        BOOST_CHECK(wire.find("cache-control: no-store") != std::string::npos);
        BOOST_CHECK(wire.find("x-request-id: " + f.finished.back().requestId.toString()) != std::string::npos);
        cleared(wire, false);
    }
    for (const auto& headers : { bearer + bearer, bearer + cookie, cookie + cookie })
        status(f.exchange(request("GET", path, headers)), "400 Bad Request");
    for (const auto& headers : { auth, std::string("Cookie: __Host-anof_session=bad\r\n") })
        status(f.exchange(request("GET", path, headers)), "401 Unauthorized");
    status(f.exchange(request("GET", path + "?user=1", "")), "400 Bad Request");
    status(f.exchange(request("GET", path, "", "{}")), "413 Content Too Large");
    f.ready = false;
    status(f.exchange(request("GET", path, "")), "503 Service Unavailable");
    BOOST_CHECK_EQUAL(f.codec.calls, 0);
    BOOST_CHECK_EQUAL(f.dispatcher.submissions, 0u);
}

namespace {
using SessionsJob = Fake::TypedJob<ListSessionsCommand, ActiveSessionList>;
using SingleSessionJob = Fake::TypedJob<RevokeSessionCommand, void>;
using OthersJob = Fake::TypedJob<RevokeOtherSessionsCommand, void>;
const std::string otherPath = loginPath + "/revoke-others";
const std::string targetPath = loginPath + "/A0000000-0000-4000-8000-000000000001";
}  // namespace

// 同一路径的 GET 使用账户认证。调低上限后仍按快照顺序交付全部会话。
BOOST_AUTO_TEST_CASE(listMixedLoginsKeepsCurrentMarker) {
    Fixture f;
    const auto first = SessionId::parse(uid.toString()).value();
    const auto second = SessionId::parse(iid.toString()).value();
    const auto end = UtcTime{} + std::chrono::hours(24);
    for (bool browser : { false, true }) {
        ActiveSessionList list{ { { first, CredentialMode::Bearer, UtcTime{}, end, !browser, f.policy.activity.desktop },
                                  { second, CredentialMode::Cookie, UtcTime{}, end, browser, f.policy.activity.unknown } },
                                ActiveSessionLimit::from(1).value() };
        auto wire = f.success<SessionsJob>(request("GET", loginPath, browser ? cookie : auth), list);
        status(wire, "200 OK");
        cleared(wire, false);
        BOOST_CHECK(wire.find("cache-control: no-store") != std::string::npos);
        BOOST_CHECK(wire.find(token) == std::string::npos);
        auto json = body(wire);
        BOOST_CHECK_EQUAL(json.size(), 2u);
        BOOST_CHECK(json["max_active_sessions"] == 1);
        BOOST_REQUIRE_EQUAL(json["items"].size(), 2u);
        for (std::size_t i = 0; i < 2; ++i) {
            const Json expected = { { "session_id", list.items[i].id.toString() },
                                    { "credential_mode", i ? "cookie" : "bearer" },
                                    { "created_at", "1970-01-01T00:00:00.000000Z" },
                                    { "expires_at", "1970-01-02T00:00:00.000000Z" },
                                    { "source_ip", i ? "2001:db8::1" : "192.0.2.1" },
                                    { "client_name", i ? Json(nullptr) : Json("Desktop") },
                                    { "platform", i ? Json(nullptr) : Json("linux") },
                                    { "current", list.items[i].current } };
            BOOST_CHECK(json["items"][i] == expected);
        }
        BOOST_CHECK(f.job<SessionsJob>(browser ? 1 : 0)->context.credential.mode ==
                    (browser ? CredentialMode::Cookie : CredentialMode::Bearer));
    }
}

// 目标归属和是否为当前登录由应用判断。不可见和重复撤销共用错误，未知提交不重放。
BOOST_AUTO_TEST_CASE(revocationKeepsCurrentCookie) {
    Fixture f;
    const auto one = request("DELETE", targetPath, cookie + same);
    const auto others = request("POST", otherPath, same + cookie + "Content-Length: 0\r\n");
    Client client(f.server.listenAddress());
    client.send(one);
    f.until([&] { return f.dispatcher.jobs.size() == 1; });
    auto job = f.job<SingleSessionJob>();
    BOOST_CHECK_EQUAL(job->command->target.toString(), "a0000000-0000-4000-8000-000000000001");
    job->result.emplace();
    f.dispatcher.release(job);
    f.until([&] { client.read(); return client.eof; });
    auto wire = client.bytes;
    status(wire, "204 No Content");
    cleared(wire, false);
    BOOST_CHECK_EQUAL(f.finished.back().route, "/api/v1/auth/sessions/:session_id");
    for (auto [error, expected, code] : {
             std::tuple{ ErrorCode::NotFound, "404 Not Found", "NOT_FOUND" },
             { ErrorCode::InvalidArgument, "400 Bad Request", "INVALID_ARGUMENT" },
             { ErrorCode::Unauthenticated, "401 Unauthorized", "UNAUTHENTICATED" },
             { ErrorCode::StorageFull, "507 Insufficient Storage", "STORAGE_FULL" },
             { ErrorCode::CommitOutcomeUnknown, "500 Internal Server Error", "COMMIT_OUTCOME_UNKNOWN" } }) {
        wire = f.success<SingleSessionJob>(one, error);
        status(wire, expected);
        BOOST_CHECK(body(wire)["error"]["code"] == code);
        cleared(wire, false);
    }
    for (const auto& input : { others, request("POST", otherPath, auth) }) {
        wire = f.success<OthersJob>(input, Result<void>{});
        status(wire, "204 No Content");
        BOOST_CHECK_EQUAL(wire.find("\r\n\r\n") + 4, wire.size());
        BOOST_CHECK(wire.find("cache-control: no-store") != std::string::npos);
        BOOST_CHECK_EQUAL(f.finished.back().route, otherPath);
        cleared(wire, false);
    }
    wire = f.success<OthersJob>(others, ErrorCode::CommitOutcomeUnknown);
    status(wire, "500 Internal Server Error");
    BOOST_CHECK(body(wire)["error"]["code"] == "COMMIT_OUTCOME_UNKNOWN");
    cleared(wire, false);
    BOOST_CHECK_EQUAL(f.dispatcher.submissions, 9u);
    f.dispatcher.rejection = SubmitError::RateLimited;
    wire = f.exchange(others);
    status(wire, "429 Too Many Requests");
    BOOST_CHECK(body(wire)["error"]["code"] == "RATE_LIMITED");
    cleared(wire, false);
    f.dispatcher.rejection = SubmitError::QueueFull;
    for (const auto& input : { one, others, request("GET", loginPath, cookie) }) {
        wire = f.exchange(input);
        status(wire, "503 Service Unavailable");
        cleared(wire, false);
    }
}

// 验证错误来源、非空正文、查询和非法目标不会进入会话调度。
BOOST_AUTO_TEST_CASE(sessionManagementRejectsBeforeSubmission) {
    Fixture f;
    for (const auto& [method, path] : { std::pair{ "GET", loginPath }, { "POST", otherPath }, { "DELETE", targetPath } }) {
        status(f.exchange(request(method, path, "")), "401 Unauthorized");
        status(f.exchange(request(method, path, auth + cookie)), "400 Bad Request");
        status(f.exchange(request(method, path + "?x=1", auth)), "400 Bad Request");
        status(f.exchange(request(method, path, auth, "{}")), "413 Content Too Large");
        status(f.exchange(request(method, path, auth + "Trailer: Foo\r\n")), "400 Bad Request");
        if (path == loginPath) continue;
        for (const auto& headers : { cookie, cookie + "Origin: https://drive.example\r\n",
                                     auth + "Origin: https://drive.example\r\n" }) {
            auto wire = f.exchange(request(method, path, headers));
            status(wire, "403 Forbidden");
            cleared(wire, false);
        }
    }
    for (auto id : { "invalid", "00000000-0000-0000-0000-000000000000" })
        status(f.exchange(request("DELETE", loginPath + "/" + id, auth)), "400 Bad Request");
    BOOST_CHECK_EQUAL(f.dispatcher.submissions, 0u);
}

// HTTP 超时不能替代撤销事务结束。迟到的提交未知也只退休任务，不重试或另发响应。
BOOST_AUTO_TEST_CASE(revokeOthersRetiresOnceAfterTimeout) {
    Fixture f({ 1, 0.1, 0.1 });
    Client client(f.server.listenAddress());
    client.send(request("POST", otherPath, cookie + same));
    f.until([&] { return f.dispatcher.jobs.size() == 1; });
    auto job = f.job<OthersJob>();
    BOOST_REQUIRE(f.dispatcher.startFinal(job));
    f.until([&] { client.read(); return client.eof; });
    BOOST_CHECK(!job->cancelled);
    cleared(client.bytes, false);
    auto before = client.bytes;
    job->result.emplace(ErrorCode::CommitOutcomeUnknown);
    f.dispatcher.release(job);
    f.until([&] { return f.dispatcher.deliveries == 1; });
    client.read();
    BOOST_CHECK(client.bytes == before);
    BOOST_CHECK_EQUAL(f.dispatcher.submissions, 1u);
    BOOST_CHECK_EQUAL(f.finished.size(), 1u);
}

// 同源登录仅沿用预检确认的地址。显式名称替换浏览器名，不替换识别的平台。
BOOST_AUTO_TEST_CASE(proxyLoginCarriesVerifiedOriginWithoutEcho) {
    Fixture f;
    const std::string ua = "User-Agent: Linux Android Chrome/123 EdgA/12\r\n";
    for (auto extra : { "X-Real-IP: 192.0.2.1\r\n", "X-Forwarded-For: 192.0.2.1\r\n", "Forwarded: for=192.0.2.1\r\n" })
        status(f.exchange(request("POST", loginPath, same + extra, cookieLogin)), "400 Bad Request");
    auto data = Json::parse(cookieLogin);
    data["platform"] = "android";
    status(f.exchange(request("POST", loginPath, same, data.dump())), "400 Bad Request");
    BOOST_CHECK_EQUAL(f.dispatcher.submissions, 0u);
    for (bool named : { false, true }) {
        auto input = Json::parse(named ? cookieLogin : login);
        if (named) input["client_name"] = "ClientExample";
        const auto i = f.dispatcher.jobs.size();
        Client c(f.server.listenAddress());
        c.send(request("POST", loginPath, same + ua, input.dump()));
        f.until([&] { return f.dispatcher.jobs.size() == i + 1; });
        auto job = f.job<LoginJob>(i);
        BOOST_CHECK(job->command->source == AuthenticationSource::ipv4({ 203, 0, 113, 7 }));
        BOOST_REQUIRE(job->command->client.name);
        BOOST_CHECK_EQUAL(job->command->client.name->value(), named ? "ClientExample" : "Edge");
        BOOST_CHECK(job->command->client.platform == ClientPlatform::Android);
        job->result.emplace(ErrorCode::InvalidCredentials);
        f.dispatcher.release(job);
        f.until([&] { c.read(); return c.eof; });
        status(c.bytes, "401 Unauthorized");
        BOOST_CHECK(body(c.bytes)["error"]["code"] == "INVALID_CREDENTIALS");
        cleared(c.bytes, false);
        for (auto secret : { "EdgA/12", "ClientExample", "203.0.113.7", "source_ip" })
            BOOST_CHECK(c.bytes.find(secret) == std::string::npos);
    }
}

namespace {
using SecurityJob = Fake::TypedJob<SecurityEventsCommand, SecurityEventPage>;
using AuditJob = Fake::TypedJob<AuditEventsCommand, AdminAuditPage>;
using StatsJob = Fake::TypedJob<StorageStatisticsCommand, StorageComposition>;
const std::string securityPath = "/api/v1/users/me/security-events";
const std::string memberPath = "/api/v1/admin/users/" + uid.toString() + "/security-events";
const std::string auditPath = "/api/v1/admin/audit-events";
const std::string statisticsPath = "/api/v1/admin/storage/statistics";
}  // namespace

// 四个入口均拒绝正文、越权筛选和歧义凭据。静态模板不含原始查询和用户 ID。
BOOST_AUTO_TEST_CASE(activityRejectsInvalidInputBeforeDispatch) {
    Fixture f;
    for (const auto& path : { securityPath, memberPath, auditPath, statisticsPath }) {
        status(f.exchange(request("GET", path, "")), "401 Unauthorized");
        status(f.exchange(request("GET", path, cookie + auth)), "400 Bad Request");
        status(f.exchange(request("GET", path, auth, "{}")), "413 Content Too Large");
        status(f.exchange(request("GET", path, auth + "Trailer: Foo\r\n")), "400 Bad Request");
        for (auto method : { "HEAD", "POST", "OPTIONS" }) {
            auto wire = f.exchange(request(method, path, auth));
            status(wire, "405 Method Not Allowed");
            BOOST_CHECK(wire.find("allow: GET\r\n") != std::string::npos);
        }
        for (auto query : { "?limit=0", "?limit=-1", "?limit=201", "?limit=1&%6cimit=2", "?sort_by=name",
                            "?type=", "?category=Account", "?cursor=invalid", "?from=2027-02-29T00:00:00.000000Z",
                            "?from=2027-01-01T00:00:00Z", "?to=0000-01-01T00:00:00.000000Z",
                            "?from=2027-01-01T00:00:00.000000Z&to=2027-01-01T00:00:00.000000Z" }) {
            auto wire = f.exchange(request("GET", path + query, auth));
            status(wire, "400 Bad Request");
            BOOST_CHECK(body(wire)["error"]["code"] == "INVALID_ARGUMENT");
            BOOST_CHECK(f.finished.back().route.find('?') == std::string_view::npos);
        }
    }
    for (const auto& path : { securityPath, memberPath }) {
        for (auto query : { "?user_id=40000000-0000-4000-8000-000000000001", "?type=invite_created",
                            "?category=maintenance", "?category=account&type=login_failed" })
            status(f.exchange(request("GET", path + query, auth)), "400 Bad Request");
    }
    for (auto query : { "?type=login_failed", "?category=session", "?user_id=invalid" })
        status(f.exchange(request("GET", auditPath + query, auth)), "400 Bad Request");
    status(f.exchange(request("GET", "/api/v1/admin/users/invalid/security-events", auth)), "400 Bad Request");
    status(f.exchange(request("GET", statisticsPath + "?limit=1", auth)), "400 Bad Request");
    BOOST_CHECK_EQUAL(f.dispatcher.submissions, 0u);
}

// 同一微秒按来源定位。改动已签名的字节在 HTTP 拒绝，合法载荷与当前身份的比对留给应用。
BOOST_AUTO_TEST_CASE(activityCursorBindsLastPositionAndPreservesScope) {
    Fixture f;
    const auto& a = f.policy.activity;
    const auto at = UtcTime{};
    const ActivityPosition pos{ at, ActivitySource::Identity, ActivitySequence::from(7).value() };
    const auto size = PageSize::from(1).value();
    const ActivityBinding binding{ a.instance, a.first, ActivityScope::Self, {}, {}, ActivityCategory::Session, ActivityType::LoginFailed, at, at + std::chrono::microseconds(1), size };
    const std::string path = securityPath +
                             "?from=1970-01-01T00:00:00.000000Z&to=1970-01-01T00:00:00.000001Z"
                             "&limit=1&category=session&type=login_failed";
    SecurityEventPage page{ { { pos, ActivityType::LoginFailed, LoginDetail{ CredentialMode::Bearer, a.desktop } } },
                            ActivityCursor{ binding, pos } };
    auto wire = f.success<SecurityJob>(request("GET", path, cookie), page);
    status(wire, "200 OK");
    cleared(wire, false);
    BOOST_CHECK(wire.find("cache-control: no-store") != std::string::npos);
    BOOST_CHECK(wire.find("x-request-id: " + f.finished.back().requestId.toString()) != std::string::npos);
    auto json = body(wire);
    const auto& row = json["items"][0];
    BOOST_CHECK_EQUAL(row.size(), 5u);
    BOOST_CHECK(row["event_id"] == "1-7" && row["category"] == "session" && row["type"] == "login_failed");
    BOOST_CHECK(row["details"]["source_ip"] == "192.0.2.1" && row["details"]["client_name"] == "Desktop");
    const auto cursor = json["next_cursor"].get<std::string>();
    BOOST_REQUIRE(!cursor.empty() && cursor.size() <= 2048);
    auto tampered = cursor;
    tampered[0] = tampered[0] == 'a' ? 'b' : 'a';
    status(f.exchange(request("GET", path + "&cursor=" + tampered, auth)), "400 Bad Request");
    BOOST_CHECK_EQUAL(f.dispatcher.submissions, 1u);
    Client c(f.server.listenAddress());
    c.send(request("GET", path + "&cursor=" + cursor, auth));
    f.until([&] { return f.dispatcher.jobs.size() == 2; });
    auto job = f.job<SecurityJob>(1);
    const auto& filter = job->command->filter;
    BOOST_REQUIRE(filter.cursor);
    BOOST_CHECK(filter.cursor->matches(binding));
    BOOST_CHECK(filter.from == at && filter.to == binding.to && filter.limit == size);
    BOOST_CHECK(!job->command->target && filter.cursor->after.sequence == pos.sequence);
    job->result.emplace(SecurityEventPage{});
    f.dispatcher.release(job);
    f.until([&] { c.read(); return c.eof; });
    status(c.bytes, "200 OK");
    BOOST_CHECK(body(c.bytes)["next_cursor"].is_null());
    BOOST_CHECK_EQUAL(f.finished.back().route, securityPath);
    wire = f.success<SecurityJob>(request("GET", memberPath + "?cursor=" + cursor, auth), ErrorCode::InvalidArgument);
    status(wire, "400 Bad Request");
    BOOST_CHECK(wire.find(cursor) == std::string::npos);
    BOOST_CHECK_EQUAL(f.finished.back().route, "/api/v1/admin/users/:user_id/security-events");
}

// 已注销目标保留类型与模式。管理员查询成员仍只看到个人表示，管理审计另有主体字段。
BOOST_AUTO_TEST_CASE(activityProjectsMemberAndAdministratorSeparately) {
    Fixture f;
    const ActivityPosition pos{ UtcTime{}, ActivitySource::Identity, {} };
    Client c(f.server.listenAddress());
    c.send(request("GET", memberPath, cookie));
    f.until([&] { return f.dispatcher.jobs.size() == 1; });
    auto job = f.job<SecurityJob>();
    BOOST_CHECK(job->command->target == uid && job->command->filter.limit.value() == 50);
    job->result.emplace(SecurityEventPage{ { { pos, ActivityType::LoginSucceeded, LoginDetail{ CredentialMode::Cookie, {} } } }, {} });
    f.dispatcher.release(job);
    f.until([&] { c.read(); return c.eof; });
    status(c.bytes, "200 OK");
    auto row = body(c.bytes)["items"][0];
    BOOST_CHECK_EQUAL(row.size(), 5u);
    BOOST_CHECK(row["details"]["credential_mode"] == "cookie");
    for (auto key : { "client_name", "platform", "source_ip" })
        BOOST_CHECK(row["details"].contains(key) && row["details"][key].is_null());
    Client admin(f.server.listenAddress());
    admin.send(request("GET", auditPath + "?type=user_registered&user_id=" + uid.toString(), auth));
    f.until([&] { return f.dispatcher.jobs.size() == 2; });
    auto audit = f.job<AuditJob>(1);
    BOOST_CHECK(audit->command->related == uid && audit->command->filter.type == ActivityType::UserRegistered);
    audit->result.emplace(AdminAuditPage{ { { pos, ActivityType::UserRegistered, ActivityActor::Registration, {}, uid, iid } }, {} });
    f.dispatcher.release(audit);
    f.until([&] { admin.read(); return admin.eof; });
    status(admin.bytes, "200 OK");
    row = body(admin.bytes)["items"][0];
    BOOST_CHECK_EQUAL(row.size(), 8u);
    BOOST_CHECK(row["actor"] == "registration" && row["actor_id"].is_null() && row["subject_id"] == uid.toString());
    BOOST_CHECK(row["details"]["invite_id"] == iid.toString() && row["details"].size() == 1);
    BOOST_CHECK(admin.bytes.find("source_ip") == std::string::npos);
}

// 详细统计不采用概况或附件的缓存规则。空快照可返回，损坏快照不返回部分数字。
BOOST_AUTO_TEST_CASE(activityStatisticsUsesDedicatedPort) {
    Fixture f;
    const auto input = request("GET", statisticsPath, cookie + "If-None-Match: *\r\n");
    StorageComposition stats{};
    auto wire = f.success<StatsJob>(input, stats);
    status(wire, "200 OK");
    BOOST_CHECK(wire.find("cache-control: no-store") != std::string::npos && wire.find("etag:") == std::string::npos);
    BOOST_CHECK(body(wire)["saved_bytes"] == "0");
    stats.live.files = NodeCount::from(1).value();
    wire = f.success<StatsJob>(input, stats);
    status(wire, "500 Internal Server Error");
    BOOST_CHECK(body(wire)["error"]["code"] == "INTERNAL_ERROR");
    BOOST_CHECK(wire.find("saved_bytes") == std::string::npos);
    BOOST_CHECK(!f.policy.overview.full.start());
}

// 权限、预算和基础设施错误分别处理，查询不会重放写入或清除 Cookie。
BOOST_AUTO_TEST_CASE(activityAccessAndBudgetErrors) {
    Fixture f;
    for (auto [error, expected, code] : {
             std::tuple{ ErrorCode::Unauthenticated, "401 Unauthorized", "UNAUTHENTICATED" },
             { ErrorCode::Forbidden, "403 Forbidden", "FORBIDDEN" },
             { ErrorCode::QueryLimitExceeded, "503 Service Unavailable", "QUERY_LIMIT_EXCEEDED" },
             { ErrorCode::Retryable, "503 Service Unavailable", "TEMPORARILY_UNAVAILABLE" },
             { ErrorCode::IntegrityError, "500 Internal Server Error", "INTERNAL_ERROR" } }) {
        for (auto wire : { f.success<SecurityJob>(request("GET", memberPath, cookie), error),
                           f.success<AuditJob>(request("GET", auditPath, cookie), error),
                           f.success<StatsJob>(request("GET", statisticsPath, cookie), error) }) {
            status(wire, expected);
            BOOST_CHECK(body(wire)["error"]["code"] == code);
            cleared(wire, false);
        }
    }
    status(f.success<SecurityJob>(request("GET", memberPath, auth), ErrorCode::NotFound), "404 Not Found");
    f.dispatcher.rejection = SubmitError::RateLimited;
    status(f.exchange(request("GET", securityPath, auth)), "429 Too Many Requests");
    for (auto error : { SubmitError::QueueFull, SubmitError::Stopping }) {
        f.dispatcher.rejection = error;
        status(f.exchange(request("GET", statisticsPath, auth)), "503 Service Unavailable");
    }
}

// 请求超时只能取消排队查询，运行中的查询在迟到通知交付后才释放执行器容量。
BOOST_AUTO_TEST_CASE(activityTimeoutRetiresQueuedAndRunningJobs) {
    Fixture f({ 1, 0.1, 0.1 });
    for (bool running : { false, true }) {
        const auto i = f.dispatcher.jobs.size();
        Client client(f.server.listenAddress());
        client.send(request("GET", auditPath, cookie));
        f.until([&] { return f.dispatcher.jobs.size() == i + 1; });
        auto job = f.job<AuditJob>(i);
        if (running) BOOST_REQUIRE(f.dispatcher.startFinal(job));
        f.until([&] { client.read(); return client.eof; });
        BOOST_CHECK_EQUAL(job->cancelled, !running);
        BOOST_CHECK_EQUAL(f.dispatcher.deliveries, i);
        auto before = client.bytes;
        job->result.emplace(AdminAuditPage{});
        f.dispatcher.release(job);
        f.until([&] { return f.dispatcher.deliveries == i + 1; });
        client.read();
        BOOST_CHECK(client.bytes == before);
        BOOST_CHECK_EQUAL(f.finished.size(), i + 1);
    }
}
