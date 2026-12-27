// 检查节点和回收站条件、文件操作表示与错误隔离。

#include <anof/transport/http/BrowseResponse.h>
#define BOOST_TEST_MODULE DriveProtocol
#include <nlohmann/json.hpp>

#include "DriveTestSupport.h"
using namespace anof;
using namespace anof::http;
using namespace anof::http::testing;
using Json = nlohmann::json;
namespace {
CursorFixture cursors;
const auto rid = Identity{}.forExchange(1, 1);
DriveCondition condition() { return NodeCondition{ driveNode, Revision::from(3).value() }; }
}  // namespace
// 节点与回收站标签分别保留原种类、ID 和版本。
BOOST_AUTO_TEST_CASE(conditionsRetainActualKindAndBinding) {
    muduox::net::HttpHeaders h;
    BOOST_CHECK(std::get<ProtocolError>(parseDriveCondition(h)) == ProtocolError::PreconditionRequired);
    for (auto tag : { nodeTag, trashTag }) {
        h.set("If-Match", tag);
        auto parsed = parseDriveCondition(h);
        BOOST_REQUIRE(std::holds_alternative<DriveCondition>(parsed));
        auto value = std::get<DriveCondition>(parsed);
        BOOST_CHECK(std::holds_alternative<NodeCondition>(value) == (tag == nodeTag));
        std::visit(
            [&](auto v) {
                BOOST_CHECK_EQUAL(v.id.toString(), driveNode.toString());
                BOOST_CHECK_EQUAL(v.revision.value(), 3);
            },
            value);
    }
    for (auto tag :
         { std::string("*"), "W/" + nodeTag, nodeTag + "," + nodeTag, "\"node-" + driveNode.toString() + "-0\"",
           "\"node-" + driveNode.toString() + "-03\"", "\"node-" + driveNode.toString() + "-9223372036854775808\"" }) {
        h.set("If-Match", tag);
        BOOST_CHECK(std::holds_alternative<ProtocolError>(parseDriveCondition(h)));
    }
    h.set("If-Match", nodeTag);
    h.append("If-Match", nodeTag);
    BOOST_CHECK(std::holds_alternative<ProtocolError>(parseDriveCondition(h)));
}
// 写入字段严格受限，还原只能使用允许的目标形态。
BOOST_AUTO_TEST_CASE(strictWriteJsonAndOptionalRestoreTarget) {
    for (auto text : { "{}", "{\"name\":null}", "{\"name\":1}", "{\"name\":\"x\",\"name\":\"y\"}", "{\"other\":\"x\"}",
                       "{\"parent_id\":{}}", "[]", "{\"name\":\"../x\"}" })
        BOOST_CHECK(std::holds_alternative<ProtocolError>(parseUpdateNode(text, driveNode, condition())));
    BOOST_CHECK(std::holds_alternative<UpdateNodeCommand>(parseUpdateNode("{\"name\":\"家庭\"}", driveNode, condition())));
    BOOST_CHECK(std::holds_alternative<ProtocolError>(parseUpdateNode(std::string(65537, ' '), driveNode, condition())));
    auto restored = parseRestoreOriginalPath("{}", driveTrash, TrashCondition{ driveTrash, Revision::from(3).value() });
    BOOST_REQUIRE(std::holds_alternative<RestoreOriginalPathCommand>(restored));
    BOOST_CHECK(std::get<TrashCondition>(std::get<RestoreOriginalPathCommand>(restored).expected).id == driveTrash);
    BOOST_CHECK(std::holds_alternative<ProtocolError>(parseCopyNode("{}", driveNode, condition())));
    BOOST_CHECK(std::holds_alternative<ProtocolError>(parseRestoreOriginalPath(
        "{\"name\":\"new\"}", driveTrash, TrashCondition{ driveTrash, Revision::from(3).value() })));
}
// 回收站只暴露允许字段，列表和详情的头部约束分别检查。
BOOST_AUTO_TEST_CASE(trashWireHasExactPublicFieldsAndPageHeaders) {
    auto value = driveTrashView();
    auto response = trashedNodeResponse(value, rid);
    BOOST_REQUIRE(response);
    auto json = Json::parse(response.value().body);
    BOOST_CHECK_EQUAL(json.size(), 14);
    BOOST_CHECK_EQUAL(json["node_count"], "2");
    BOOST_CHECK_EQUAL(json["logical_bytes"], "123");
    BOOST_CHECK_EQUAL(json["original_parent_id"], uploadParent.toString());
    BOOST_CHECK_EQUAL(json["etag"], trashTag);
    for (auto key : { "deleted_by", "sole_creator_id", "blob_id", "members" }) BOOST_CHECK(!json.contains(key));
    BrowseTrashPage page{ { historicalTrashView() },
                          listingCursor(driveUser, ListingScope::Trash, kTrashOrder, std::int64_t{ 0 }, driveTrash,
                                        uploadSpace, {}, driveNode) };
    auto output = browseTrashResponse(page, rid, cursors);
    BOOST_REQUIRE(output);
    BOOST_CHECK_EQUAL(Json::parse(output.value().body)["items"].size(), 1);
    page.next->position.id = TrashId::parse(uploadParent.toString()).value();
    BOOST_CHECK(!browseTrashResponse(page, rid, cursors));
    value.entry.expiresAt = UtcTime{};
    BOOST_CHECK(!trashedNodeResponse(value, rid));
    BrowseNodePage nodes{ { driveNodeView() },
                          listingCursor(driveUser, ListingScope::Search, kNodeOrder, std::string("家庭"), driveNode,
                                        uploadSpace, {}, {}, SearchText::parse("x").value()) };
    BOOST_CHECK(browseNodesResponse(nodes, rid, cursors));
    nodes.next->position.key = std::string("other");
    BOOST_CHECK(!browseNodesResponse(nodes, rid, cursors));
}
// 核对历史展示字段与存储派生计量的边界。
BOOST_AUTO_TEST_CASE(uploadHistoryAndStorageDerivedFields) {
    auto upload = uploadView();
    auto output = uploadCreatedResponse({ upload, UploadCreateDisposition::Existing }, rid);
    BOOST_REQUIRE(output);
    BOOST_CHECK(Json::parse(output.value().body)["result_deleted_at"].is_null());
    upload.resultDeletedAt = UtcTime{};
    BOOST_CHECK(!uploadCreatedResponse({ upload, UploadCreateDisposition::Existing }, rid));
    upload.state = UploadState::Completed;
    upload.terminalAt = UtcTime{};
    upload.actualSha256 = Sha256::parse(std::string(64, 'a')).value();
    upload.resultNodeId = driveNode;
    output = uploadCreatedResponse({ upload, UploadCreateDisposition::Existing }, rid);
    BOOST_REQUIRE(output);
    auto json = Json::parse(output.value().body);
    BOOST_CHECK_EQUAL(json["result_node_id"], driveNode.toString());
    BOOST_CHECK_EQUAL(json["result_deleted_at"], "1970-01-01T00:00:00.000000Z");
    auto created = uploadCreatedResponse({ upload, UploadCreateDisposition::Existing }, rid);
    BOOST_REQUIRE(created);
    BOOST_CHECK_EQUAL(Json::parse(created.value().body)["result_deleted_at"], json["result_deleted_at"]);
    auto completed = uploadCompleteResponse({ upload, UploadCompleteDisposition::Completed }, rid);
    BOOST_REQUIRE(completed);
    BOOST_CHECK_EQUAL(Json::parse(completed.value().body)["result_deleted_at"], json["result_deleted_at"]);
    auto historical = historyView();
    historical.upload.state = upload.state;
    historical.upload.resultNodeId = upload.resultNodeId;
    historical.upload.resultDeletedAt = upload.resultDeletedAt;
    historical.upload.terminalAt = upload.terminalAt;
    historical.upload.actualSha256 = upload.actualSha256;
    auto listed = browseUploadsResponse({ { historical }, {} }, rid, cursors);
    BOOST_REQUIRE(listed);
    BOOST_CHECK_EQUAL(Json::parse(listed.value().body)["items"][0]["result_deleted_at"], json["result_deleted_at"]);
    auto head = uploadHeadResponse(upload, rid);
    BOOST_REQUIRE(head);
    BOOST_CHECK(head.value().body.empty());
    BOOST_CHECK(head.value().omitLength);
    upload.resultDeletedAt = UtcTime{} - std::chrono::microseconds(1);
    BOOST_CHECK(!uploadCreatedResponse({ upload, UploadCreateDisposition::Existing }, rid));
    auto storage = storageView();
    storage.accounting.retained = ByteCount::from(100).value();
    storage.gc = { ByteCount::from(80).value(), NodeCount::from(3).value(), ByteCount::from(20).value(),
                   NodeCount::from(1).value(), ByteCount::from(5).value(), NodeCount::from(1).value(),
                   ByteCount::from(15).value(), NodeCount::from(2).value() };
    storage.nodes = { NodeCount::from(5).value(), NodeCount::from(2).value(), Revision::from(1).value() };
    auto view = storageResponse(storage, rid);
    BOOST_REQUIRE(view);
    json = Json::parse(view.value().body);
    BOOST_CHECK_EQUAL(json.size(), 19);
    BOOST_CHECK_EQUAL(json["quarantined_bytes"], "5");
    BOOST_CHECK_EQUAL(json["unavailable_bytes"], "15");
    BOOST_CHECK_EQUAL(json["quarantined_objects"], "1");
    BOOST_CHECK_EQUAL(json["unavailable_objects"], "2");
    BOOST_CHECK_EQUAL(json["pending_gc_bytes"], "80");
    BOOST_CHECK_EQUAL(json["pending_gc_objects"], "3");
    BOOST_CHECK_EQUAL(json["deleting_bytes"], "20");
    BOOST_CHECK_EQUAL(json["deleting_objects"], "1");
    BOOST_CHECK_EQUAL(json["used_nodes"], "5");
    BOOST_CHECK_EQUAL(json["reserved_nodes"], "2");
    BOOST_CHECK_EQUAL(json["node_limit"], "100000");
    storage.gc.unavailableBytes = ByteCount::from(16).value();
    BOOST_CHECK(!storageResponse(storage, rid));
    storage.gc.unavailableBytes = ByteCount::from(15).value();
    storage.gc.deletingBytes = ByteCount::from(81).value();
    BOOST_CHECK(!storageResponse(storage, rid));
}
// 文件冲突的机器码稳定，元数据和传输存储不足使用不同状态。
BOOST_AUTO_TEST_CASE(newErrorsHaveStableCodesAndOperationMappingsRemainDistinct) {
    const std::pair<ErrorCode, const char*> errors[] = { { ErrorCode::CrossSpaceMove, "CROSS_SPACE_MOVE" },
                                                         { ErrorCode::DirectoryCycle, "DIRECTORY_CYCLE" },
                                                         { ErrorCode::TreeLimitExceeded, "TREE_LIMIT_EXCEEDED" },
                                                         { ErrorCode::NodeLimitReached, "NODE_LIMIT_REACHED" },
                                                         { ErrorCode::RestoreTargetUnavailable,
                                                           "RESTORE_TARGET_UNAVAILABLE" },
                                                         { ErrorCode::QueryLimitExceeded, "QUERY_LIMIT_EXCEEDED" } };
    for (auto [code, text] : errors) {
        auto response = errorResponse(protocolError(code), rid);
        BOOST_CHECK_EQUAL(Json::parse(response.body)["error"]["code"], text);
        BOOST_CHECK_EQUAL(static_cast<int>(response.headers.statusCode()), code == ErrorCode::QueryLimitExceeded ? 503 : 409);
        BOOST_CHECK(Json::parse(response.body)["error"]["details"].empty());
    }
    BOOST_CHECK_EQUAL(static_cast<int>(errorResponse(protocolError(ErrorCode::StorageFull), rid).headers.statusCode()), 507);
    BOOST_CHECK_EQUAL(static_cast<int>(errorResponse(transferError(ErrorCode::StorageFull), rid).headers.statusCode()), 503);
}
