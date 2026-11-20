#include <anof/transport/http/DriveResponse.h>
#include <anof/transport/http/Pagination.h>
#include <anof/transport/http/internal/JsonOutput.h>
#include <anof/transport/http/internal/NodeJson.h>
namespace anof::http {
namespace {
using Json = nlohmann::json;
std::string tag(const TrashEntry& e) { return "\"trash-" + e.id.toString() + "-" + std::to_string(e.revision.value()) + "\""; }
Result<Json> trashJsonValue(const TrashView& view) {
    const auto& e = view.entry;
    if (!validateTrashEntry(e) || view.originalPath.segments().empty() || view.originalPath.segments().back() != e.originalName) return ErrorCode::InternalError;
    auto deleted = formatUtcTimestamp(e.deletedAt), expires = formatUtcTimestamp(e.expiresAt);
    if (!deleted || !expires) return ErrorCode::InternalError;
    return Json{ { "id", e.id.toString() }, { "instance_id", view.instanceId.toString() }, { "space_id", e.spaceId.toString() }, { "root_node_id", e.rootNodeId.toString() }, { "original_parent_id", e.originalParentId.toString() }, { "original_path_segments", view.originalPath.segments() }, { "name", e.originalName }, { "kind", e.kind == NodeKind::File ? "file" : "directory" }, { "deleted_at", deleted.value() }, { "expires_at", expires.value() }, { "revision", std::to_string(e.revision.value()) }, { "etag", tag(e) }, { "node_count", std::to_string(e.nodeCount.value()) }, { "logical_bytes", std::to_string(e.logicalBytes.value()) } };
}
}  // namespace
Result<JsonResponse> restoredNodeResponse(const NodeDetails& node, RequestId id) {
    auto value = nodeResponse(node, id);
    if (value) value.value().headers.addHeader("Location", "/api/v1/nodes/" + node.metadata.id.toString());
    return value;
}
Result<JsonResponse> copiedNodeResponse(const NodeDetails& node, RequestId id) {
    auto value = restoredNodeResponse(node, id);
    if (value) {
        value.value().headers.setStatusCode(muduox::net::HttpResponse::k201Created);
        value.value().headers.setStatusMessage("Created");
    }
    return value;
}
Result<JsonResponse> trashResponse(const TrashView& view, RequestId id) {
    auto json = trashJsonValue(view);
    if (!json) return json.error();
    auto response = internal::jsonResponse(200, "OK", id, json.value(), kMaxIdentityResponseBytes);
    response.headers.addHeader("ETag", tag(view.entry));
    return response;
}
Result<JsonResponse> trashedNodeResponse(const TrashView& view, RequestId id) {
    auto response = trashResponse(view, id);
    if (response) response.value().headers.addHeader("Location", "/api/v1/trash/" + view.entry.id.toString());
    return response;
}
namespace internal {
Result<nlohmann::json> trashJson(const TrashView& value) { return trashJsonValue(value); }
}  // namespace internal
}  // namespace anof::http
