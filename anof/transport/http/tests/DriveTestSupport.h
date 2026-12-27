// 为节点变更、浏览与回收站操作提供同一回环环境。

#include <tests/support/BatchDispatcherFixture.h>
#include <tests/support/InviteHistoryFixture.h>
#pragma once
#include <anof/application/ports/BrowseDispatcher.h>
#include <anof/transport/http/DriveRequest.h>
#include <anof/transport/http/DriveResponse.h>

#include "UploadTestSupport.h"
namespace anof::http::testing {
inline const auto driveUser = UserId::parse("40000000-0000-4000-8000-000000000001").value();
inline const auto driveNode = NodeId::parse("30000000-0000-4000-8000-000000000001").value();
// 相同 UUID/revision 的异类条件必须仍保持不同 alternative。
inline const auto driveTrash = TrashId::parse(driveNode.toString()).value();
inline const std::string nodePath = "/api/v1/nodes/" + driveNode.toString();
inline const std::string trashPath = "/api/v1/trash/" + driveTrash.toString();
inline const std::string nodeTag = "\"node-" + driveNode.toString() + "-3\"";
inline const std::string trashTag = "\"trash-" + driveTrash.toString() + "-3\"";
inline NodeDetails driveNodeView() {
    return { { driveNode, uploadSpace, uploadParent, "家庭", driveUser, Revision::from(3).value(), UtcTime{}, UtcTime{} }, DirectoryContent{} };
}
inline TrashView driveTrashView() {
    return { instanceId,
             { driveTrash, uploadSpace, driveNode, uploadParent, "家庭", NodeKind::Directory, driveUser, UtcTime{},
               trashExpiry(UtcTime{}).value(), Revision::from(3).value(), NodeCount::from(2).value(),
               ByteCount::from(123).value(), driveUser },
             SpacePath::parse({ "ancestor", "家庭" }).value() };
}
inline HistoricalTrashView historicalTrashView() {
    auto v = driveTrashView();
    return { v.instanceId, v.entry, v.originalPath };
}
/// 让不同端口共享可观测队列，通过命令类型区分实际命中的路由。
class DriveFake final : public BrowseDispatcher, public DriveDispatcher {
public:
    TaskSubmission submit(RequestContext ctx, BrowseChildrenCommand cmd, Completion<BrowseNodePage> cb) override {
        return queue.accept<BrowseChildrenCommand, BrowseNodePage>(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, BrowseSearchCommand cmd, Completion<BrowseNodePage> cb) override {
        return queue.accept<BrowseSearchCommand, BrowseNodePage>(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, BrowseTrashCommand cmd, Completion<BrowseTrashPage> cb) override {
        return queue.accept<BrowseTrashCommand, BrowseTrashPage>(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, BrowseUsersCommand cmd, Completion<BrowseUserPage> cb) override {
        return queue.accept<BrowseUsersCommand, BrowseUserPage>(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, BrowseInvitesCommand cmd, Completion<InviteListingPage> cb) override {
        return queue.accept<BrowseInvitesCommand, InviteListingPage>(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, BrowseUploadsCommand cmd, Completion<BrowseUploadPage> cb) override {
        return queue.accept<BrowseUploadsCommand, BrowseUploadPage>(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, GetUploadHistoryCommand cmd, Completion<UploadHistoryView> cb) override {
        return queue.accept<GetUploadHistoryCommand, UploadHistoryView>(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, FindUploadHistoryCommand cmd, Completion<UploadHistoryView> cb) override {
        return queue.accept<FindUploadHistoryCommand, UploadHistoryView>(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, GetHistoricalTrashCommand cmd,
                          Completion<HistoricalTrashView> cb) override {
        return queue.accept<GetHistoricalTrashCommand, HistoricalTrashView>(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, HideUploadHistoryCommand cmd,
                          Completion<UploadHistoryVisibility> cb) override {
        return queue.accept<HideUploadHistoryCommand, UploadHistoryVisibility>(ctx, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext ctx, RestoreOriginalPathCommand cmd, Completion<NodeDetails> cb) override {
        return queue.accept<RestoreOriginalPathCommand, NodeDetails>(ctx, std::move(cmd), std::move(cb));
    }

    UploadFake queue;
    explicit DriveFake(EventLoop& loop) : queue(loop) {}
    TaskSubmission submit(RequestContext context, UpdateNodeCommand cmd, Completion<NodeDetails> cb) override {
        return queue.accept<UpdateNodeCommand, NodeDetails>(context, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext context, CopyNodeCommand cmd, Completion<NodeDetails> cb) override {
        return queue.accept<CopyNodeCommand, NodeDetails>(context, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext context, TrashNodeCommand cmd, Completion<TrashView> cb) override {
        return queue.accept<TrashNodeCommand, TrashView>(context, std::move(cmd), std::move(cb));
    }
    TaskSubmission submit(RequestContext context, PurgeTrashCommand cmd, Completion<void> cb) override {
        return queue.accept<PurgeTrashCommand, void>(context, std::move(cmd), std::move(cb));
    }
};
/// 在回环服务中验证文件管理和浏览请求投递到哪个端口。
/// 两类端口共享任务队列，用例可以先关闭连接再交付结果。析构时等待服务停止和队列交付完成。
class DriveFixture {
public:
    EventLoop loop;
    Codec codec;
    Identity identity;
    UnexpectedIdentityDispatcher identities;
    UnexpectedTransferDispatcher transfers;
    DriveFake dispatcher{ loop };
    bool ready = true, stopped = false;
    std::size_t finished = 0;
    anof::testing::BatchDispatcherFixture batches;
    anof::testing::InviteHistoryDispatcherFixture invitesDispatcher;
    PolicyFixture policy;
    CursorFixture cursors;
    UnexpectedBrowseDispatcher unexpectedBrowse;
    HttpApi api;
    HttpServer server{ &loop, InetAddress(0, true), "drive-test" };
    explicit DriveFixture(HttpApiOptions options = {})
        : api(
              codec, identity, [this] { return ready; },
              [](auto, const auto&, const auto&) -> HttpStreamCallbacks {
                  BOOST_ERROR("Unexpected mkdir");
                  return {};
              },
              identities, invitesDispatcher, identities, transfers, dispatcher, dispatcher, batches, batches, policy,
              policy.capacity, policy.resources, cursors, developmentConfiguration(),
              { {}, [this](auto) { ++finished; } }, options) {
        api.configure(server);
        server.start();
    }
    void until(const std::function<bool()>& done, const char* file = __builtin_FILE(), int line = __builtin_LINE()) {
        BOOST_REQUIRE(anof::test::waitFor(loop, done, 3, file, line));
    }
    ~DriveFixture() {
        server.stop(0, [this] { stopped = true; });
        for (auto& job : dispatcher.queue.jobs) dispatcher.queue.release(job);
        until([&] { return stopped && dispatcher.queue.deliveries == dispatcher.queue.jobs.size(); });
    }
    /// 按下标和命令类型取得任务，误投其他重载时直接失败。
    template <typename C, typename V>
    auto job(std::size_t index = 0) {
        auto value = std::dynamic_pointer_cast<UploadTypedJob<C, V>>(dispatcher.queue.jobs.at(index));
        BOOST_REQUIRE(value);
        return value;
    }
    /// 等待一次关闭连接的请求结束，返回包含响应头的原始字节。
    std::string exchange(std::string input) {
        Client client(server.listenAddress());
        client.send(input);
        until([&] { client.read(); return client.eof; });
        return client.bytes;
    }
};
inline std::string driveRequest(int operation, bool wrongKind = false, bool close = true) {
    const std::string condition =
        "If-Match: " + ((operation < 3) != wrongKind ? nodeTag : trashTag) + "\r\nContent-Type: application/json\r\n";
    switch (operation) {
    case 0:
        return uploadRequest("PATCH", nodePath, "{\"name\":\"家庭\"}", condition, close);
    case 1:
        return uploadRequest("POST", nodePath + "/copy",
                             "{\"space_id\":\"" + uploadSpace.toString() + "\",\"parent_id\":\"" +
                                 uploadParent.toString() + "\",\"name\":\"copy\"}",
                             condition, close);
    case 2:
        return uploadRequest("DELETE", nodePath, {}, condition, close);
    case 3:
        return uploadRequest("POST", trashPath + "/restore", "{}", condition, close);
    case 4:
        return uploadRequest("DELETE", trashPath, {}, condition, close);
    case 5:
        return uploadRequest("GET", trashPath, {}, {}, close);
    case 6:
        return uploadRequest("GET", "/api/v1/search?space_id=" + uploadSpace.toString() + "&q=%25_%5C%20", {}, {}, close);
    default:
        return uploadRequest(
            "GET", "/api/v1/trash?space_id=" + uploadSpace.toString() + "&root_node_id=" + driveNode.toString(), {}, {},
            close);
    }
}
}  // namespace anof::http::testing
