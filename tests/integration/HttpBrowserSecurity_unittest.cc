// 通过真实 HTTP 请求验证同源保护、Cookie 与凭据模式隔离。

#define BOOST_TEST_MODULE HttpBrowserSecurityIntegration
#include <anof/application/ports/AccountDeletionStore.h>
#include <anof/transport/http/JsonResponse.h>
#include <tests/integration/HttpInstanceFixture.h>

#include <algorithm>
#include <chrono>
namespace {
const std::string same = "Origin: https://cloud.test\r\nX-ANOF-Request: 1\r\n";
std::string header(const std::string& wire, const std::string& name) {
    const auto begin = wire.find("\r\n" + name + ": ");
    if (begin == std::string::npos) return {};
    const auto start = begin + name.size() + 4;
    return wire.substr(start, wire.find("\r\n", start) - start);
}
Json body(const std::string& wire) { return Json::parse(wire.substr(wire.find("\r\n\r\n") + 4)); }
void status(const std::string& wire, int expected) {
    // 不在失败消息打印Cookie/token/正文。
    BOOST_REQUIRE_MESSAGE(wire.rfind("HTTP/1.1 " + std::to_string(expected) + " ", 0) == 0,
                          "expected=" << expected << " received=" << wire.substr(0, wire.find("\r\n")));
}
std::string cookieHeader(const std::string& wire) {
    const auto value = header(wire, "set-cookie");
    BOOST_REQUIRE(value.rfind("__Host-anof_session=", 0) == 0);
    return "Cookie: " + value.substr(0, value.find(';')) + "\r\n";
}
void cleared(const std::string& wire) { BOOST_CHECK(header(wire, "set-cookie").find("Max-Age=0") != std::string::npos); }

/// 在真实 HTTP 实例上组合来源、Cookie 和防伪凭据。
struct BrowserFixture : Fixture {
    BrowserFixture() : Fixture(1048576, true) {}
    std::string send(std::string method, std::string path, const Json& data = nullptr, std::string headers = {}, std::string token = {}, std::string source = "203.0.113.1") {
        auto wire = request(method, path, data, token, "X-Forwarded-For: " + source + "\r\nX-Forwarded-Proto: https\r\n" + headers);
        wire.replace(wire.find("Host: localhost"), 15, "Host: cloud.test");
        return exchange(wire);
    }
    std::string cookieLogin(std::string name = "administrator", std::string source = "203.0.113.1") {
        auto data = loginBody(name);
        data["credential_mode"] = "cookie";
        const auto start = std::chrono::system_clock::now();
        auto wire = send("POST", "/api/v1/auth/sessions", data, same, {}, source);
        const auto end = std::chrono::system_clock::now();
        status(wire, 201);
        const auto value = body(wire);
        BOOST_CHECK(!value.contains("access_token") && !value.contains("token_type"));
        BOOST_CHECK_EQUAL(value.at("credential_mode"), "cookie");
        const auto set = header(wire, "set-cookie");
        for (auto flag : { "Secure", "HttpOnly", "SameSite=Strict", "Path=/" }) BOOST_CHECK(set.find(flag) != std::string::npos);
        const auto age = set.find("Max-Age=");
        BOOST_REQUIRE(age != std::string::npos);
        const auto seconds = std::stol(set.substr(age + 8));
        BOOST_CHECK_GT(seconds, 0);
        // 签发可用夹具时钟，响应使用系统 UTC。用请求两端和向下取整的余量核对绝对期限。
        const auto lower = std::chrono::time_point_cast<std::chrono::microseconds>(std::min(start, end));
        const auto upper = std::chrono::time_point_cast<std::chrono::microseconds>(std::max(start, end));
        const auto expires = value.at("expires_at").get<std::string>();
        BOOST_CHECK_GE(expires, http::formatUtcTimestamp(lower + std::chrono::seconds(seconds)).value());
        BOOST_CHECK_LT(expires, http::formatUtcTimestamp(upper + std::chrono::seconds(seconds + 1)).value());
        BOOST_CHECK(set.find("Domain=") == std::string::npos);
        return cookieHeader(wire);
    }
};
}  // namespace

// 真实会话必须遵守凭据模式、同源与写保护，退出结果在重启后保持。
BOOST_AUTO_TEST_CASE(real_sessions_modes_origin_csrf_logout_and_restart) {
    BrowserFixture f;
    f.start();
    const auto cookie = f.cookieLogin();
    auto login = f.send("POST", "/api/v1/auth/sessions", loginBody());
    status(login, 201);
    BOOST_CHECK(header(login, "set-cookie").empty());
    const std::string token = body(login).at("access_token");
    auto me = f.send("GET", "/api/v1/users/me", nullptr, cookie);
    status(me, 200);
    BOOST_CHECK(InstanceId::parse(body(me).at("instance_id").get<std::string>()));
    auto otherMode = f.send("GET", "/api/v1/users/me", nullptr, "Cookie: __Host-anof_session=" + token + "\r\n");
    status(otherMode, 401);
    const auto cookieToken = cookie.substr(28, 43);
    status(f.send("GET", "/api/v1/users/me", nullptr, {}, cookieToken), 401);
    status(f.send("GET", "/api/v1/users/me", nullptr, cookie, token), 400);
    const auto path = "/api/v1/auth/session";
    auto badOrigin = f.send("DELETE", path, nullptr, cookie + "Origin: https://evil.test\r\nX-ANOF-Request: 1\r\n");
    status(badOrigin, 403);
    BOOST_CHECK(header(badOrigin, "set-cookie").empty());
    auto noCsrf = f.send("DELETE", path, nullptr, cookie + "Origin: https://cloud.test\r\n");
    status(noCsrf, 403);
    BOOST_CHECK_EQUAL(body(noCsrf)["error"]["code"], "CSRF_REQUIRED");
    BOOST_CHECK(header(noCsrf, "set-cookie").empty());
    f.stop();
    f.start();
    status(f.send("GET", "/api/v1/users/me", nullptr, cookie), 200);
    auto logout = f.send("DELETE", path, nullptr, cookie + same);
    status(logout, 204);
    cleared(logout);
    auto repeated = f.send("DELETE", path, nullptr, cookie + same);
    status(repeated, 401);
    cleared(repeated);
    status(f.send("GET", "/api/v1/users/me", nullptr, {}, token), 200);
    auto empty = f.send("DELETE", path, nullptr, same);
    status(empty, 401);
    cleared(empty);
    auto direct = f.exchange(request("GET", "/api/v1/users/me", nullptr, token));
    status(direct, 400);
}

// Cookie 注册后验证私有空间隔离和改密后的认证代次。
BOOST_AUTO_TEST_CASE(cookie_registration_private_visibility_and_password_epoch) {
    BrowserFixture f;
    f.start();
    auto admin = f.cookieLogin();
    auto invite = f.send("POST", "/api/v1/admin/invites", { { "max_uses", 2 } }, admin + same);
    status(invite, 201);
    for (auto name : { "cookie_one", "cookie_two" }) {
        auto data = registration(name, body(invite)["token"]);
        data["credential_mode"] = "cookie";
        auto registered = f.send("POST", "/api/v1/auth/register", data, same);
        status(registered, 201);
        BOOST_CHECK(header(registered, "set-cookie").empty());
    }
    auto one = f.cookieLogin("cookie_one", "203.0.113.2");
    auto two = f.cookieLogin("cookie_two", "203.0.113.3");
    auto spaces = f.send("GET", "/api/v1/spaces", nullptr, one);
    status(spaces, 200);
    std::string privateRoot;
    const auto spaceData = body(spaces);
    for (const auto& item : spaceData["items"])
        if (item["kind"] == "private") privateRoot = item["root_node_id"];
    BOOST_REQUIRE(!privateRoot.empty());
    status(f.send("GET", "/api/v1/nodes/" + privateRoot, nullptr, two), 404);
    auto me = f.send("GET", "/api/v1/users/me", nullptr, one);
    status(me, 200);
    auto changed =
        f.send("POST", "/api/v1/users/me/password",
               { { "current_password", "fixture-password-only" }, { "new_password", "changed-fixture-password" } },
               one + same + "If-Match: " + header(me, "etag") + "\r\n", {}, "203.0.113.2");
    status(changed, 204);
    cleared(changed);
    status(f.send("GET", "/api/v1/users/me", nullptr, one), 401);
    auto secondMe = f.send("GET", "/api/v1/users/me", nullptr, two);
    status(secondMe, 200);
    const auto userPath = "/api/v1/admin/users/" + body(secondMe).at("id").get<std::string>();
    auto disabled = f.send("PATCH", userPath, { { "enabled", false } }, admin + same + "If-Match: " + header(secondMe, "etag") + "\r\n");
    status(disabled, 200);
    status(f.send("GET", "/api/v1/users/me", nullptr, two), 401);
    auto failedLogin = [&](const char* name, const char* password, int expected, const char* code) {
        auto data = loginBody(name);
        data["password"] = password;
        data["credential_mode"] = "cookie";
        auto response = f.send("POST", "/api/v1/auth/sessions", data, admin + same, {}, "203.0.113.8");
        status(response, expected);
        BOOST_CHECK(header(response, "set-cookie").empty());
        BOOST_CHECK(body(response).at("error").at("code") == code);
        BOOST_CHECK(!body(response).contains("access_token"));
    };
    failedLogin("missing_user", "fixture-password-only", 401, "INVALID_CREDENTIALS");
    failedLogin("cookie_one", "fixture-password-only", 401, "INVALID_CREDENTIALS");
    failedLogin("cookie_two", "wrong-password", 401, "INVALID_CREDENTIALS");
    failedLogin("cookie_two", "fixture-password-only", 403, "ACCOUNT_DISABLED");
    auto enabled = f.send("PATCH", userPath, { { "enabled", true } }, admin + same + "If-Match: " + header(disabled, "etag") + "\r\n");
    status(enabled, 200);
    f.cookieLogin("cookie_two", "203.0.113.9");
    status(f.send("GET", "/api/v1/users/me", nullptr, two), 401);
}

// 登录提交未知时不覆盖现有 Cookie，不泄露新凭据也不重试。
BOOST_AUTO_TEST_CASE(cookie_unknown_login_commit_preserves_cookie_without_exposing_secret_or_retrying) {
    BrowserFixture f;
    f.start({}, true);
    auto data = loginBody();
    data["credential_mode"] = "cookie";
    auto wire = f.send("POST", "/api/v1/auth/sessions", data, same);
    status(wire, 500);
    BOOST_CHECK(header(wire, "set-cookie").empty());
    BOOST_CHECK_EQUAL(body(wire)["error"]["code"], "COMMIT_OUTCOME_UNKNOWN");
    BOOST_CHECK(!body(wire).contains("access_token"));
    f.stop();
    auto held = prepareContentInstance(f.root);
    BOOST_REQUIRE(held);
    auto r = makeInstanceMetadataResources(*held.value().lease, *held.value().protection);
    BOOST_REQUIRE(r);
    auto read = r.value().metadata->beginRead();
    BOOST_REQUIRE(read);
    auto user = read.value()->users().findPassword(LoginName::parse("administrator").value());
    BOOST_REQUIRE(user && user.value());
    auto count = read.value()->sessions().countActive(user.value()->userId, r.value().clock->now());
    BOOST_REQUIRE(count);
    BOOST_CHECK_EQUAL(count.value().value(), 1);
}

// 经过可信代理的真实来源应参与登录限流。
BOOST_AUTO_TEST_CASE(forwarded_source_controls_real_login_limiter) {
    BrowserFixture f;
    f.start();
    auto data = loginBody("missing_user");
    data["credential_mode"] = "cookie";
    for (int i = 0; i < 3; ++i) status(f.send("POST", "/api/v1/auth/sessions", data, same), 401);
    auto limited = f.send("POST", "/api/v1/auth/sessions", data, same);
    status(limited, 429);
    BOOST_CHECK(header(limited, "set-cookie").empty());
    status(f.send("POST", "/api/v1/auth/sessions", data, same, {}, "203.0.113.2"), 401);
    status(f.send("POST", "/api/v1/auth/sessions", data, same, {}, "203.0.113.2, 203.0.113.1"), 400);
}

// 改密确认丢失时即使旧代次已失效也不能宣称回滚。
BOOST_AUTO_TEST_CASE(cookie_password_unknown_commit_revokes_epoch_without_claiming_rollback) {
    BrowserFixture f;
    f.start();
    auto cookie = f.cookieLogin();
    auto me = f.send("GET", "/api/v1/users/me", nullptr, cookie);
    status(me, 200);
    f.stop();
    f.start({}, true);
    auto changed =
        f.send("POST", "/api/v1/users/me/password",
               { { "current_password", "fixture-password-only" }, { "new_password", "changed-fixture-password" } },
               cookie + same + "If-Match: " + header(me, "etag") + "\r\n");
    status(changed, 500);
    cleared(changed);
    BOOST_CHECK_EQUAL(body(changed)["error"]["code"], "COMMIT_OUTCOME_UNKNOWN");
    status(f.send("GET", "/api/v1/users/me", nullptr, cookie), 401);
    f.stop();
    f.start();
    auto credentials = loginBody();
    credentials["credential_mode"] = "cookie";
    credentials["password"] = "changed-fixture-password";
    auto loggedIn = f.send("POST", "/api/v1/auth/sessions", credentials, same);
    status(loggedIn, 201);
    status(f.send("GET", "/api/v1/users/me", nullptr, cookieHeader(loggedIn)), 200);
}

// 停止期间等待口令线程退出，不向已结束请求签发会话。
BOOST_AUTO_TEST_CASE(cookie_shutdown_waits_for_password_worker_and_does_not_issue_session) {
    BrowserFixture f;
    f.start([&]() -> Result<PasswordWorkerResources> {
        auto r = makeInstancePasswordResources();
        if (!r) return r.error();
        r.value().hasher = std::make_unique<Hasher>(std::move(r.value().hasher), f.gate);
        return std::move(r).value();
    });
    auto data = loginBody();
    data["credential_mode"] = "cookie";
    auto wire = request("POST", "/api/v1/auth/sessions", data, {}, same + "X-Forwarded-For: 203.0.113.1\r\nX-Forwarded-Proto: https\r\n");
    wire.replace(wire.find("Host: localhost"), 15, "Host: cloud.test");
    Client client(*f.server->port());
    client.send(wire);
    BOOST_REQUIRE(drive(f.loop, [&] { return f.gate.entered.load(); }));
    f.server->requestStop();
    BOOST_REQUIRE(drive(f.loop, [&] { client.read(); return client.eof; }));
    f.locked();
    BOOST_CHECK(f.server->state() == RuntimeState::Stopping);
    f.gate.release();
    BOOST_REQUIRE(drive(f.loop, [&] { return f.server->state() == RuntimeState::Stopped; }));
    BOOST_CHECK_EQUAL(f.server->metadataSnapshot().outstanding, 0);
    BOOST_CHECK(client.bytes.find("access_token") == std::string::npos);
    BOOST_CHECK(header(client.bytes, "set-cookie").empty());
    f.server.reset();
    auto locks = system::makeLinuxInstanceLockProvider();
    BOOST_REQUIRE(locks);
    BOOST_REQUIRE(locks.value()->acquire(f.root));
    auto held = prepareContentInstance(f.root);
    BOOST_REQUIRE(held);
    auto r = makeInstanceMetadataResources(*held.value().lease, *held.value().protection);
    BOOST_REQUIRE(r);
    auto read = r.value().metadata->beginRead();
    BOOST_REQUIRE(read);
    auto user = read.value()->users().findPassword(LoginName::parse("administrator").value());
    BOOST_REQUIRE(user && user.value());
    auto count = read.value()->sessions().countActive(user.value()->userId, r.value().clock->now());
    BOOST_REQUIRE(count);
    BOOST_CHECK_EQUAL(count.value().value(), 0);
}

// 按配置绑定 IPv6 回环并实际处理请求。
BOOST_AUTO_TEST_CASE(instance_server_honors_configured_ipv6_loopback) {
    Fixture f(1048576, false, "::1");
    f.start();
    Client client(*f.server->port(), true);
    client.send(request("GET", "/health/ready"));
    BOOST_REQUIRE(drive(f.loop, [&] { client.read(); return client.eof; }));
    status(client.bytes, 200);
    f.stop();
}

// 持续请求不能延长 Cookie 会话的绝对有效期。
BOOST_AUTO_TEST_CASE(cookie_session_has_absolute_expiry_without_request_renewal) {
    BrowserFixture f;
    const auto now = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    f.controlledUtc = std::make_shared<std::atomic<std::int64_t>>(now);
    f.start();
    auto cookie = f.cookieLogin();
    f.controlledUtc->store(now + 7LL * 86400 * 1000000 - 1);
    auto last = f.send("GET", "/api/v1/users/me", nullptr, cookie);
    status(last, 200);
    BOOST_CHECK(header(last, "set-cookie").empty());
    f.controlledUtc->store(now + 7LL * 86400 * 1000000);
    status(f.send("GET", "/api/v1/users/me", nullptr, cookie), 401);
    auto logout = f.send("DELETE", "/api/v1/auth/session", nullptr, cookie + same);
    status(logout, 401);
    cleared(logout);
}

// 本人注销同时撤销两种会话并阻止竞态登录。
BOOST_AUTO_TEST_CASE(self_deletion_revokes_cookie_bearer_and_racing_login) {
    BrowserFixture f;
    f.start();
    const auto admin = f.cookieLogin();
    auto invite = f.send("POST", "/api/v1/admin/invites", Json::object(), admin + same);
    status(invite, 201);
    auto member = f.send("POST", "/api/v1/auth/register", registration("retiring", body(invite)["token"]), same);
    status(member, 201);
    const auto cookie = f.cookieLogin("retiring", "203.0.113.2");
    auto bearer = f.send("POST", "/api/v1/auth/sessions", loginBody("retiring"), {}, {}, "203.0.113.3");
    status(bearer, 201);
    const auto token = body(bearer).at("access_token").get<std::string>();
    auto me = f.send("GET", "/api/v1/users/me", nullptr, cookie);
    status(me, 200);
    Client concurrent(*f.server->port());
    auto login = request("POST", "/api/v1/auth/sessions", loginBody("retiring"), {},
                         "X-Forwarded-For: 203.0.113.4\r\nX-Forwarded-Proto: https\r\n");
    login.replace(login.find("Host: localhost"), 15, "Host: cloud.test");
    concurrent.send(login);
    auto accepted = f.send("POST", "/api/v1/users/me/deletion", { { "current_password", "fixture-password-only" } },
                           cookie + same + "If-Match: " + header(me, "etag") + "\r\n", {}, "203.0.113.2");
    status(accepted, 202);
    cleared(accepted);
    status(f.send("GET", "/api/v1/users/me", nullptr, cookie), 401);
    status(f.send("GET", "/api/v1/users/me", nullptr, {}, token), 401);
    BOOST_REQUIRE(drive(f.loop, [&] { concurrent.read(); return concurrent.eof; }));
    if (concurrent.bytes.rfind("HTTP/1.1 201 ", 0) == 0) {
        auto issued = body(concurrent.bytes).at("access_token").get<std::string>();
        status(f.send("GET", "/api/v1/users/me", nullptr, {}, issued), 401);
    } else {
        status(concurrent.bytes, 401);
    }
    status(f.send("GET", "/api/v1/admin/users/" + body(member).at("id").get<std::string>() + "/deletion",
                  nullptr, admin),
           200);
}

// 管理员批次回执与重启后的注销分页应相符。
BOOST_AUTO_TEST_CASE(admin_batch_receipts_and_deletion_pages_survive_restart) {
    BrowserFixture f;
    f.controlledUtc = std::make_shared<std::atomic<std::int64_t>>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    f.start();
    auto admin = f.cookieLogin();
    auto call = [&](std::string method, std::string path, int expected, Json data, std::string headers, std::string source = "203.0.113.2") {
        auto wire = f.send(method, path, data, headers, {}, source);
        status(wire, expected);
        return body(wire);
    };
    const std::string list = "/api/v1/admin/user-deletions";
    const auto invite = call("POST", "/api/v1/admin/invites", 201, { { "max_uses", 5 } }, admin + same);
    auto member = [&](const char* name) {
        return call("POST", "/api/v1/auth/register", 201, registration(name, invite.at("token")), same);
    };
    const auto alice = member("alice"), bob = member("bob"), carol = member("carol");
    auto target = [](const Json& u) -> Json {
        return { { "user_id", u.at("id") }, { "if_match", "\"user-" + u.at("id").get<std::string>() + "-" + u.at("revision").get<std::string>() + "\"" } };
    };
    auto aliceCookie = f.cookieLogin("alice", "203.0.113.3");
    auto bobCookie = f.cookieLogin("bob", "203.0.113.4");
    const auto me = call("GET", "/api/v1/users/me", 200, nullptr, admin);
    call("GET", list, 401, nullptr, {});
    call("GET", list, 403, nullptr, aliceCookie);
    const auto disabled = call("POST", "/api/v1/admin/users/batch/disable", 200,
                               { { "items", { target(me), target(bob) } } }, admin + same);
    BOOST_CHECK(disabled.at("items").at(0).at("code") == "FORBIDDEN");
    BOOST_CHECK(disabled.at("items").at(1).at("outcome") == "SUCCEEDED");
    call("GET", "/api/v1/users/me", 401, nullptr, bobCookie);
    const auto currentBob = call("GET", "/api/v1/admin/users/" + bob.at("id").get<std::string>(), 200, nullptr, admin);
    auto stale = target(carol);
    stale["if_match"] = target(bob).at("if_match");
    Json batch{ { "items", { target(alice), target(me), stale, target(currentBob.at("user")) } }, { "current_password", "incorrect-password" } };
    for (int i = 0; i < 3; ++i)
        call("POST", list + "/batch", 403, batch, admin + same, "203.0.113.5");
    batch["current_password"] = "fixture-password-only";
    call("POST", list + "/batch", 429, batch, admin + same, "203.0.113.5");
    BOOST_REQUIRE(call("GET", list, 200, nullptr, admin).at("items").empty());
    const auto receipts = call("POST", list + "/batch", 200, batch, admin + same, "203.0.113.6").at("items");
    BOOST_REQUIRE_EQUAL(receipts.size(), 4U);
    BOOST_CHECK(receipts[0].at("task").at("user_id") == alice.at("id"));
    BOOST_CHECK(receipts[1].at("code") == "FORBIDDEN");
    BOOST_CHECK(receipts[2].at("code") == "PRECONDITION_FAILED");
    BOOST_CHECK(receipts[3].at("task").at("user_id") == bob.at("id"));
    call("GET", "/api/v1/users/me", 401, nullptr, aliceCookie);
    call("GET", "/api/v1/users/me", 200, nullptr, admin);
    auto carolCookie = f.cookieLogin("carol", "203.0.113.7");
    call("POST", "/api/v1/users/me/deletion", 202, { { "current_password", "fixture-password-only" } },
         carolCookie + same + "If-Match: " + target(carol).at("if_match").get<std::string>() + "\r\n");

    f.stop();
    f.start();
    admin = f.cookieLogin();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (call("GET", list + "?state=COMPLETED", 200, nullptr, admin).at("items").size() != 3)
        BOOST_REQUIRE(std::chrono::steady_clock::now() < deadline);
    const auto reused = member("alice");
    BOOST_CHECK(reused.at("id") != alice.at("id"));
    std::vector<std::string> ids{ alice.at("id"), bob.at("id"), carol.at("id") };
    std::sort(ids.begin(), ids.end());
    const auto firstPage = list + "?state=COMPLETED&limit=1";
    auto path = firstPage;
    for (const auto& id : ids) {
        const auto page = call("GET", path, 200, nullptr, admin);
        BOOST_REQUIRE_EQUAL(page.at("items").size(), 1U);
        auto row = page.at("items").at(0);
        BOOST_CHECK(row.at("user_id") == id && row.at("login_name").is_null());
        row.erase("login_name");
        BOOST_CHECK(row == call("GET", "/api/v1/admin/users/" + id + "/deletion", 200, nullptr, admin));
        if (id == ids.back()) {
            BOOST_CHECK(page.at("next_cursor").is_null());
        } else {
            const auto cursor = page.at("next_cursor").get<std::string>();
            call("GET", list + "?state=BLOCKED&limit=1&cursor=" + cursor, 400, nullptr, admin);
            path = firstPage + "&cursor=" + cursor;
        }
    }
    const Json revoke{ { "items", { { { "invite_id", alice.at("id") } }, { { "invite_id", invite.at("invite").at("id") } } } } };
    for (int i = 0; i < 2; ++i) {
        auto result = call("POST", "/api/v1/admin/invites/batch/revoke", 200, revoke, admin + same);
        BOOST_CHECK(result.at("items")[0].at("code") == "NOT_FOUND");
        BOOST_CHECK(result.at("items")[1].at("outcome") == "SUCCEEDED");
    }
}

// 受阻任务在列表与单项查询中显示相同状态。
BOOST_AUTO_TEST_CASE(blocked_deletion_list_matches_individual_task) {
    Fixture f;
    f.start();
    const auto token = f.login();
    const auto admin = f.call("GET", "/api/v1/users/me", 200, nullptr, token);
    const auto invite = f.call("POST", "/api/v1/admin/invites", 201, Json::object(), token);
    const auto member = f.call("POST", "/api/v1/auth/register", 201, registration("blocked_member", invite.at("token")));
    const auto memberId = UserId::parse(member.at("id").get<std::string>()).value();
    // 在同一夹具事务中固定故障证据，两次 HTTP 查询都从真实实例读取。
    {
        auto resources = makeInstanceMetadataResources(*f.activeLease, *f.activeKeys);
        BOOST_REQUIRE(resources);
        auto& store = dynamic_cast<AccountDeletionStore&>(*resources.value().metadata);
        auto tx = store.beginDeletionWrite();
        BOOST_REQUIRE(tx);
        const auto now = resources.value().clock->now();
        auto accepted = tx.value()->deletions().accept({ memberId, Revision::from(std::stoll(member.at("revision").get<std::string>())).value(),
                                                         UserId::parse(admin.at("id").get<std::string>()).value(), RequestId::parse("12345678-1234-4234-8234-123456789abc").value(), now });
        BOOST_REQUIRE(accepted);
        BOOST_REQUIRE(tx.value()->deletions().block({ memberId, accepted.value().revision }, DeletionBlockReason::IntegrityError, now));
        BOOST_REQUIRE(tx.value()->commit());
    }
    auto page = f.call("GET", "/api/v1/admin/user-deletions?state=BLOCKED", 200, nullptr, token);
    BOOST_REQUIRE_EQUAL(page.at("items").size(), 1U);
    auto row = page.at("items").at(0);
    BOOST_CHECK(row.at("login_name") == "blocked_member");
    row.erase("login_name");
    BOOST_CHECK(row.at("state") == "BLOCKED" && row.at("reason") == "INTEGRITY_ERROR");
    BOOST_CHECK(row == f.call("GET", "/api/v1/admin/users/" + memberId.toString() + "/deletion", 200, nullptr, token));
}
