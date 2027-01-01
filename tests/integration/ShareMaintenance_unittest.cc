// 从真实上传到恢复后的读取，核对两种内容格式下普通重启和备份恢复的分享授权边界。
#define BOOST_TEST_MODULE ShareMaintenanceIntegration
#include <anof/runtime/InstanceMaintenance.h>
#include <tests/integration/ContentRuntimeFixture.h>
#include <tests/support/SharingFixture.h>

#include <type_traits>

namespace {
using anof::testing::sharingId;
/// 在同一服务上使用登录得到的令牌调用管理端口，HTTP 分享路由另行验收。
template <class T, class Command>
Result<T> manage(Fixture& f, const std::string& token, Command command) {
    auto codec = crypto::makeSodiumSessionTokenCodec();
    BOOST_REQUIRE(codec);
    auto digest = codec.value()->digestBearer(token);
    BOOST_REQUIRE(digest);
    RequestContext ctx{ { digest.value(), CredentialMode::Bearer }, sharingId<RequestId>('6') };
    std::optional<Result<T>> outcome;
    Completion<T> callback = [&](TaskCompletion<T> result) {
        auto* value = std::get_if<Result<T>>(&result.outcome);
        if (value)
            outcome.emplace(std::move(*value));
        else
            outcome.emplace(ErrorCode::Retryable);
    };
    auto task = [&] {
        if constexpr (std::is_same_v<Command, SecurityEventsCommand>)
            return f.server->activityDispatcher().submit(ctx, std::move(command), std::move(callback));
        else
            return f.server->shareDispatcher().submit(ctx, std::move(command), std::move(callback));
    }();
    BOOST_REQUIRE(std::holds_alternative<AcceptedTask>(task));
    BOOST_REQUIRE(drive(f.loop, [&] { return bool(outcome); }));
    return std::move(*outcome);
}
/// 跨过一个内容块，确认恢复核验涵盖实际对象和版本索引。
NodeId publish(Fixture& f, const std::string& token, const std::string& data) {
    auto spaces = f.call("GET", "/api/v1/spaces", 200, nullptr, token);
    Json space;
    for (auto& item : spaces["items"])
        if (item["kind"] == "private") space = item;
    BOOST_REQUIRE(!space.is_null());
    auto upload = f.call("POST", "/api/v1/uploads", 201,
                         { { "client_upload_id", sharingId<OperationId>('3').toString() }, { "space_id", space["id"] }, { "parent_id", space["root_node_id"] }, { "name", "payload" }, { "length", std::to_string(data.size()) } }, token);
    auto path = "/api/v1/uploads/" + upload["id"].get<std::string>();
    auto response = f.exchange("PATCH " + path + " HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\nAuthorization: Bearer " + token +
                               "\r\nContent-Type: application/offset+octet-stream\r\nUpload-Offset: 0\r\nContent-Length: " + std::to_string(data.size()) + "\r\n\r\n" + data);
    BOOST_REQUIRE(response.find("HTTP/1.1 204 ") == 0);
    f.call("POST", path + "/complete", 202, Json::object(), token);
    for (unsigned i = 0; i < 200; ++i) {
        auto record = f.call("GET", path, 200, nullptr, token);
        if (record["state"] == "COMPLETED") return NodeId::parse(record["result_node_id"].get<std::string>()).value();
    }
    throw std::runtime_error("upload did not complete");
}
struct Workspace {
    std::filesystem::path path;
    Workspace() {
        char name[] = "/tmp/anof-share-check-XXXXXX";
        BOOST_REQUIRE(::mkdtemp(name));
        path = name;
    }
    ~Workspace() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};
}  // namespace

// 普通重启保留链接。备份之后在源端撤销，恢复旧备份也不能让原链接重新获得授权。
BOOST_AUTO_TEST_CASE(real_share_backup_and_recovery) {
    for (bool encrypted : { false, true }) {
        BOOST_TEST_CONTEXT("encrypted=" << encrypted) {
            Workspace work;
            ContentFixture f(encrypted);
            f.start();
            auto token = f.login();
            SecurityEventsCommand query{};
            query.filter.type = ActivityType::LoginSucceeded;
            auto originalLogins = manage<SecurityEventPage>(f, token, query);
            BOOST_REQUIRE(originalLogins);
            BOOST_REQUIRE_EQUAL(originalLogins.value().items.size(), 1U);
            auto previous = originalLogins.value().items.front().position;
            std::string data(32769, 'a');
            data.back() = 'z';
            auto node = publish(f, token, data);
            auto first = manage<ShareLink>(f, token, CreateShare{ sharingId<OperationId>('1'), node, {}, PasswordInput::parse("example-password").value() });
            BOOST_REQUIRE(first);
            auto id = first.value().share.id;
            f.stop();
            f.start();
            auto link = manage<ShareLink>(f, token, RevealShare{ id });
            BOOST_REQUIRE(link);
            BOOST_CHECK(link.value().token.view() == first.value().token.view());
            f.stop();
            std::atomic<bool> cancel{ false };
            MaintenanceContext call{ sharingId<OperationId>('4'), cancel };
            anof::runtime::InstanceMaintenance maintenance;
            const auto backup = work.path / "backup", restored = work.path / "restored";
            auto config = maintenance.configuration(call, f.root);
            BOOST_REQUIRE(config);
            auto saved = maintenance.backup(call, { f.root, backup, work.path, false });
            BOOST_REQUIRE(saved);
            BOOST_CHECK_EQUAL(saved.value().manifest.backupFormat, 3);
            BOOST_CHECK_EQUAL(saved.value().manifest.schemaVersion, 15);
            BOOST_CHECK_EQUAL(saved.value().manifest.formatVersion, 15);
            BOOST_CHECK(!std::filesystem::exists(backup / "share.key"));
            f.start();
            BOOST_REQUIRE(manage<void>(f, token, RevokeShare{ id }));
            f.stop();
            auto recovered = maintenance.restore(call, { backup, restored, config.value(), work.path });
            BOOST_REQUIRE(recovered);
            auto full = maintenance.inspect(call, { restored, work.path, InspectionMode::Full, true });
            BOOST_REQUIRE(full);
            BOOST_CHECK(full.value().report.status() == MaintenanceReportStatus::Healthy);
            BOOST_REQUIRE(full.value().plan);
            BOOST_CHECK(full.value().plan->actions.empty());
            auto source = f.root;
            f.root = restored;
            f.start();
            // 副本清空会话，原登录事件保留原序号。恢复后的新登录不得复用旧序号。
            auto expired = manage<SecurityEventPage>(f, token, query);
            BOOST_REQUIRE(!expired);
            BOOST_CHECK(expired.error().code == ErrorCode::Unauthenticated);
            auto user = f.login();
            auto logins = manage<SecurityEventPage>(f, user, query);
            BOOST_REQUIRE(logins);
            BOOST_REQUIRE_EQUAL(logins.value().items.size(), 2U);
            bool preserved = false, advanced = false;
            for (auto& item : logins.value().items) {
                if (item.position.sequence == previous.sequence) {
                    preserved = true;
                    BOOST_CHECK(item.position.at == previous.at);
                    BOOST_CHECK(std::get<LoginDetail>(item.details).origin);
                }
                if (item.position.sequence.value() > previous.sequence.value()) advanced = true;
            }
            BOOST_CHECK(preserved && advanced);
            auto row = manage<ShareInfo>(f, user, GetShare{ id });
            BOOST_REQUIRE(row);
            BOOST_REQUIRE(row.value().invalidation);
            BOOST_CHECK(row.value().invalidation->reason == ShareState::Restored);
            BOOST_CHECK(!row.value().linkAvailable && row.value().passwordProtected);
            auto unavailable = manage<ShareLink>(f, user, RevealShare{ id });
            BOOST_REQUIRE(!unavailable);
            BOOST_CHECK(unavailable.error().code == ErrorCode::NotFound);
            auto replacement = manage<ShareLink>(f, user, CreateShare{ sharingId<OperationId>('2'), node, {}, {} });
            BOOST_REQUIRE(replacement);
            BOOST_CHECK(replacement.value().share.id != id && replacement.value().token.view() != first.value().token.view());
            auto wire = f.exchange(request("GET", "/api/v1/nodes/" + node.toString() + "/content", nullptr, user));
            BOOST_REQUIRE(wire.find("HTTP/1.1 200 ") == 0);
            BOOST_CHECK(wire.substr(wire.find("\r\n\r\n") + 4) == data);
            f.stop();
            f.root = source;
            f.start();
            auto original = manage<ShareInfo>(f, token, GetShare{ id });
            BOOST_REQUIRE(original && original.value().invalidation);
            BOOST_CHECK(original.value().invalidation->reason == ShareState::Revoked);
            f.stop();
        }
    }
}
