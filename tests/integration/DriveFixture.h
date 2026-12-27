// 为文件树操作建立账户、空间、节点与可重新打开的数据库。

#include <anof/application/browse/BrowseService.h>
#pragma once
#include <anof/application/drive/CreateDirectory.h>
#include <anof/application/drive/DriveService.h>
#include <anof/application/identity/IdentityService.h>
#include <anof/infrastructure/crypto/SodiumPasswordHasher.h>
#include <anof/infrastructure/crypto/SodiumSessionTokenCodec.h>
#include <anof/runtime/InstanceIdentity.h>
#include <tests/integration/InviteSetup.h>
#include <tests/integration/PlainUploadFixture.h>
#include <unistd.h>

#include <boost/test/unit_test.hpp>
namespace anof::testing::drive {
/// 构造测试请求标识。
inline RequestId request() { return RequestId::parse("12345678-1234-4234-8234-123456789abc").value(); }

/// 要求操作成功并取出结果，失败时终止当前场景。
template <class T>
T take(Result<T> result, const char* file = __builtin_FILE(), int line = __builtin_LINE()) {
    BOOST_REQUIRE_MESSAGE(result, file << ":" << line << " error=" << (result ? -1 : static_cast<int>(result.error().code)));
    return std::move(result).value();
}

/// 持有同一实例的账户和服务，重开存储前先释放借用的视图。
struct Fixture {
    std::filesystem::path root;
    runtime::MetadataWorkerResources resources;
    std::optional<RequestContext> admin;
    std::optional<Space> personal, common;
    Fixture() {
        char pattern[] = "/tmp/anof-drive-service-XXXXXX";
        auto* path = mkdtemp(pattern);
        BOOST_REQUIRE(path);
        root = path;
        BOOST_REQUIRE(initializeTestInstance(root));
        reopen();
        admin = login("administrator");
        auto read = take(store().beginDriveRead());
        auto actor = take(read->authorization().requireActiveSession(admin->credential, resources.clock->now()));
        personal = take(read->spaces().findPrivate(actor.userId));
        for (const auto& s : take(read->spaces().listAccessible(actor.userId)))
            if (s.kind == SpaceKind::Public) common = s;
        BOOST_REQUIRE(personal && common);
    }
    ~Fixture() {
        resources = {};
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
    DriveMetadataStore& store() {
        auto* s = dynamic_cast<DriveMetadataStore*>(resources.metadata.get());
        BOOST_REQUIRE(s);
        return *s;
    }
    BrowseService browse() { return { dynamic_cast<BrowseMetadataStore&>(store()), *resources.clock, *resources.nodeIds }; }
    DriveService service() { return { store(), *resources.clock, *resources.nodeIds, *resources.driveIds }; }
    IdentityService identity() {
        return { *resources.metadata, *resources.clock,
                 *resources.identity->ids, *resources.identity->issuer,
                 *resources.identity->invites, resources.identity->protection.get() };
    }
    PlainUploadFixture uploads() { return { store(), *resources.clock, *resources.transferIds, *resources.nodeIds, *resources.contentIds }; }

    /// 创建后续文件请求使用的登录会话。
    RequestContext login(const std::string& name) {
        auto s = identity();
        LoginCommand command{ LoginName::parse(name).value(), PasswordInput::parse("fixture-password-only").value(), CredentialMode::Bearer, AuthenticationSource::ipv4({ 127, 0, 0, 1 }) };
        auto snapshot = take(s.prepareLogin(command.login));
        BOOST_REQUIRE(snapshot);
        auto result = take(s.completeLogin(request(), command, snapshot, true));
        auto codec = take(infrastructure::crypto::makeSodiumSessionTokenCodec());
        auto digest = take(codec->digestBearer(result.accessToken.view()));
        return { { digest, CredentialMode::Bearer }, request() };
    }

    /// 为跨用户权限场景准备普通成员。
    RequestContext member(const std::string& name) {
        auto s = identity();
        auto invite = take(issueTestInvite(root, *admin));
        RegisterCommand c{ LoginName::parse(name).value(), DisplayName::parse(name).value(),
                           PasswordInput::parse("fixture-password-only").value(),
                           InviteTokenText::parse(invite.token.view()).value(),
                           AuthenticationSource::ipv4({ 127, 0, 0, 1 }) };
        auto hasher = take(infrastructure::crypto::makeSodiumPasswordHasher(runtime::instancePasswordPolicy()));
        auto hash = take(hasher->hash(c.password));
        take(s.registerUser(request(), c, std::move(hash)));
        return login(name);
    }
    NodeDetails node(NodeId id) {
        auto r = take(store().beginDriveRead());
        auto n = take(r->nodes().find(id));
        BOOST_REQUIRE(n);
        return *n;
    }

    /// 在指定位置创建测试目录。
    NodeDetails mkdir(const RequestContext& ctx, Space space, NodeId parent, std::string name) {
        CreateDirectory s(*resources.metadata, *resources.clock, *resources.nodeIds);
        auto result = take(s.execute(ctx, { space.id, parent, std::move(name) }));
        return node(result.directory.id);
    }

    /// 登记上传以便后续独立控制其状态。
    Upload createUpload(NodeId parent, std::string name, std::int64_t size = 0) {
        auto client = OperationId::parse(take(resources.transferIds->uploadId()).toString()).value();
        auto created = take(uploads().create(*admin, { client, { personal->id, { parent, std::move(name) }, FileLength::from(size).value(), {} } }, ByteCount::from(1048576).value(), {}));
        return take(uploads().opened(created.upload.id, created.upload.generation));
    }

    /// 完成测试文件的发布。
    Upload publish(Upload u) {
        if (u.original.length.value()) {
            auto patch = take(uploads().preparePatch(*admin, { u.id, {}, ByteCount::from(u.original.length.value()).value() }));
            u = take(uploads().commitPatch(*admin, patch));
        }
        u = take(uploads().acceptComplete(*admin, { u.id, {} }));
        u = take(uploads().recordVerification(u.id, u.generation, Sha256::parse(std::string(64, 'a')).value(), request()));
        u = take(uploads().preparePublish(u.id, u.generation));
        return take(uploads().commitPublish(u.id, u.generation, request()));
    }

    /// 重新打开持久化资源以核对事务外可见状态。
    void reopen() {
        resources = {};
        resources = take(runtime::makeInstanceMetadataResources(root / ".anof/metadata.sqlite3"));
    }
};
}  // namespace anof::testing::drive
