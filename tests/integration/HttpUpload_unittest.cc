// 验证上传请求、内容确认、重启恢复与流并发边界。

#define BOOST_TEST_MODULE HttpUploadIntegration
#include <tests/integration/ContentRuntimeFixture.h>
#include <tests/integration/HttpInstanceFixture.h>

#include <fstream>

namespace {
Json privateSpace(Fixture& f, const std::string& token) {
    const auto spaces = f.call("GET", "/api/v1/spaces", 200, nullptr, token);
    for (const auto& space : spaces["items"])
        if (space["kind"] == "private") return space;
    throw std::runtime_error("private space missing");
}
Json creation(const Json& space, unsigned key, std::size_t length, std::string name = "file") {
    char uuid[37];
    std::snprintf(uuid, sizeof uuid, "10000000-0000-4000-8000-%012x", key);
    return { { "client_upload_id", uuid }, { "space_id", space["id"] }, { "parent_id", space["root_node_id"] }, { "name", name }, { "length", std::to_string(length) } };
}
std::string path(const Json& upload) { return "/api/v1/uploads/" + upload["id"].get<std::string>(); }
std::string patchHead(const Json& upload, const std::string& token, unsigned offset, std::size_t count) {
    return "PATCH " + path(upload) + " HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\nAuthorization: Bearer " + token +
           "\r\nContent-Type: application/offset+octet-stream\r\nUpload-Offset: " + std::to_string(offset) +
           "\r\nContent-Length: " + std::to_string(count) + "\r\n\r\n";
}
void status(const std::string& wire, int expected) {
    BOOST_REQUIRE_MESSAGE(wire.find("HTTP/1.1 " + std::to_string(expected) + " ") == 0, wire);
}
Json payload(const std::string& wire) { return Json::parse(wire.substr(wire.find("\r\n\r\n") + 4)); }
Json awaitState(Fixture& f, const Json& upload, const std::string& token, const std::string& state) {
    // 有界状态观察；不重发写请求，不以重跑失败用例掩盖问题。
    for (unsigned i = 0; i < 200; ++i) {
        auto value = f.call("GET", path(upload), 200, nullptr, token);
        if (value["state"] == state) return value;
    }
    throw std::runtime_error("upload state did not converge");
}
std::filesystem::path temporary(Fixture& f, const Json& upload) {
    return f.root / ".anof/uploads" / (upload["id"].get<std::string>() + ".part");
}
void prefixWritten(Fixture& f, const Json& upload) {
    BOOST_REQUIRE(drive(f.loop, [&] {
        std::error_code error;
        auto size = std::filesystem::file_size(temporary(f, upload), error);
        return !error && size == 1;
    }));
}
}  // namespace

// 发布后核对文件原文与账本，重启后仍可读取。
BOOST_AUTO_TEST_CASE(upload_http_publishes_real_bytes_accounting_and_survives_restart) {
    Fixture f;
    f.start();
    auto token = f.login();
    auto space = privateSpace(f, token);
    std::string bytes(100000, 'x');
    bytes.front() = 'a';
    bytes.back() = 'z';
    auto input = creation(space, 1, bytes.size());
    auto upload = f.call("POST", "/api/v1/uploads", 201, input, token);
    BOOST_CHECK(f.call("POST", "/api/v1/uploads", 200, input, token)["id"] == upload["id"]);
    auto storage = f.call("GET", "/api/v1/admin/storage", 200, nullptr, token);
    BOOST_CHECK_EQUAL(storage["reserved_bytes"].get<std::string>(), "100000");
    auto head = f.exchange(request("HEAD", path(upload), nullptr, token));
    status(head, 200);
    BOOST_CHECK(head.find("upload-offset: 0\r\n") != std::string::npos);
    BOOST_CHECK(head.find("content-type:") == std::string::npos);
    BOOST_CHECK(head.find("content-length:") == std::string::npos);
    BOOST_CHECK(head.substr(head.find("\r\n\r\n") + 4).empty());
    auto patched = f.exchange(patchHead(upload, token, 0, bytes.size()) + bytes);
    status(patched, 204);
    BOOST_CHECK(patched.find("upload-offset: 100000\r\n") != std::string::npos);
    auto mismatch = f.exchange(patchHead(upload, token, 0, 1) + "x");
    status(mismatch, 409);
    BOOST_CHECK_EQUAL(payload(mismatch)["error"]["details"]["offset"].get<std::string>(), "100000");
    f.stop();
    f.start();
    BOOST_CHECK_EQUAL(f.call("GET", path(upload), 200, nullptr, token)["offset"].get<std::string>(), "100000");
    f.call("POST", path(upload) + "/complete", 202, Json::object(), token);
    auto completed = awaitState(f, upload, token, "COMPLETED");
    BOOST_CHECK(f.call("POST", path(upload) + "/complete", 200, Json::object(), token)["result_node_id"] == completed["result_node_id"]);
    auto node = f.call("GET", "/api/v1/nodes/" + completed["result_node_id"].get<std::string>(), 200, nullptr, token);
    BOOST_CHECK_EQUAL(node["kind"].get<std::string>(), "file");
    storage = f.call("GET", "/api/v1/admin/storage", 200, nullptr, token);
    BOOST_CHECK_EQUAL(storage["retained_bytes"].get<std::string>(), "100000");
    BOOST_CHECK_EQUAL(storage["reserved_bytes"].get<std::string>(), "0");
    auto after = privateSpace(f, token);
    BOOST_CHECK_EQUAL(after["quota"]["used"]["bytes"].get<std::string>(), "100000");
    BOOST_CHECK_EQUAL(after["quota"]["used"]["nodes"].get<std::string>(), "2");
    f.stop();
    {
        auto held = prepareContentInstance(f.root);
        BOOST_REQUIRE(held);
        auto resources = makeInstanceMetadataResources(*held.value().lease, *held.value().protection);
        BOOST_REQUIRE(resources);
        auto& store = dynamic_cast<TransferMetadataStore&>(*resources.value().metadata);
        auto read = store.beginTransferRead();
        BOOST_REQUIRE(read);
        auto blob = read.value()->blobs().findByNode(NodeId::parse(completed["result_node_id"].get<std::string>()).value());
        BOOST_REQUIRE(blob && blob.value());
        BOOST_CHECK_EQUAL(blob.value()->sha256.toString(), completed["actual_sha256"].get<std::string>());
        std::ifstream file(f.root / ".anof" / blob.value()->storageKey(), std::ios::binary);
        std::string actual((std::istreambuf_iterator<char>(file)), {});
        BOOST_CHECK(actual == bytes);
        BOOST_CHECK(!std::filesystem::exists(temporary(f, upload)));
        read.value().reset();
        resources.value().metadata.reset();
    }
    f.start();
    BOOST_CHECK(f.call("GET", path(upload), 200, nullptr, token)["state"] == "COMPLETED");
}

// 上传分页与取消受账户隔离，预算变更需带有效条件。
BOOST_AUTO_TEST_CASE(upload_http_isolation_pagination_cancel_and_storage_conditions) {
    Fixture f;
    f.start();
    auto admin = f.login();
    auto invite = f.call("POST", "/api/v1/admin/invites", 201, Json::object(), admin);
    f.call("POST", "/api/v1/auth/register", 201, registration("alice", invite["token"]));
    auto alice = f.login("alice");
    auto space = privateSpace(f, alice);
    auto first = f.call("POST", "/api/v1/uploads", 201, creation(space, 1, 3), alice);
    auto second = f.call("POST", "/api/v1/uploads", 201, creation(space, 2, 4, "other"), alice);
    f.call("GET", path(first), 404, nullptr, admin);
    auto hidden = f.exchange(patchHead(first, admin, 99, 1) + "x");
    status(hidden, 404);
    BOOST_CHECK(payload(hidden)["error"]["details"].empty());
    f.call("GET", "/api/v1/admin/storage", 403, nullptr, alice);
    auto page = f.call("GET", "/api/v1/uploads?limit=1", 200, nullptr, alice);
    BOOST_REQUIRE(!page["next_cursor"].is_null());
    auto cursor = page["next_cursor"].get<std::string>();
    auto next = f.call("GET", "/api/v1/uploads?limit=1&cursor=" + cursor, 200, nullptr, alice);
    BOOST_CHECK(next["items"][0]["id"] != page["items"][0]["id"]);
    f.call("GET", "/api/v1/uploads?cursor=" + cursor, 400, nullptr, admin);
    auto tampered = cursor;
    auto tagIndex = tampered.find('.') + 1;
    BOOST_REQUIRE(tagIndex > 0 && tagIndex < tampered.size());
    tampered[tagIndex] = tampered[tagIndex] == 'a' ? 'b' : 'a';
    f.call("GET", "/api/v1/uploads?limit=1&cursor=" + tampered, 400, nullptr, alice);
    f.call("GET", "/api/v1/uploads?limit=2&cursor=" + cursor, 400, nullptr, alice);
    f.call("GET", "/api/v1/uploads?limit=1&sort_by=name&cursor=" + cursor, 400, nullptr, alice);
    auto sorted = f.call("GET", "/api/v1/uploads?limit=1&sort_by=name&sort_order=asc", 200, nullptr, alice);
    BOOST_CHECK(sorted["items"][0]["id"] == first["id"]);
    f.call("PUT", path(first) + "/history", 409, { { "hidden", true } }, alice);
    f.call("PUT", path(first) + "/history", 404, { { "hidden", true } }, admin);

    auto filtered = f.call("GET", "/api/v1/uploads?client_upload_id=" + first["client_upload_id"].get<std::string>(), 200, nullptr, alice);
    BOOST_REQUIRE_EQUAL(filtered["items"].size(), 1);
    BOOST_CHECK(filtered["items"][0]["id"] == first["id"]);
    auto storageWire = f.exchange(request("GET", "/api/v1/admin/storage", nullptr, admin));
    status(storageWire, 200);
    auto tagStart = storageWire.find("etag: ");
    BOOST_REQUIRE(tagStart != std::string::npos);
    tagStart += 6;
    auto tag = "If-Match: " + storageWire.substr(tagStart, storageWire.find("\r\n", tagStart) - tagStart) + "\r\n";
    f.call("PUT", "/api/v1/admin/storage", 428, { { "content_budget_bytes", "100" } }, admin);
    f.call("PUT", "/api/v1/admin/storage", 403, { { "content_budget_bytes", "100" } }, alice, tag);
    f.call("PUT", "/api/v1/admin/storage", 409, { { "content_budget_bytes", "6" } }, admin, tag);
    f.call("PUT", "/api/v1/admin/storage", 200, { { "content_budget_bytes", "100" } }, admin, tag);
    f.call("PUT", "/api/v1/admin/storage", 412, { { "content_budget_bytes", "200" } }, admin, tag);
    f.call("DELETE", path(first), 204, nullptr, alice);
    f.call("DELETE", path(first), 204, nullptr, alice);
    f.call("DELETE", path(second), 204, nullptr, alice);
    auto concealed = f.call("PUT", path(first) + "/history", 200, { { "hidden", true } }, alice);
    BOOST_CHECK(f.call("PUT", path(first) + "/history", 200, { { "hidden", true } }, alice) == concealed);
    auto visible = f.call("GET", "/api/v1/uploads", 200, nullptr, alice);
    BOOST_REQUIRE_EQUAL(visible["items"].size(), 1);
    BOOST_CHECK(visible["items"][0]["id"] == second["id"]);
    auto lookup = f.call("GET", "/api/v1/uploads?client_upload_id=" + first["client_upload_id"].get<std::string>(), 200, nullptr, alice);
    BOOST_CHECK(lookup["items"][0]["history_hidden_at"] == concealed["hidden_at"]);
    auto replay = f.call("POST", "/api/v1/uploads", 200, creation(space, 1, 3), alice);
    BOOST_CHECK(replay["id"] == first["id"]);
    BOOST_CHECK(replay["original_parent_id"] == first["parent_id"]);
    BOOST_CHECK(replay["history_hidden_at"] == concealed["hidden_at"]);

    f.stop();
    f.start();
    BOOST_CHECK_EQUAL(f.call("GET", "/api/v1/admin/storage", 200, nullptr, admin)["reserved_bytes"].get<std::string>(), "0");
    BOOST_CHECK(!std::filesystem::exists(temporary(f, first)));
    status(f.exchange(patchHead(first, alice, 0, 1) + "x"), 410);
}

// 追加提交结果未知后按持久偏移恢复。
BOOST_AUTO_TEST_CASE(upload_http_unknown_patch_commit_recovers_authoritative_offset) {
    for (bool committed : { false, true }) {
        Fixture f;
        f.start({}, false, true);
        auto token = f.login();
        auto upload = f.call("POST", "/api/v1/uploads", 201, creation(privateSpace(f, token), 1, 3), token);
        f.transferFault.afterCommit = committed;
        f.transferFault.armed = true;
        auto result = f.exchange(patchHead(upload, token, 0, 3) + "abc");
        status(result, 500);
        BOOST_CHECK_EQUAL(payload(result)["error"]["code"].get<std::string>(), "COMMIT_OUTCOME_UNKNOWN");
        BOOST_CHECK_EQUAL(f.transferFault.calls.load(), 1);
        auto state = f.call("GET", path(upload), 200, nullptr, token);
        BOOST_CHECK_EQUAL(state["offset"].get<std::string>(), committed ? "3" : "0");
        f.stop();
        f.start();
        BOOST_CHECK_EQUAL(std::filesystem::file_size(temporary(f, upload)), committed ? 3 : 0);
        BOOST_CHECK_EQUAL(f.call("GET", path(upload), 200, nullptr, token)["offset"].get<std::string>(), committed ? "3" : "0");
    }
}

// 宽限期内允许追加结束，完成后工作线程退出并释放实例锁。
BOOST_AUTO_TEST_CASE(upload_http_grace_finishes_patch_before_worker_exit_and_unlock) {
    Fixture f;
    f.start({}, false, false, 1);
    auto token = f.login();
    auto upload = f.call("POST", "/api/v1/uploads", 201, creation(privateSpace(f, token), 1, 3), token);
    Client client(*f.server->port());
    client.send(patchHead(upload, token, 0, 3) + "a");
    prefixWritten(f, upload);
    f.server->requestStop();
    f.locked();
    client.send("bc");
    BOOST_REQUIRE(drive(f.loop, [&] { client.read(); return client.eof; }));
    status(client.bytes, 204);
    BOOST_REQUIRE(drive(f.loop, [&] { return f.server->state() == RuntimeState::Stopped; }));
    f.locked();
    f.server.reset();
    f.start();
    BOOST_CHECK_EQUAL(f.call("GET", path(upload), 200, nullptr, token)["offset"].get<std::string>(), "3");
}

// 强制停机后恢复时移除未确认尾部，允许按原偏移继续。
BOOST_AUTO_TEST_CASE(upload_http_forced_stop_truncates_unconfirmed_tail_and_resumes) {
    Fixture f;
    f.start();
    auto token = f.login();
    auto upload = f.call("POST", "/api/v1/uploads", 201, creation(privateSpace(f, token), 1, 3), token);
    Client client(*f.server->port());
    client.send(patchHead(upload, token, 0, 3) + "a");
    prefixWritten(f, upload);
    f.server->requestStop();
    f.locked();
    BOOST_REQUIRE(drive(f.loop, [&] { client.read(); return client.eof; }));
    BOOST_CHECK(client.bytes.find("204") == std::string::npos);
    BOOST_REQUIRE(drive(f.loop, [&] { return f.server->state() == RuntimeState::Stopped; }));
    BOOST_CHECK_EQUAL(std::filesystem::file_size(temporary(f, upload)), 0);
    f.locked();
    f.server.reset();
    f.start();
    BOOST_CHECK_EQUAL(f.call("GET", path(upload), 200, nullptr, token)["offset"].get<std::string>(), "0");
    status(f.exchange(patchHead(upload, token, 0, 3) + "abc"), 204);
}

// 用户上传流名额用尽时返回限流。
BOOST_AUTO_TEST_CASE(upload_http_per_user_stream_limit_is_429) {
    Fixture f;
    f.start();
    auto token = f.login();
    auto space = privateSpace(f, token);
    auto a = f.call("POST", "/api/v1/uploads", 201, creation(space, 1, 3, "a"), token);
    auto b = f.call("POST", "/api/v1/uploads", 201, creation(space, 2, 3, "b"), token);
    auto c = f.call("POST", "/api/v1/uploads", 201, creation(space, 3, 3, "c"), token);
    Client one(*f.server->port()), two(*f.server->port());
    one.send(patchHead(a, token, 0, 3) + "a");
    prefixWritten(f, a);
    two.send(patchHead(b, token, 0, 3) + "b");
    prefixWritten(f, b);
    auto denied = f.exchange(patchHead(c, token, 0, 1) + "c");
    status(denied, 429);
    BOOST_CHECK_EQUAL(payload(denied)["error"]["code"].get<std::string>(), "UPLOAD_CONCURRENCY_LIMIT_REACHED");
    f.stop();
}

// 确认偏移前复核会话，已撤销的凭据不能推进上传。
BOOST_AUTO_TEST_CASE(upload_http_rechecks_revoked_session_before_offset_commit) {
    Fixture f;
    f.start();
    auto token = f.login();
    auto upload = f.call("POST", "/api/v1/uploads", 201, creation(privateSpace(f, token), 1, 3), token);
    Client client(*f.server->port());
    client.send(patchHead(upload, token, 0, 3) + "a");
    prefixWritten(f, upload);
    f.call("DELETE", "/api/v1/auth/session", 204, nullptr, token);
    client.send("bc");
    BOOST_REQUIRE(drive(f.loop, [&] { client.read(); return client.eof; }));
    status(client.bytes, 401);
    f.stop();
    f.start();
    token = f.login();
    BOOST_CHECK_EQUAL(f.call("GET", path(upload), 200, nullptr, token)["offset"].get<std::string>(), "0");
    BOOST_CHECK_EQUAL(std::filesystem::file_size(temporary(f, upload)), 0);
    status(f.exchange(patchHead(upload, token, 0, 3) + "abc"), 204);
    f.call("POST", path(upload) + "/complete", 202, Json::object(), token);
    const auto completed = awaitState(f, upload, token, "COMPLETED");
    BOOST_CHECK_EQUAL(completed["actual_sha256"].get<std::string>(),
                      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

static void checkRegistrationConflict(bool encrypted) {
    ContentFixture f(encrypted);
    {
        const auto config = f.root / ".anof/config.toml";
        std::ifstream input(config);
        std::string text((std::istreambuf_iterator<char>(input)), {});
        const std::string key = "max_active_uploads_per_user = ";
        auto pos = text.find(key);
        BOOST_REQUIRE(pos != std::string::npos);
        pos += key.size();
        text.replace(pos, text.find('\n', pos) - pos, "2");
        std::ofstream output(config);
        output << text;
        output.close();
        BOOST_REQUIRE(output);
    }
    f.start();
    auto token = f.login();
    auto space = privateSpace(f, token);
    f.call("POST", "/api/v1/nodes", 201, { { "space_id", space["id"] }, { "parent_id", space["root_node_id"] }, { "name", "folder" } }, token);
    const std::string uploads = "/api/v1/uploads";
    auto conflict = [&](const Json& cmd, const std::string& code) {
        auto wire = f.exchange(request("POST", uploads, cmd, token));
        status(wire, 409);
        BOOST_CHECK(wire.find("\r\nlocation:") == std::string::npos);
        auto body = payload(wire);
        BOOST_CHECK(body.at("error").at("code") == code);
        BOOST_CHECK(!body.contains("id"));
        BOOST_CHECK(body.at("error").at("details").empty());
    };
    conflict(creation(space, 1, 3, "folder"), "NAME_CONFLICT");
    BOOST_CHECK(std::filesystem::is_empty(f.root / ".anof/uploads"));
    BOOST_CHECK(f.call("GET", uploads, 200, nullptr, token)["items"].empty());
    BOOST_CHECK(f.call("GET", "/api/v1/admin/storage", 200, nullptr, token)["reserved_bytes"] == "0");
    auto first = f.call("POST", uploads, 201, creation(space, 1, 3), token);
    auto second = f.call("POST", uploads, 201, creation(space, 2, 3), token);
    conflict(creation(space, 1, 3, "folder"), "UPLOAD_KEY_CONFLICT");
    conflict(creation(space, 3, 3, "folder"), "NAME_CONFLICT");
    f.call("POST", uploads, 429, creation(space, 3, 3, "free"), token);
    auto invite = f.call("POST", "/api/v1/admin/invites", 201, Json::object(), token);
    f.call("POST", "/api/v1/auth/register", 201, registration("outsider", invite["token"]));
    f.call("POST", uploads, 404, creation(space, 3, 3, "folder"), f.login("outsider"));
    status(f.exchange(patchHead(first, token, 0, 3) + "one"), 204);
    status(f.exchange(patchHead(second, token, 0, 3) + "two"), 204);
    f.call("POST", path(first) + "/complete", 202, Json::object(), token);
    auto winner = awaitState(f, first, token, "COMPLETED");
    conflict(creation(space, 3, 3), "NAME_CONFLICT");
    BOOST_CHECK(f.call("POST", uploads, 200, creation(space, 1, 3), token)["id"] == first["id"]);
    f.call("POST", path(second) + "/complete", 202, Json::object(), token);
    // READY 也可能只是后台准备发布之前的中间状态。
    Json state;
    for (unsigned i = 0; i < 200; ++i) {
        state = f.call("GET", path(second), 200, nullptr, token);
        if (state.at("last_error") == "NAME_CONFLICT") break;
    }
    BOOST_REQUIRE(state.at("state") == "READY" && state.at("last_error") == "NAME_CONFLICT");
    f.stop();
    f.start();
    auto ready = f.call("GET", path(second), 200, nullptr, token);
    BOOST_CHECK(ready.at("offset") == "3" && ready.at("last_error") == "NAME_CONFLICT");
    f.call("POST", path(second) + "/complete", 202, { { "parent_id", space["root_node_id"] }, { "name", "other" } }, token);
    auto other = awaitState(f, second, token, "COMPLETED");
    BOOST_CHECK(other.at("result_node_id") != winner.at("result_node_id"));
    BOOST_CHECK(other.at("actual_sha256") == ready.at("actual_sha256"));
    BOOST_CHECK(other.at("actual_sha256") != winner.at("actual_sha256"));
    auto accounting = f.call("GET", "/api/v1/admin/storage", 200, nullptr, token);
    BOOST_CHECK(accounting.at("reserved_bytes") == "0");
    BOOST_CHECK(accounting.at("retained_bytes") == (encrypted ? "486" : "6"));
}

// 登记冲突及另选发布位置的结果在重启后保持。
BOOST_AUTO_TEST_CASE(registration_conflicts_and_ready_retarget_survive_restart) {
    for (bool encrypted : { false, true }) {
        BOOST_TEST_CONTEXT("encrypted=" << encrypted) { checkRegistrationConflict(encrypted); }
    }
}

// 加密内容按原文偏移传输，范围读取仍须验证内容。
BOOST_AUTO_TEST_CASE(content_protocol_keeps_logical_offsets_and_authenticates_ranges) {
    for (bool encrypted : { false, true }) {
        BOOST_TEST_CONTEXT("encrypted=" << encrypted) {
            ContentFixture f(encrypted);
            f.start();
            const auto token = f.login();
            const auto space = privateSpace(f, token);
            const std::string defaults = "/api/v1/admin/quota-defaults";
            const auto response = f.exchange(request("GET", defaults, nullptr, token));
            const auto start = response.find("etag: \"qd.");
            BOOST_REQUIRE(start != std::string::npos);
            const auto tag = response.substr(start + 6, response.find("\r\n", start) - start - 6);
            auto changed = f.call("GET", defaults, 200, nullptr, token);
            changed["private"]["bytes"] = "0";
            BOOST_CHECK(f.call("PUT", defaults, 200, changed, token, "If-Match: " + tag + "\r\n") == changed);
            f.call("PUT", defaults, 412, changed, token, "If-Match: " + tag + "\r\n");
            std::string data(100001, 'p');
            data[32768] = 'q';
            const auto input = creation(space, 74, data.size());
            const auto upload = f.call("POST", "/api/v1/uploads", 201, input, token);
            const auto cost = contentCharge(encrypted ? ContentFormat::XChaCha20Poly1305V1 : ContentFormat::Plain,
                                            FileLength::from(100001).value())
                                  .value();
            auto storage = f.call("GET", "/api/v1/admin/storage", 200, nullptr, token);
            BOOST_CHECK(storage["reserved_bytes"] == std::to_string(cost.reservation.value()));
            const auto part = f.root / ".anof/uploads" / (upload["id"].get<std::string>() + ".part");
            status(f.exchange(patchHead(upload, token, 0, 7) + data.substr(0, 7)), 204);
            status(f.exchange(patchHead(upload, token, 7, 12) + data.substr(7, 12)), 204);
            BOOST_CHECK_EQUAL(std::filesystem::exists(part.string() + ".a") +
                                  std::filesystem::exists(part.string() + ".b"),
                              encrypted ? 1 : 0);
            f.stop();
            if (encrypted) {
                f.writeKey('z');
                BOOST_CHECK(!prepareContentInstance(f.root));
                f.writeKey('k');
            }
            std::ofstream(part, std::ios::app) << "unconfirmed";
            f.start();
            BOOST_CHECK(f.call("GET", defaults, 200, nullptr, token) == changed);
            BOOST_CHECK(f.call("GET", path(upload), 200, nullptr, token)["offset"] == "19");
            status(f.exchange(patchHead(upload, token, 19, data.size() - 19) + data.substr(19)), 204);
            f.call("POST", path(upload) + "/complete", 202, Json::object(), token);
            auto done = awaitState(f, upload, token, "COMPLETED");
            const auto url = "/api/v1/nodes/" + done["result_node_id"].get<std::string>() + "/content";
            f.stop();
            f.start();
            storage = f.call("GET", "/api/v1/admin/storage", 200, nullptr, token);
            BOOST_CHECK(storage["retained_bytes"] == std::to_string(cost.retained.value()));
            BOOST_CHECK(storage["reserved_bytes"] == "0");
            f.call("POST", "/api/v1/uploads", 409, creation(space, 75, 1), token);
            auto head = f.exchange(request("HEAD", url, nullptr, token));
            status(head, 200);
            BOOST_CHECK(head.find("Content-Length: 100001\r\n") != std::string::npos);
            auto wire = f.exchange(request("GET", url, nullptr, token, "Range: bytes=32767-32769\r\n"));
            status(wire, 206);
            BOOST_CHECK(wire.substr(wire.find("\r\n\r\n") + 4) == "pqp");
            wire = f.exchange(request("GET", url, nullptr, token));
            status(wire, 200);
            BOOST_CHECK(wire.substr(wire.find("\r\n\r\n") + 4) == data);
            status(f.exchange(request("GET", url, nullptr, token, "Range: bytes=100001-\r\n")), 416);
            status(f.exchange(request("GET", url, nullptr, token, "If-None-Match: *\r\n")), 304);
            auto cancelled = f.call("POST", "/api/v1/uploads", 201, creation(space, 76, 32769, "cancel"), token);
            status(f.exchange(patchHead(cancelled, token, 0, 1) + "x"), 204);
            f.call("DELETE", path(cancelled), 204, nullptr, token);
            f.stop();
            f.start();
            storage = f.call("GET", "/api/v1/admin/storage", 200, nullptr, token);
            BOOST_CHECK(storage["reserved_bytes"] == "0");
            std::filesystem::path object;
            for (const auto& entry : std::filesystem::recursive_directory_iterator(f.root / ".anof/objects")) {
                if (!entry.is_regular_file()) continue;
                BOOST_REQUIRE(object.empty());
                object = entry.path();
            }
            BOOST_REQUIRE(!object.empty());
            BOOST_CHECK_EQUAL(std::filesystem::file_size(object), static_cast<std::uintmax_t>(cost.file.value()));
            if (encrypted) {
                std::fstream file(object, std::ios::binary | std::ios::in | std::ios::out);
                const auto pos = kContentHeaderBytes + kContentVersionBytes;
                file.seekg(pos);
                const auto byte = file.get();
                BOOST_REQUIRE(byte != EOF);
                file.seekp(pos);
                file.put(static_cast<char>(byte ^ 1));
                file.close();
                BOOST_REQUIRE(file);
                status(f.exchange(request("HEAD", url, nullptr, token)), 200);
                status(f.exchange(request("GET", url, nullptr, token, "Range: bytes=32768-32769\r\n")), 206);
                auto broken = f.exchange(request("GET", url, nullptr, token, "Range: bytes=0-15\r\n"));
                BOOST_CHECK(broken.find(std::string(16, 'p')) == std::string::npos);
                BOOST_CHECK(broken.find("HTTP/1.1 500 ") == 0 || broken.find("HTTP/1.1 206 ") == 0);
                if (broken.find("HTTP/1.1 206 ") == 0) BOOST_CHECK(broken.substr(broken.find("\r\n\r\n") + 4).empty());
            }
        }
    }
}

// 加密追加确认丢失后只采用权威检查点指向的尾槽。
BOOST_AUTO_TEST_CASE(encrypted_unknown_patch_preserves_only_the_authoritative_tail) {
    for (bool committed : { false, true }) {
        ContentFixture f(true);
        f.start({}, false, true);
        const auto token = f.login();
        const auto upload = f.call("POST", "/api/v1/uploads", 201, creation(privateSpace(f, token), 91, 6), token);
        status(f.exchange(patchHead(upload, token, 0, 1) + "a"), 204);
        f.transferFault.afterCommit = committed;
        f.transferFault.armed = true;
        auto result = f.exchange(patchHead(upload, token, 1, 2) + "bc");
        status(result, 500);
        BOOST_CHECK(payload(result)["error"]["code"] == "COMMIT_OUTCOME_UNKNOWN");
        BOOST_CHECK_EQUAL(f.transferFault.calls.load(), 1);
        auto offset = committed ? 3U : 1U;
        BOOST_CHECK(f.call("GET", path(upload), 200, nullptr, token)["offset"] == std::to_string(offset));
        const auto part = f.root / ".anof/uploads" / (upload["id"].get<std::string>() + ".part");
        BOOST_CHECK_EQUAL(std::filesystem::exists(part.string() + ".a"), !committed);
        BOOST_CHECK_EQUAL(std::filesystem::exists(part.string() + ".b"), committed);
        status(f.exchange(patchHead(upload, token, offset, 6 - offset) + std::string("abcdef").substr(offset)), 204);
        f.call("POST", path(upload) + "/complete", 202, Json::object(), token);
        auto done = awaitState(f, upload, token, "COMPLETED");
        auto wire = f.exchange(request("GET", "/api/v1/nodes/" + done["result_node_id"].get<std::string>() + "/content", nullptr, token));
        status(wire, 200);
        BOOST_CHECK(wire.substr(wire.find("\r\n\r\n") + 4) == "abcdef");
    }
}
