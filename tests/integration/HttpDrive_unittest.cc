// 验证文件管理和批量操作的 HTTP 回执与持久状态一致。

#define BOOST_TEST_MODULE HttpDriveIntegration
#include <anof/application/drive/MaintenanceService.h>
#include <tests/integration/ContentRuntimeFixture.h>
#include <tests/integration/DownloadFixture.h>
namespace {
std::string url(const Json& n) { return "/api/v1/nodes/" + n.at("id").get<std::string>(); }
std::string trashUrl(const Json& n) { return "/api/v1/trash/" + n.at("id").get<std::string>(); }
std::string match(const Json& n) { return "If-Match: " + n.at("etag").get<std::string>() + "\r\n"; }
Json space(Fixture& f, const std::string& token, const std::string& kind = "private") {
    const auto spaces = f.call("GET", "/api/v1/spaces", 200, nullptr, token);
    for (const auto& s : spaces["items"])
        if (s["kind"] == kind) return s;
    throw std::runtime_error("space missing");
}
Json mkdir(Fixture& f, const std::string& token, const Json& s, const std::string& name, std::string parent = {}) {
    auto created = f.call("POST", "/api/v1/nodes", 201,
                          { { "space_id", s["id"] }, { "parent_id", parent.empty() ? s["root_node_id"].get<std::string>() : parent }, { "name", name } }, token);
    return f.call("GET", url(created), 200, nullptr, token);
}
Json nodeView(Fixture& f, const std::string& token, const Json& n) { return f.call("GET", url(n), 200, nullptr, token); }
void code(const Json& j, const char* expected) { BOOST_CHECK_EQUAL(j.at("error").at("code").get<std::string>(), expected); }
std::string rawBody(const std::string& wire) {
    auto pos = wire.find("\r\n\r\n");
    BOOST_REQUIRE(pos != std::string::npos);
    return wire.substr(pos + 4);
}
void content(Fixture& f, const std::string& token, const Json& n, int expected) {
    auto wire = f.exchange(request("GET", url(n) + "/content", nullptr, token));
    BOOST_REQUIRE_MESSAGE(wire.find("HTTP/1.1 " + std::to_string(expected) + " ") == 0, wire);
    if (expected == 200) BOOST_CHECK_EQUAL(rawBody(wire), "abc");
}
std::int64_t revision(const Json& n) {
    auto tag = n.at("etag").get<std::string>();
    auto start = tag.rfind('-') + 1;
    return std::stoll(tag.substr(start, tag.size() - start - 1));
}
std::string wrongKind(const Json& n, bool trash = false) {
    auto tag = n.at("etag").get<std::string>();
    tag.replace(1, trash ? 5 : 4, trash ? "node" : "trash");
    return "If-Match: " + tag + "\r\n";
}
}  // namespace

// 文件管理回执应与实际内容、账目和已删除的历史结果一致。
BOOST_AUTO_TEST_CASE(real_file_management_preserves_content_accounting_and_deleted_history) {
    for (bool encrypted : { false, true }) {
        ContentFixture f(encrypted);
        // 三字节原文，密文含头、一个块的记录开销、封口和一条版本。
        const auto expectedCharge = encrypted ? "243" : "3";
        f.start();
        auto token = f.login();
        auto s = space(f, token);
        auto upload = publish(f, token);
        auto uploadUrl = "/api/v1/uploads/" + upload["id"].get<std::string>();
        BOOST_CHECK(upload.at("result_deleted_at").is_null());
        auto n = f.call("GET", "/api/v1/nodes/" + node(upload).toString(), 200, nullptr, token);
        auto directory = mkdir(f, token, s, "destination");
        auto unchanged = f.call("PATCH", url(n), 200, { { "name", n["name"] } }, token, match(n));
        BOOST_CHECK(unchanged["etag"] == n["etag"]);
        auto moved = f.call("PATCH", url(n), 200, { { "name", "renamed" }, { "parent_id", directory["id"] } }, token, match(n));
        BOOST_CHECK(moved["id"] == n["id"]);
        code(f.call("PATCH", url(n), 412, { { "name", "stale" } }, token, match(n)), "PRECONDITION_FAILED");
        auto wire = f.exchange(request("POST", url(moved) + "/copy", { { "space_id", s["id"] }, { "parent_id", s["root_node_id"] }, { "name", "copy" } }, token, match(moved)));
        BOOST_REQUIRE_MESSAGE(wire.find("HTTP/1.1 201 ") == 0, wire);
        auto copy = Json::parse(rawBody(wire));
        BOOST_CHECK(wire.find("location: " + url(copy) + "\r\n") != std::string::npos);
        content(f, token, moved, 200);
        content(f, token, copy, 200);
        auto storage = f.call("GET", "/api/v1/admin/storage", 200, nullptr, token);
        BOOST_CHECK_EQUAL(storage["retained_bytes"].get<std::string>(), expectedCharge);
        BOOST_CHECK_EQUAL(storage["used_nodes"].get<std::string>(), "5");
        BOOST_CHECK_EQUAL(storage["reserved_nodes"].get<std::string>(), "0");
        BOOST_CHECK_EQUAL(storage["node_limit"].get<std::string>(), "100000");
        directory = nodeView(f, token, directory);
        auto t = f.call("DELETE", url(directory), 200, nullptr, token, match(directory));
        BOOST_CHECK_EQUAL(t["node_count"].get<std::string>(), "2");
        content(f, token, moved, 404);
        BOOST_CHECK(f.call("GET", uploadUrl, 200, nullptr, token)["result_deleted_at"].is_null());
        f.call("GET", trashUrl(t), 200, nullptr, token);
        auto restored = f.call("POST", trashUrl(t) + "/restore", 200, Json::object(), token, match(t));
        content(f, token, moved, 200);
        t = f.call("DELETE", url(restored), 200, nullptr, token, match(restored));
        f.call("DELETE", trashUrl(t), 204, nullptr, token, match(t));
        auto history = f.call("GET", uploadUrl, 200, nullptr, token);
        BOOST_CHECK(!history["result_deleted_at"].is_null());
        BOOST_CHECK(history["result_node_id"] == upload["result_node_id"]);
        auto replay = f.call("POST", uploadUrl + "/complete", 200, Json::object(), token);
        BOOST_CHECK(replay["result_deleted_at"] == history["result_deleted_at"]);
        storage = f.call("GET", "/api/v1/admin/storage", 200, nullptr, token);
        BOOST_CHECK_EQUAL(storage["pending_gc_objects"].get<std::string>(), "0");
        content(f, token, copy, 200);
        auto last = f.call("DELETE", url(copy), 200, nullptr, token, match(copy));
        f.call("DELETE", trashUrl(last), 204, nullptr, token, match(last));
        storage = f.call("GET", "/api/v1/admin/storage", 200, nullptr, token);
        BOOST_CHECK_EQUAL(storage["pending_gc_bytes"].get<std::string>(), expectedCharge);
        BOOST_CHECK_EQUAL(storage["pending_gc_objects"].get<std::string>(), "1");
        BOOST_CHECK_EQUAL(storage["deleting_objects"].get<std::string>(), "0");
        BOOST_CHECK_EQUAL(storage["deleting_bytes"].get<std::string>(), "0");
        BOOST_CHECK_EQUAL(storage["retained_bytes"].get<std::string>(), expectedCharge);
        BOOST_CHECK_EQUAL(storage["used_nodes"].get<std::string>(), "2");
        // 最后一份引用消失后，逻辑用量已清零，物理计费仍延续到磁盘删除完成。
        const auto statsPath = "/api/v1/admin/storage/statistics";
        auto stats = f.call("GET", statsPath, 200, nullptr, token);
        BOOST_CHECK(stats.at("unique_objects") == "0");
        BOOST_CHECK(stats.at("pending_objects") == "1");
        BOOST_CHECK(stats.at("pending_bytes") == expectedCharge);
        BOOST_CHECK(stats.at("retained_bytes") == storage.at("retained_bytes"));
        f.locked();
        f.stop();
        f.start();
        BOOST_CHECK(f.call("GET", uploadUrl, 200, nullptr, token)["result_deleted_at"] == history["result_deleted_at"]);
        f.call("GET", trashUrl(last), 404, nullptr, token);
        BOOST_CHECK_EQUAL(f.call("GET", "/api/v1/admin/storage", 200, nullptr, token)["pending_gc_bytes"].get<std::string>(), expectedCharge);
        f.stop();

        // 在宽限期后提交 DELETING，模拟物理删除前进程退出。启动恢复必须完成删除和计量。
        std::filesystem::path object;
        {
            auto held = prepareContentInstance(f.root);
            BOOST_REQUIRE(held);
            auto resources = makeInstanceMetadataResources(*held.value().lease, *held.value().protection);
            BOOST_REQUIRE(resources);
            auto& store = dynamic_cast<DriveMetadataStore&>(*resources.value().metadata);
            const auto due = resources.value().clock->now() + std::chrono::seconds(kBlobGraceSeconds + 60);
            f.controlledUtc = std::make_shared<std::atomic<std::int64_t>>(due.time_since_epoch().count());
            ControlledClock clock(f.controlledUtc);
            auto read = store.beginDriveRead();
            BOOST_REQUIRE(read);
            auto candidates = read.value()->blobLifecycle().gcCandidates(due, PageSize::from(2).value(), {});
            BOOST_REQUIRE(candidates);
            BOOST_REQUIRE_EQUAL(candidates.value().items.size(), 1U);
            const auto& blob = candidates.value().items.front();
            object = f.root / ".anof" / blob.content.storageKey();
            read.value().reset();
            MaintenanceService service(store, clock);
            BOOST_REQUIRE(service.mark(blob.content.id, blob.revision,
                                       RequestId::parse("535c4334-42ee-47c7-aa41-4682e46ec547").value()));
        }
        BOOST_REQUIRE(std::filesystem::is_regular_file(object));
        f.start();
        BOOST_CHECK(!std::filesystem::exists(object));
        auto afterGc = f.login();
        storage = f.call("GET", "/api/v1/admin/storage", 200, nullptr, afterGc);
        stats = f.call("GET", statsPath, 200, nullptr, afterGc);
        for (const auto* field : { "pending_objects", "pending_bytes", "retained_bytes", "unique_objects" })
            BOOST_CHECK(stats.at(field) == "0");
        for (const auto* field : { "pending_gc_objects", "deleting_objects", "pending_gc_bytes", "deleting_bytes", "retained_bytes" })
            BOOST_CHECK_EQUAL(storage.at(field).get<std::string>(), "0");
    }
}

// 按删除时的原路径恢复并重建缺失父目录。
BOOST_AUTO_TEST_CASE(restore_recreates_missing_parent_using_the_original_path) {
    Fixture f;
    f.start();
    const auto token = f.login();
    const auto s = space(f, token);
    auto dir = mkdir(f, token, s, "original");
    const auto child = mkdir(f, token, s, "child", dir.at("id"));
    const auto trash = f.call("DELETE", url(child), 200, nullptr, token, match(child));
    BOOST_CHECK(trash.at("original_path_segments") == Json::array({ "original", "child" }));
    dir = nodeView(f, token, dir);
    f.call("PATCH", url(dir), 200, { { "name", "moved" } }, token, match(dir));
    const auto restored = f.call("POST", trashUrl(trash) + "/restore", 200, Json::object(), token, match(trash));
    BOOST_CHECK(restored.at("id") == child.at("id"));
    const auto parent = f.call("GET", "/api/v1/nodes/" + restored.at("parent_id").get<std::string>(), 200, nullptr, token);
    BOOST_CHECK(parent.at("name") == "original");
    BOOST_CHECK(parent.at("id") != dir.at("id"));
}

// 检查权限、条件种类、字面搜索与游标绑定。
BOOST_AUTO_TEST_CASE(real_permissions_wrong_kind_conditions_literal_search_and_bound_cursors) {
    Fixture f;
    f.start();
    auto admin = f.login();
    auto invite = f.call("POST", "/api/v1/admin/invites", 201, { { "max_uses", 2 } }, admin);
    f.call("POST", "/api/v1/auth/register", 201, registration("alice", invite["token"]));
    f.call("POST", "/api/v1/auth/register", 201, registration("bob", invite["token"]));
    auto alice = f.login("alice"), bob = f.login("bob");
    auto s = space(f, alice), pub = space(f, alice, "public");
    auto a = mkdir(f, alice, s, "literal%_一"), b = mkdir(f, alice, s, "literal%_二");
    auto q = "/api/v1/search?space_id=" + s["id"].get<std::string>() + "&q=%25_&limit=1";
    auto page = f.call("GET", q, 200, nullptr, alice);
    BOOST_REQUIRE_EQUAL(page["items"].size(), 1);
    BOOST_REQUIRE(!page["next_cursor"].is_null());
    auto cursor = page["next_cursor"].get<std::string>();
    auto next = f.call("GET", q + "&cursor=" + cursor, 200, nullptr, alice);
    BOOST_REQUIRE_EQUAL(next["items"].size(), 1);
    BOOST_CHECK(next["items"][0]["id"] != page["items"][0]["id"]);
    code(f.call("GET", q + "&cursor=" + cursor, 404, nullptr, bob), "NOT_FOUND");
    f.call("GET", "/api/v1/search?space_id=" + s["id"].get<std::string>() + "&q=other&cursor=" + cursor, 400, nullptr, alice);
    f.call("GET", q, 404, nullptr, bob);
    code(f.call("PATCH", url(a), 412, { { "name", "wrong" } }, alice, wrongKind(a)), "PRECONDITION_FAILED");
    code(f.call("DELETE", url(a), 404, nullptr, bob, wrongKind(a)), "NOT_FOUND");
    code(f.call("DELETE", url(a), 401, nullptr, {}, wrongKind(a)), "UNAUTHENTICATED");
    auto shared = mkdir(f, alice, pub, "mixed");
    mkdir(f, bob, pub, "child", shared["id"]);
    shared = nodeView(f, alice, shared);
    code(f.call("DELETE", url(shared), 403, nullptr, alice, wrongKind(shared)), "FORBIDDEN");
    auto mixed = f.call("DELETE", url(shared), 200, nullptr, admin, match(shared));
    f.call("GET", trashUrl(mixed), 404, nullptr, alice);
    auto t = f.call("DELETE", url(a), 200, nullptr, alice, match(a));
    code(f.call("POST", trashUrl(t) + "/restore", 412, Json::object(), alice, wrongKind(t, true)), "PRECONDITION_FAILED");
    f.call("DELETE", trashUrl(t), 404, nullptr, bob, wrongKind(t, true));
    auto t2 = f.call("DELETE", url(b), 200, nullptr, alice, match(b));
    auto list = "/api/v1/trash?space_id=" + s["id"].get<std::string>() + "&limit=1";
    page = f.call("GET", list, 200, nullptr, alice);
    BOOST_REQUIRE(!page["next_cursor"].is_null());
    next = f.call("GET", list + "&cursor=" + page["next_cursor"].get<std::string>(), 200, nullptr, alice);
    BOOST_REQUIRE_EQUAL(next["items"].size(), 1);
    BOOST_CHECK(next["items"][0]["id"] != page["items"][0]["id"]);
    auto filtered = f.call("GET", list + "&root_node_id=" + a["id"].get<std::string>(), 200, nullptr, alice);
    BOOST_REQUIRE_EQUAL(filtered["items"].size(), 1);
    BOOST_CHECK(filtered["items"][0]["id"] == t["id"]);
    BOOST_CHECK(f.call("GET", q, 200, nullptr, alice)["items"].empty());
    f.call("POST", trashUrl(t) + "/restore", 400, { { "name", "restored" } }, alice, match(t));
    auto restored = f.call("POST", trashUrl(t) + "/restore", 200, Json::object(), alice, match(t));
    BOOST_CHECK(restored["name"] == a["name"]);
    f.call("DELETE", trashUrl(t2), 204, nullptr, alice, match(t2));
}

// 提交结果未知时 HTTP 如实报告，重启后核对实际树状态。
BOOST_AUTO_TEST_CASE(uncertain_drive_commit_is_reported_and_reconciled_after_restart) {
    Fixture f;
    f.start();
    auto token = f.login();
    auto s = space(f, token);
    auto n = mkdir(f, token, s, "before");
    n = nodeView(f, token, n);
    f.stop();
    f.start({}, true);
    auto result = f.call("PATCH", url(n), 500, { { "name", "after" } }, token, match(n));
    code(result, "COMMIT_OUTCOME_UNKNOWN");
    BOOST_CHECK(result["error"]["details"].empty());
    auto updated = nodeView(f, token, n);
    BOOST_CHECK_EQUAL(updated["name"].get<std::string>(), "after");
    BOOST_CHECK_EQUAL(revision(updated), revision(n) + 1);
    code(f.call("PATCH", url(n), 412, { { "name", "again" } }, token, match(n)), "PRECONDITION_FAILED");
    f.locked();
    f.stop();
    f.start();
    BOOST_CHECK(nodeView(f, token, n)["etag"] == updated["etag"]);
}

// 单名额过载时拒绝新查询，保留已经接纳的任务。
BOOST_AUTO_TEST_CASE(browse_http_capacity_one_rejects_without_losing_accepted_tasks) {
    Gate gate;
    std::atomic_bool armed{ false };
    Fixture f(1048576, false, "127.0.0.1", 1);
    struct Release {
        Gate& gate;
        ~Release() { gate.release(); }
    } release{ gate };
    struct BlockingClock : Clock {
        std::unique_ptr<Clock> inner;
        Gate& gate;
        std::atomic_bool& armed;
        BlockingClock(std::unique_ptr<Clock> c, Gate& g, std::atomic_bool& a) : inner(std::move(c)), gate(g), armed(a) {}
        UtcTime now() const override {
            if (armed.exchange(false)) {
                gate.entered = true;
                std::unique_lock<std::mutex> lock(gate.mutex);
                if (!gate.cv.wait_for(lock, std::chrono::seconds(4), [&] { return gate.released; })) throw std::runtime_error("clock gate timeout");
            }
            return inner->now();
        }
    };
    f.configureMetadata = [&](auto& resources) { resources.clock = std::make_unique<BlockingClock>(std::move(resources.clock), gate, armed); };
    f.start();
    auto token = f.login();
    auto s = space(f, token);
    const auto path = "/api/v1/nodes/" + s["root_node_id"].get<std::string>() + "/children";
    armed = true;
    Client first(*f.server->port());
    first.send(request("GET", path, nullptr, token));
    BOOST_REQUIRE(drive(f.loop, [&] { return gate.entered.load(); }));
    Client second(*f.server->port());
    second.send(request("GET", path, nullptr, token));
    BOOST_REQUIRE(drive(f.loop, [&] { return f.server->metadataSnapshot().pending == 1; }));
    BOOST_CHECK_EQUAL(f.server->metadataSnapshot().outstanding, 2);
    code(f.call("GET", path, 503, nullptr, token), "TEMPORARILY_UNAVAILABLE");
    BOOST_CHECK_EQUAL(f.server->metadataSnapshot().outstanding, 2);
    gate.release();
    BOOST_REQUIRE(drive(f.loop, [&] { first.read(); second.read(); return first.eof && second.eof; }));
    BOOST_CHECK(first.bytes.find("HTTP/1.1 200 ") == 0);
    BOOST_CHECK(second.bytes.find("HTTP/1.1 200 ") == 0);
    BOOST_REQUIRE(drive(f.loop, [&] { return f.server->metadataSnapshot().outstanding == 0; }));
    f.call("GET", path, 200, nullptr, token);
}

// 批量回执逐项对应活动节点、回收记录和对象账目。
BOOST_AUTO_TEST_CASE(batch_tree_receipts_match_live_nodes_trash_and_blob_accounting) {
    Fixture f;
    f.start();
    const auto token = f.login();
    const auto s = space(f, token);
    const auto parent = mkdir(f, token, s, "destination");
    mkdir(f, token, s, "taken", parent.at("id"));
    const auto conflict = mkdir(f, token, s, "taken");
    const auto upload = publish(f, token);
    auto file = f.call("GET", "/api/v1/nodes/" + node(upload).toString(), 200, nullptr, token);
    auto target = [](const Json& resource, const char* key = "node_id") -> Json {
        return { { key, resource.at("id") }, { "if_match", resource.at("etag") } };
    };
    auto batch = [&](const char* path, const Json& data) {
        return f.call("POST", std::string("/api/v1/") + path, 200, data, token).at("items");
    };
    auto moved = batch("nodes/batch/move", { { "parent_id", parent.at("id") }, { "items", { target(conflict), target(file) } } });
    BOOST_CHECK(moved.at(0).at("code") == "NAME_CONFLICT");
    BOOST_CHECK(moved.at(1).at("outcome") == "SUCCEEDED");
    file = nodeView(f, token, file);
    BOOST_CHECK(file.at("parent_id") == parent.at("id"));
    auto remove = [&] {
        auto rows = batch("nodes/batch/trash", { { "items", { target(nodeView(f, token, parent)), target(file) } } });
        BOOST_CHECK(rows.at(1).at("code") == "NOT_FOUND");
        content(f, token, file, 404);
        return f.call("GET", "/api/v1/trash/" + rows.at(0).at("trash_id").get<std::string>(), 200, nullptr, token);
    };
    auto trash = remove();
    BOOST_CHECK(trash.at("node_count") == "3");
    auto entries = [&](const Json& t) -> Json { return { { "items", Json::array({ target(t, "trash_id") }) } }; };
    auto restored = batch("trash/batch/restore", entries(trash));
    BOOST_CHECK(restored.at(0).at("node_id") == parent.at("id"));
    content(f, token, file, 200);
    file = nodeView(f, token, file);
    trash = remove();
    const auto purged = batch("trash/batch/purge", entries(trash));
    BOOST_CHECK(purged.at(0).at("outcome") == "SUCCEEDED");
    f.call("GET", trashUrl(trash), 404, nullptr, token);
    const auto storage = f.call("GET", "/api/v1/admin/storage", 200, nullptr, token);
    BOOST_CHECK(storage.at("pending_gc_bytes") == "3" && storage.at("pending_gc_objects") == "1");
    BOOST_CHECK(storage.at("used_nodes") == "3");
}
