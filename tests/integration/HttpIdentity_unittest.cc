// 通过真实会话验证注册、改密、邀请和管理员资源查询。

#define BOOST_TEST_MODULE HttpIdentityIntegration
#include <tests/integration/HttpInstanceFixture.h>

#include <fstream>

// 两名用户完成邀请注册、分页、建目录和退出，重启后核对隔离。
BOOST_AUTO_TEST_CASE(two_users_real_http_invites_spaces_paging_mkdir_logout_and_restart) {
    Fixture f;
    f.start();
    auto admin = f.login();
    auto invite = f.call("POST", "/api/v1/admin/invites", 201, { { "max_uses", 2 } }, admin);
    auto first = f.call("POST", "/api/v1/auth/register", 201, registration("member_one", invite["token"]));
    auto second = f.call("POST", "/api/v1/auth/register", 201, registration("member_two", invite["token"]));
    BOOST_CHECK(first["id"] != second["id"]);
    BOOST_CHECK(!first.contains("access_token"));
    auto one = f.login("member_one");
    auto two = f.login("member_two");
    auto spaces = f.call("GET", "/api/v1/spaces", 200, nullptr, one);
    Json privateSpace, publicSpace;
    for (const auto& space : spaces["items"]) (space["kind"] == "private" ? privateSpace : publicSpace) = space;
    BOOST_CHECK_EQUAL(privateSpace["quota"]["used"]["nodes"].get<std::string>(), "1");
    auto parent = privateSpace["root_node_id"].get<std::string>();
    for (const auto& name : { "alpha", "beta" }) f.call("POST", "/api/v1/nodes", 201, { { "space_id", privateSpace["id"] }, { "parent_id", parent }, { "name", name } }, one);
    const auto children = "/api/v1/nodes/" + parent + "/children?sort_by=name&sort_order=desc&limit=";
    auto page = f.call("GET", children + "1", 200, nullptr, one);
    const auto cursor = page.at("next_cursor").get<std::string>();
    auto next = f.call("GET", children + "1&cursor=" + cursor, 200, nullptr, one);
    BOOST_CHECK(page.at("items").at(0).at("name") == "beta");
    BOOST_CHECK(next.at("items").at(0).at("name") == "alpha");
    f.call("GET", children + "2&cursor=" + cursor, 400, nullptr, one);
    f.call("GET", "/api/v1/nodes/" + parent, 404, nullptr, two);
    f.call("GET", "/api/v1/nodes/" + parent, 404, nullptr, admin);
    auto pubRoot = publicSpace["root_node_id"].get<std::string>();
    auto misplaced = f.call("GET", "/api/v1/nodes/" + pubRoot + "/children?cursor=" + page["next_cursor"].get<std::string>(), 400, nullptr, one);
    BOOST_CHECK_EQUAL(misplaced["error"]["code"].get<std::string>(), "INVALID_ARGUMENT");
    f.call("POST", "/api/v1/nodes", 201, { { "space_id", publicSpace["id"] }, { "parent_id", pubRoot }, { "name", "shared" } }, one);
    auto shared = f.call("GET", "/api/v1/nodes/" + pubRoot + "/children", 200, nullptr, two);
    BOOST_CHECK_EQUAL(shared["items"].size(), 1);
    f.call("GET", "/api/v1/admin/invites", 403, nullptr, two);
    auto listed = f.call("GET", "/api/v1/admin/invites", 200, nullptr, admin);
    BOOST_CHECK_EQUAL(listed["items"][0]["used_count"].get<int>(), 2);
    BOOST_CHECK(!listed["items"][0].contains("token"));
    f.call("POST", "/api/v1/admin/invites/" + invite["invite"]["id"].get<std::string>() + "/revoke", 204, nullptr, admin);
    f.call("DELETE", "/api/v1/auth/session", 204, nullptr, two);
    f.call("GET", "/api/v1/users/me", 401, nullptr, two);
    f.stop();
    f.start();
    f.call("GET", children + "1&cursor=" + cursor, 400, nullptr, one);
    auto me = f.call("GET", "/api/v1/users/me", 200, nullptr, one);
    BOOST_CHECK(me["id"] == first["id"]);
    f.call("GET", "/api/v1/users/me", 401, nullptr, two);
}

// 注册失败不消耗邀请，撤销后真实入口拒绝再次兑换。
BOOST_AUTO_TEST_CASE(invite_consumption_rolls_back_and_revocation_reaches_http) {
    Fixture f;
    f.start();
    auto admin = f.login();
    auto invite = f.call("POST", "/api/v1/admin/invites", 201, Json::object(), admin);
    auto duplicate = f.call("POST", "/api/v1/auth/register", 409, registration("administrator", invite["token"]));
    BOOST_CHECK_EQUAL(duplicate["error"]["code"].get<std::string>(), "LOGIN_CONFLICT");
    f.call("POST", "/api/v1/auth/register", 201, registration("member_one", invite["token"]));
    auto exhausted = f.call("POST", "/api/v1/auth/register", 409, registration("member_two", invite["token"]));
    BOOST_CHECK_EQUAL(exhausted["error"]["code"].get<std::string>(), "INVITE_UNAVAILABLE");
    auto other = f.call("POST", "/api/v1/admin/invites", 201, Json::object(), admin);
    const std::string pageUrl = "/api/v1/admin/invites?limit=1&sort_by=used_count&sort_order=asc";
    const auto first = f.call("GET", pageUrl, 200, nullptr, admin);
    const auto next = f.call("GET", pageUrl + "&cursor=" + first.at("next_cursor").get<std::string>(), 200, nullptr, admin);
    BOOST_REQUIRE(first.at("as_of").is_string());
    BOOST_CHECK(next.at("as_of") == first.at("as_of"));
    f.call("POST", "/api/v1/admin/invites/" + other["invite"]["id"].get<std::string>() + "/revoke", 204, nullptr, admin);
    auto revoked = f.call("POST", "/api/v1/auth/register", 409, registration("member_three", other["token"]));
    BOOST_CHECK_EQUAL(revoked["error"]["code"].get<std::string>(), "INVITE_UNAVAILABLE");
}

// 在两次 HTTP 读取之间用独立连接提交保留期清理，严格早于界线的行消失，边界行仍可续读。
BOOST_AUTO_TEST_CASE(activity_cursor_rechecks_retained_rows_and_restart_key) {
    Fixture f;
    const auto start = std::chrono::time_point_cast<std::chrono::microseconds>(std::chrono::system_clock::now());
    f.controlledUtc = std::make_shared<std::atomic<std::int64_t>>(start.time_since_epoch().count());
    f.start();
    auto token = f.login();
    ++*f.controlledUtc;
    f.login();
    ++*f.controlledUtc;
    f.login();
    const std::string path = "/api/v1/users/me/security-events?type=login_succeeded";
    const auto before = f.call("GET", path, 200, nullptr, token);
    BOOST_REQUIRE_EQUAL(before.at("items").size(), 3U);
    auto page = f.call("GET", path + "&limit=1", 200, nullptr, token);
    const auto next = path + "&limit=1&cursor=" + page.at("next_cursor").get<std::string>();
    {
        auto resources = makeInstanceMetadataResources(*f.activeLease, *f.activeKeys);
        BOOST_REQUIRE(resources && resources.value().auditRetention);
        auto removed = resources.value().auditRetention->eraseExpired({ start + std::chrono::microseconds(1) });
        BOOST_REQUIRE(removed && removed.value().removed.value() > 0);
    }
    page = f.call("GET", next, 200, nullptr, token);
    BOOST_REQUIRE_EQUAL(page.at("items").size(), 1U);
    BOOST_CHECK(page.at("items").at(0) == before.at("items").at(1));
    BOOST_CHECK(page.at("next_cursor").is_null());
    f.stop();
    f.start();
    f.call("GET", next, 400, nullptr, token);
    BOOST_CHECK_EQUAL(f.call("GET", path, 200, nullptr, token).at("items").size(), 2U);
}

// 会话数已满返回冲突，来源请求过快返回限流。
BOOST_AUTO_TEST_CASE(real_session_cap_is_409_and_peer_rate_limit_is_429) {
    Fixture f;
    {
        // 使用真实用例建立32个已提交会话，避免以慢速/压力循环绕开在线限流。
        auto held = prepareContentInstance(f.root);
        BOOST_REQUIRE(held);
        auto r = makeInstanceMetadataResources(*held.value().lease, *held.value().protection);
        auto p = makeInstancePasswordResources();
        BOOST_REQUIRE(r && p);
        IdentityService service(*r.value().metadata, *r.value().clock, *r.value().identity->ids, *r.value().identity->issuer, *r.value().identity->invites, nullptr);
        LoginCommand command{ LoginName::parse("administrator").value(),
                              PasswordInput::parse("fixture-password-only").value(), CredentialMode::Bearer,
                              AuthenticationSource::ipv4({ 127, 0, 0, 1 }) };
        auto snapshot = service.prepareLogin(command.login);
        BOOST_REQUIRE(snapshot && snapshot.value());
        auto verified = p.value().hasher->verify(command.password, snapshot.value()->encodedHash);
        BOOST_REQUIRE(verified && verified.value());
        auto id = RequestId::parse("12345678-1234-4234-8234-123456789abc").value();
        for (int i = 0; i < 32; ++i) {
            command.mode = i % 2 ? CredentialMode::Cookie : CredentialMode::Bearer;
            BOOST_REQUIRE(service.completeLogin(id, command, snapshot.value(), verified.value()));
        }
    }
    f.start();
    for (int i = 0; i < 3; ++i) {
        auto cap = f.call("POST", "/api/v1/auth/sessions", 409, loginBody());
        BOOST_CHECK_EQUAL(cap["error"]["code"].get<std::string>(), "SESSION_LIMIT_REACHED");
    }
    auto spoofed = f.call("POST", "/api/v1/auth/sessions", 400, loginBody(), {}, "X-Forwarded-For: 203.0.113.9\r\n");
    BOOST_CHECK_EQUAL(spoofed["error"]["code"].get<std::string>(), "INVALID_ARGUMENT");
    auto limited = f.call("POST", "/api/v1/auth/sessions", 429, loginBody());
    BOOST_CHECK_EQUAL(limited["error"]["code"].get<std::string>(), "RATE_LIMITED");
    BOOST_CHECK(!limited.contains("access_token"));
}

// HTTP 清理期间仍须等待验密退出并持有实例锁。
BOOST_AUTO_TEST_CASE(http_cleanup_waits_for_password_exit_and_keeps_real_lease) {
    Fixture f;
    f.start([&]() -> Result<PasswordWorkerResources> {
        auto resources = makeInstancePasswordResources();
        if (!resources) return resources.error();
        resources.value().hasher = std::make_unique<Hasher>(std::move(resources.value().hasher), f.gate);
        return std::move(resources).value();
    });
    Client client(*f.server->port());
    client.send(request("POST", "/api/v1/auth/sessions", loginBody()));
    BOOST_REQUIRE(drive(f.loop, [&] { return f.gate.entered.load(); }));
    // 密码运行期间真实 HTTP / metadata 请求仍有进展。
    f.call("GET", "/api/v1/users/me", 401, nullptr, std::string(43, 'A'));
    f.server->requestStop();
    f.server->requestStop();
    BOOST_REQUIRE(drive(f.loop, [&] { client.read(); return client.eof; }));
    BOOST_CHECK(f.server->state() == RuntimeState::Stopping);
    f.locked();
    f.gate.release();
    BOOST_REQUIRE(drive(f.loop, [&] { return f.server->state() == RuntimeState::Stopped; }));
    BOOST_CHECK_EQUAL(f.server->metadataSnapshot().outstanding, 0);
    f.locked();
    BOOST_CHECK(client.bytes.find("access_token") == std::string::npos);
    f.server.reset();
    {
        auto held = prepareContentInstance(f.root);
        BOOST_REQUIRE(held);
        auto resources = makeInstanceMetadataResources(*held.value().lease, *held.value().protection);
        BOOST_REQUIRE(resources);
        auto read = resources.value().metadata->beginRead();
        BOOST_REQUIRE(read);
        auto user = read.value()->users().findPassword(LoginName::parse("administrator").value());
        BOOST_REQUIRE(user && user.value());
        auto count = read.value()->sessions().countActive(user.value()->userId, resources.value().clock->now());
        BOOST_REQUIRE(count);
        BOOST_CHECK_EQUAL(count.value().value(), 0);
    }
    auto locks = system::makeLinuxInstanceLockProvider();
    BOOST_REQUIRE(locks);
    BOOST_REQUIRE(locks.value()->acquire(f.root));
}

// 登录实际提交但确认丢失时不返回令牌也不重试。
BOOST_AUTO_TEST_CASE(committed_login_with_unknown_confirmation_returns_no_token_and_is_not_retried) {
    Fixture f;
    f.start({}, true);
    auto result = f.call("POST", "/api/v1/auth/sessions", 500, loginBody());
    BOOST_CHECK_EQUAL(result["error"]["code"].get<std::string>(), "COMMIT_OUTCOME_UNKNOWN");
    BOOST_CHECK(!result.contains("access_token"));
    f.stop();
    auto held = prepareContentInstance(f.root);
    BOOST_REQUIRE(held);
    auto r = makeInstanceMetadataResources(*held.value().lease, *held.value().protection);
    BOOST_REQUIRE(r);
    auto read = r.value().metadata->beginRead();
    BOOST_REQUIRE(read);
    auto user = read.value()->users().findPassword(LoginName::parse("administrator").value());
    BOOST_REQUIRE(user && user.value());
    auto sessions = read.value()->sessions().countActive(user.value()->userId, r.value().clock->now());
    BOOST_REQUIRE(sessions);
    BOOST_CHECK_EQUAL(sessions.value().value(), 1);
}

namespace {
std::string condition(const Json& user) { return "If-Match: \"user-" + user["id"].get<std::string>() + "-" + user["revision"].get<std::string>() + "\"\r\n"; }
Json passwordChange() { return { { "current_password", "fixture-password-only" }, { "new_password", "new-fixture-password" } }; }
}  // namespace

// 改密等待期间需复核账户版本，停机仍须保留锁。
BOOST_AUTO_TEST_CASE(account_http_password_gate_rechecks_revision_and_shutdown_keeps_lease) {
    Fixture f;
    f.start();
    const auto token = f.login();
    auto user = f.call("GET", "/api/v1/users/me", 200, nullptr, token);
    f.stop();
    f.start([&]() -> Result<PasswordWorkerResources> {
        auto resources = makeInstancePasswordResources();
        if (!resources) return resources.error();
        resources.value().hasher = std::make_unique<Hasher>(std::move(resources.value().hasher), f.gate);
        return std::move(resources).value();
    });
    Client change(*f.server->port());
    change.send(request("POST", "/api/v1/users/me/password", passwordChange(), token, condition(user)));
    BOOST_REQUIRE(drive(f.loop, [&] { return f.gate.entered.load(); }));
    // 同一真实 metadata worker 在改密计算被门控时仍可提交资料更新。
    auto renamed = f.call("PATCH", "/api/v1/users/me", 200, { { "display_name", "renamed" } }, token, condition(user));
    f.gate.release();
    BOOST_REQUIRE(drive(f.loop, [&] {change.read();return change.eof; }));
    BOOST_CHECK(change.bytes.find("HTTP/1.1 412 ") == 0);
    BOOST_CHECK(change.bytes.find("PRECONDITION_FAILED") != std::string::npos);
    f.call("GET", "/api/v1/users/me", 200, nullptr, token);
    f.gate.entered = false;
    {
        std::lock_guard<std::mutex> lock(f.gate.mutex);
        f.gate.released = false;
    }
    Client pending(*f.server->port());
    pending.send(request("POST", "/api/v1/users/me/password", passwordChange(), token, condition(renamed)));
    BOOST_REQUIRE(drive(f.loop, [&] { return f.gate.entered.load(); }));
    f.server->requestStop();
    BOOST_REQUIRE(drive(f.loop, [&] {pending.read();return pending.eof; }));
    BOOST_CHECK(f.server->state() == RuntimeState::Stopping);
    f.locked();
    f.gate.release();
    BOOST_REQUIRE(drive(f.loop, [&] { return f.server->state() == RuntimeState::Stopped; }));
    f.locked();
    f.server.reset();
    f.start();
    f.call("GET", "/api/v1/users/me", 200, nullptr, token);
}

// 先核实身份再判断条件，改密提交未知须准确返回。
BOOST_AUTO_TEST_CASE(account_http_authorization_before_binding_and_unknown_password_commit) {
    Fixture f;
    f.start();
    const auto admin = f.login();
    auto invite = f.call("POST", "/api/v1/admin/invites", 201, Json::object(), admin)["token"].get<std::string>();
    auto user = f.call("POST", "/api/v1/auth/register", 201, registration("alice", invite));
    const auto alice = f.login("alice");
    const auto other = "10000000-0000-4000-8000-000000000099";
    auto rejected = f.call("PATCH", std::string("/api/v1/admin/users/") + other, 403, { { "enabled", false } }, alice, condition(user));
    BOOST_CHECK_EQUAL(rejected["error"]["code"].get<std::string>(), "FORBIDDEN");
    f.call("PATCH", std::string("/api/v1/admin/users/") + other, 404, { { "enabled", false } }, admin, condition(user));
    auto wrong = "If-Match: \"quota-space-10000000-0000-4000-8000-000000000099-1\"\r\n";
    f.call("PATCH", "/api/v1/users/me", 412, { { "display_name", "unused" } }, alice, wrong);
    auto before = f.call("GET", "/api/v1/users/me", 200, nullptr, alice);
    f.stop();
    f.start({}, true);
    auto uncertain = f.call("POST", "/api/v1/users/me/password", 500, passwordChange(), alice, condition(before));
    BOOST_CHECK_EQUAL(uncertain["error"]["code"].get<std::string>(), "COMMIT_OUTCOME_UNKNOWN");
    f.call("GET", "/api/v1/users/me", 401, nullptr, alice);
    f.stop();
    f.start();
    auto login = loginBody("alice");
    login["password"] = "new-fixture-password";
    auto confirmed = f.call("POST", "/api/v1/auth/sessions", 201, login);
    BOOST_CHECK(confirmed.contains("access_token"));
    auto after = f.call("GET", "/api/v1/users/me", 200, nullptr, confirmed["access_token"].get<std::string>());
    BOOST_CHECK_EQUAL(std::stoll(after["revision"].get<std::string>()), std::stoll(before["revision"].get<std::string>()) + 1);
}

// 时钟回拨后的账户响应仍可解析，重启后资料一致。
BOOST_AUTO_TEST_CASE(account_rollback_http_response_is_client_valid_and_survives_restart) {
    Fixture f;
    UtcTime created;
    {
        auto held = prepareContentInstance(f.root);
        BOOST_REQUIRE(held);
        auto resources = makeInstanceMetadataResources(*held.value().lease, *held.value().protection);
        BOOST_REQUIRE(resources);
        auto tx = resources.value().metadata->beginRead();
        BOOST_REQUIRE(tx);
        auto password = tx.value()->users().findPassword(LoginName::parse("administrator").value());
        BOOST_REQUIRE(password && password.value());
        auto user = tx.value()->users().find(password.value()->userId);
        BOOST_REQUIRE(user && user.value());
        created = user.value()->createdAt;
    }
    const auto base = created.time_since_epoch().count();
    f.controlledUtc = std::make_shared<std::atomic<std::int64_t>>(base + 2000000);
    f.start();
    auto token = f.login();
    auto user = f.call("GET", "/api/v1/users/me", 200, nullptr, token);
    const auto instanceId = user.at("instance_id");
    std::string latestTime;
    // 前进、早于创建、重启后仍早于上次进度；检查真实响应中的版本、时间和用户标识。
    for (int step = 0; step < 3; ++step) {
        if (step == 1) f.controlledUtc->store(base - 1);
        if (step == 2) {
            f.stop();
            f.controlledUtc->store(base + 1000000);
            f.start();
        }
        auto wire = f.exchange(request("PATCH", "/api/v1/users/me", { { "display_name", "Clock name " + std::to_string(step) } }, token, condition(user)));
        BOOST_REQUIRE(wire.find("HTTP/1.1 200 ") == 0);
        auto split = wire.find("\r\n\r\n");
        BOOST_REQUIRE(split != std::string::npos);
        const auto previous = user;
        user = Json::parse(wire.substr(split + 4));
        const auto headers = wire.substr(0, split + 2);
        const std::string prefix = "\r\nx-request-id: ";
        const auto start = headers.find(prefix);
        BOOST_REQUIRE(start != std::string::npos);
        const auto value = start + prefix.size();
        const auto requestId = headers.substr(value, headers.find("\r\n", value) - value);
        auto parsed = RequestId::parse(requestId);
        BOOST_REQUIRE(parsed && parsed.value().toString() == requestId);
        BOOST_CHECK(headers.find("\r\ncontent-type: application/json") != std::string::npos);
        const auto tag = "\"user-" + user.at("id").get<std::string>() + "-" + user.at("revision").get<std::string>() + "\"";
        BOOST_CHECK(headers.find("\r\netag: " + tag + "\r\n") != std::string::npos);
        BOOST_CHECK(user.at("id") == previous.at("id"));
        BOOST_CHECK(user.at("created_at") == previous.at("created_at"));
        BOOST_CHECK_EQUAL(user.at("display_name"), "Clock name " + std::to_string(step));
        BOOST_CHECK_EQUAL(std::stoll(user.at("revision").get<std::string>()), std::stoll(previous.at("revision").get<std::string>()) + 1);
        BOOST_CHECK(user.at("updated_at").get<std::string>() >= user.at("created_at").get<std::string>());
        if (step == 0) latestTime = user["updated_at"].get<std::string>();
        BOOST_CHECK_EQUAL(user["updated_at"].get<std::string>(), latestTime);
        auto stored = f.call("GET", "/api/v1/users/me", 200, nullptr, token);
        BOOST_CHECK(stored.at("instance_id") == instanceId);
        BOOST_CHECK(!user.contains("instance_id"));
        stored.erase("instance_id");
        BOOST_CHECK(stored == user);
    }
}

// 重启保留邀请，删除的记录从各页消失。
BOOST_AUTO_TEST_CASE(invites_survive_restart_and_deleted_rows_leave_all_pages) {
    Fixture f;
    const std::string base = "/api/v1/admin/invites";
    const auto now = std::chrono::duration_cast<std::chrono::microseconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
    f.controlledUtc = std::make_shared<std::atomic<std::int64_t>>(now);
    f.start();
    auto admin = f.login();
    auto first = f.call("POST", base, 201, { { "max_uses", 2 } }, admin);
    const auto token = first.at("token").get<std::string>();
    first.clear();
    f.stop();
    f.start();
    auto page = f.call("GET", base + "?limit=1", 200, nullptr, admin);
    BOOST_REQUIRE_EQUAL(page.at("items").size(), 1U);
    BOOST_CHECK(page.dump().find(token) == std::string::npos);
    auto id = page.at("items").at(0).at("id").get<std::string>();
    auto path = base + "/" + id;
    auto reveal = [&](int used) {
        auto result = f.call("POST", path + "/reveal", 200, Json::object(), admin);
        BOOST_CHECK(result.at("token") == token);
        BOOST_CHECK(result.at("invite").at("used_count") == used);
    };
    reveal(0);
    reveal(0);
    f.call("POST", "/api/v1/auth/register", 201, registration("first_user", token));
    reveal(1);
    auto member = f.login("first_user");
    f.call("POST", path + "/reveal", 403, Json::object(), member);
    f.call("DELETE", path + "/history", 403, nullptr, member);
    f.call("POST", "/api/v1/auth/register", 201, registration("second_user", token));
    reveal(2);
    f.call("POST", "/api/v1/auth/register", 409, registration("too_late", token));
    f.call("DELETE", path + "/history", 204, nullptr, admin);
    f.call("DELETE", path + "/history", 404, nullptr, admin);
    f.call("POST", path + "/reveal", 404, Json::object(), admin);
    f.call("POST", path + "/revoke", 404, nullptr, admin);
    auto create = [&](int seconds) {
        return f.call("POST", base, 201, { { "valid_for_seconds", seconds } }, admin);
    };
    auto expired = create(1);
    auto revoked = create(60);
    auto valid = create(60);
    auto key = [](const Json& invite) { return invite.at("invite").at("id").get<std::string>(); };
    f.call("POST", base + "/" + key(revoked) + "/revoke", 204, nullptr, admin);
    // 以持久化后的状态验证失效邀请，并将下一组注册与前面的认证限流窗口隔开。
    f.stop();
    f.start();
    f.controlledUtc->store(now + 1000000);
    for (const auto* item : { &expired, &revoked }) {
        auto shown = f.call("POST", base + "/" + key(*item) + "/reveal", 200, Json::object(), admin);
        BOOST_CHECK(shown.at("token") == item->at("token"));
        f.call("POST", "/api/v1/auth/register", 409, registration("unavailable", item->at("token")));
    }
    auto batch = [&](const std::vector<std::string>& ids, int expected) {
        Json items = Json::array();
        for (const auto& target : ids) items.push_back({ { "invite_id", target } });
        return f.call("POST", base + "/batch/delete", expected, { { "items", items } }, admin);
    };
    batch({ key(revoked), key(revoked) }, 400);
    auto results = batch({ key(revoked), key(valid), id, "00000000-0000-4000-8000-000000000009", key(expired) }, 200).at("items");
    BOOST_REQUIRE_EQUAL(results.size(), 5U);
    BOOST_CHECK(results[0]["outcome"] == "SUCCEEDED");
    BOOST_CHECK(results[1]["outcome"] == "SUCCEEDED");
    BOOST_CHECK(results[2]["code"] == "NOT_FOUND");
    BOOST_CHECK(results[3]["code"] == "NOT_FOUND");
    BOOST_CHECK(results[4]["outcome"] == "SUCCEEDED");
    f.controlledUtc->store(now);
    f.stop();
    f.start();
    f.call("POST", "/api/v1/auth/register", 409, registration("rollback_user", expired.at("token")));
    f.call("POST", "/api/v1/auth/register", 409, registration("deleted_user", valid.at("token")));
    auto list = f.call("GET", base + "?limit=1&sort_by=used_count&sort_order=asc", 200, nullptr, admin);
    BOOST_CHECK(list.at("items").empty());
    BOOST_CHECK(list.at("next_cursor").is_null());
    f.call("DELETE", path + "/history", 404, nullptr, admin);
}

// 邀请审计提交未知时不得返回秘密或重放批次。
BOOST_AUTO_TEST_CASE(invite_unknown_audit_commit_never_releases_a_secret_or_replays_the_batch) {
    Fixture f;
    f.start();
    auto admin = f.login();
    const std::string base = "/api/v1/admin/invites";
    auto revoked = [&] {
        auto reply = f.call("POST", base, 201, Json::object(), admin);
        auto id = reply.at("invite").at("id").get<std::string>();
        f.call("POST", base + "/" + id + "/revoke", 204, nullptr, admin);
        return id;
    };
    auto first = revoked();
    auto second = revoked();
    f.stop();
    f.start({}, true);
    auto failure = f.call("POST", base + "/" + first + "/reveal", 500, Json::object(), admin);
    BOOST_CHECK(failure.at("error").at("code") == "COMMIT_OUTCOME_UNKNOWN");
    BOOST_CHECK(failure.dump().find("anof_invite_") == std::string::npos);
    f.stop();
    f.start({}, true);
    Json items = Json::array({ { { "invite_id", first } }, { { "invite_id", second } } });
    auto reply = f.call("POST", base + "/batch/delete", 200, { { "items", items } }, admin);
    BOOST_CHECK(reply.at("items").at(0).at("outcome") == "UNKNOWN");
    BOOST_CHECK(reply.at("items").at(1).at("outcome") == "NOT_EXECUTED");
    f.call("POST", base + "/" + first + "/reveal", 404, Json::object(), admin);
    f.call("POST", base + "/" + second + "/reveal", 200, Json::object(), admin);
}

// 资源查询要求管理员权限，重启前沿用已加载配置。
BOOST_AUTO_TEST_CASE(resource_routes_enforce_admin_and_use_loaded_configuration_until_restart) {
    const std::string defaults = "/api/v1/admin/quota-defaults";
    const std::string limits = "/api/v1/admin/overview", runtime = "/api/v1/admin/runtime";
    TransferPolicySettings policy;
    policy.instanceMax = TransferCount::from(3).value();
    policy.defaultUploads = TransferCount::from(9).value();
    policy.totalRates.download = TransferRate::from(345).value();
    Fixture f(1048576, false, "127.0.0.1", 32, policy);
    f.start();
    auto admin = f.login();
    auto invite = f.call("POST", "/api/v1/admin/invites", 201, Json::object(), admin);
    f.call("POST", "/api/v1/auth/register", 201, registration("reader", invite["token"]));
    auto member = f.login("reader");
    for (const auto& route : { defaults, limits, runtime }) {
        BOOST_CHECK(f.call("GET", route, 401)["error"]["code"] == "UNAUTHENTICATED");
        BOOST_CHECK(f.call("GET", route, 403, nullptr, member)["error"]["code"] == "FORBIDDEN");
    }
    const auto response = f.exchange(request("GET", defaults, nullptr, admin));
    BOOST_REQUIRE(response.find("HTTP/1.1 200 ") == 0);
    const auto start = response.find("etag: \"qd.");
    BOOST_REQUIRE(start != std::string::npos);
    const auto tag = response.substr(start + 6, response.find("\r\n", start) - start - 6);
    auto body = f.call("GET", defaults, 200, nullptr, admin);
    const Json quota{ { "bytes", "1099511627776" }, { "nodes", "100" } };
    BOOST_CHECK(body.at("private") == quota && body.at("contribution") == quota);
    auto changed = body;
    changed["private"]["bytes"] = "0";
    BOOST_CHECK(f.call("PUT", defaults, 428, changed, admin)["error"]["code"] == "PRECONDITION_REQUIRED");
    BOOST_CHECK(f.call("PUT", defaults, 200, changed, admin, "If-Match: " + tag + "\r\n") == changed);
    f.call("PUT", defaults, 412, body, admin, "If-Match: " + tag + "\r\n");
    BOOST_CHECK(f.call("GET", defaults, 200, nullptr, admin) == changed);
    auto audit = f.call("GET", "/api/v1/admin/audit-events?type=quota_defaults_changed", 200, nullptr, admin);
    BOOST_REQUIRE_EQUAL(audit.at("items").size(), 1U);
    const auto& change = audit.at("items").at(0).at("details");
    BOOST_CHECK(change.at("before") == body);
    BOOST_CHECK(change.at("after") == changed);
    auto overview = f.call("GET", limits, 200, nullptr, admin);
    BOOST_CHECK(overview.at("quota_defaults") == changed);
    BOOST_CHECK(overview.at("transfer_rate_defaults") == f.call("GET", "/api/v1/admin/transfer-rate-defaults", 200, nullptr, admin));
    BOOST_CHECK(overview.at("users").at("registered") == 2);
    BOOST_CHECK(overview.at("shares").at("active") == 0);
    auto usage = f.call("GET", runtime, 200, nullptr, admin);
    for (auto key : { "concurrent_uploads", "concurrent_downloads", "anonymous_downloads" })
        BOOST_CHECK(overview.at("runtime").at(key) == 0 && usage.at(key) == 0);
    auto before = overview.at("transfer_limits");
    BOOST_REQUIRE_EQUAL(before.size(), 15U);
    BOOST_CHECK(before.at("max_concurrent_uploads_total") == 3);
    BOOST_CHECK(before.at("default_concurrent_uploads") == 9);
    BOOST_CHECK(before.at("max_download_rate_kib_s_total") == 345);
    const auto path = f.root / ".anof/config.toml";
    {
        std::ifstream input(path);
        std::string config((std::istreambuf_iterator<char>(input)), {});
        const std::string old = "max_concurrent_uploads_total = 3";
        auto pos = config.find(old);
        BOOST_REQUIRE(pos != std::string::npos);
        config.replace(pos, old.size(), "max_concurrent_uploads_total = 7");
        std::ofstream output(path);
        output << config;
        output.close();
        BOOST_REQUIRE(output);
    }
    BOOST_CHECK(f.call("GET", limits, 200, nullptr, admin).at("transfer_limits") == before);
    f.stop();
    f.start();
    before["max_concurrent_uploads_total"] = 7;
    BOOST_CHECK(f.call("GET", limits, 200, nullptr, admin).at("transfer_limits") == before);
    BOOST_CHECK(f.call("GET", defaults, 200, nullptr, admin) == changed);
}
