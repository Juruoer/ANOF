#include <anof/domain/drive/DirectoryPolicy.h>
#include <anof/transport/http/BrowseResponse.h>
#include <anof/transport/http/IdentityResponse.h>
#include <anof/transport/http/internal/BrowseJson.h>
#include <anof/transport/http/internal/IdentityJson.h>
#include <anof/transport/http/internal/JsonOutput.h>
#include <anof/transport/http/internal/NodeJson.h>
namespace anof::http {
namespace {
using Json = nlohmann::json;
/// 将整页结果编码为成功响应，超限时返回内部错误，不截断页面。
Result<JsonResponse> response(const Json& j, RequestId id) {
    // 超限不能返回部分页，也不能把尚未返回项的游标交给客户端。
    if (j.dump().size() > kMaxIdentityResponseBytes) return ErrorCode::InternalError;
    return internal::jsonResponse(200, "OK", id, j, kMaxIdentityResponseBytes);
}
/// 把历史条目及原路径交给回收站共用编码器。
Result<Json> trashJson(const HistoricalTrashView& v) {
    return internal::trashJson(TrashView{ v.instance, v.entry, v.originalPath });
}
/// 从同一历史快照恢复原始目标、隐藏时间和路径。
Result<Json> uploadJson(const UploadHistoryView& v) {
    const auto& u = v.upload;
    if (v.visibility.id != u.id) return ErrorCode::InternalError;
    UploadView view{ v.instance, u.id, u.clientUploadId, u.original.spaceId, u.target, u.original.length,
                     u.durableOffset, u.original.expectedSha256, u.actualSha256, u.state, u.resultNodeId, u.createdAt,
                     u.lastProgressAt, u.expiresAt, u.terminalAt, u.lastError,
                     UploadPresentation{ u.original.target, v.visibility.hiddenAt, v.targetPath }, u.resultDeletedAt };
    return internal::uploadJson(view);
}
/// 核对应用提供的末项节点与游标的位置及目录或搜索范围，不重排页面或推导替代游标。
bool matches(const NodeDetails& v, const BoundListingCursor<NodeSort, NodeId>& c) {
    if (c.binding.space != v.metadata.spaceId || !v.metadata.parentId ||
        (c.binding.scope == ListingScope::Children && c.binding.parent != v.metadata.parentId)) return false;
    ListingKey key;
    switch (c.order.field) {
    case NodeSort::Name:
        key = v.metadata.name;
        break;
    case NodeSort::Kind:
        key = std::int64_t{ std::holds_alternative<DirectoryContent>(v.content) ? 0 : 1 };
        break;
    case NodeSort::Size:
        if (auto file = std::get_if<FileContentMetadata>(&v.content)) key = file->size.value();
        break;
    case NodeSort::CreatedAt:
        key = v.metadata.createdAt.time_since_epoch().count();
        break;
    case NodeSort::UpdatedAt:
        key = v.metadata.updatedAt.time_since_epoch().count();
        break;
    }
    return key == c.position.key;
}
/// 核对回收站末项的排序位置。
bool matches(const HistoricalTrashView& v, const BoundListingCursor<TrashSort, TrashId>& c) {
    const auto& e = v.entry;
    if (c.binding.instance != v.instance || c.binding.space != e.spaceId || (c.binding.root && *c.binding.root != e.rootNodeId)) return false;
    ListingKey key;
    switch (c.order.field) {
    case TrashSort::Name:
        key = e.originalName;
        break;
    case TrashSort::Kind:
        key = std::int64_t{ e.kind == NodeKind::Directory ? 0 : 1 };
        break;
    case TrashSort::Size:
        key = e.logicalBytes.value();
        break;
    case TrashSort::DeletedAt:
        key = e.deletedAt.time_since_epoch().count();
        break;
    case TrashSort::ExpiresAt:
        key = e.expiresAt.time_since_epoch().count();
        break;
    }
    return key == c.position.key;
}
/// 按用户排序字段复算末项的键。
bool matches(const UserProfile& v, const BoundListingCursor<UserSort, UserId>& c) {
    ListingKey key;
    switch (c.order.field) {
    case UserSort::Login:
        key = v.login.value();
        break;
    case UserSort::DisplayName:
        key = v.displayName.value();
        break;
    case UserSort::Role: {
        auto rank = userRoleRank(v.role);
        if (!rank) return false;
        key = rank.value();
        break;
    }
    case UserSort::Status:
        key = userStatusRank(v.enabled);
        break;
    case UserSort::CreatedAt:
        key = v.createdAt.time_since_epoch().count();
        break;
    }
    return key == c.position.key;
}
/// 按邀请排序字段核对末项位置。
bool matches(const InviteInfo& v, const BoundListingCursor<InviteSort, InviteId>& c) {
    if (!c.binding.inviteAsOf) return false;
    ListingKey key;
    switch (c.order.field) {
    case InviteSort::Status:
        key = static_cast<std::int64_t>(inviteStatusRank(v, *c.binding.inviteAsOf));
        break;
    case InviteSort::UsedCount:
        key = v.usedCount.value();
        break;
    case InviteSort::MaxUses:
        key = v.maxUses.value();
        break;
    case InviteSort::CreatedAt:
        key = v.createdAt.time_since_epoch().count();
        break;
    case InviteSort::ExpiresAt:
        key = v.expiresAt.time_since_epoch().count();
        break;
    case InviteSort::RevokedAt:
        if (v.revokedAt) key = v.revokedAt->time_since_epoch().count();
        break;
    }
    return key == c.position.key;
}
/// 核对上传末项的键，保留未完成时间的空值语义。
bool matches(const UploadHistoryView& v, const BoundListingCursor<UploadSort, UploadId>& c) {
    if (c.binding.instance != v.instance || c.binding.user != v.upload.userId) return false;
    const auto& u = v.upload;
    ListingKey key;
    switch (c.order.field) {
    case UploadSort::Name:
        key = u.target.name;
        break;
    case UploadSort::Size:
        key = u.original.length.value();
        break;
    case UploadSort::Status: {
        auto rank = uploadStatusRank(u.state, u.lastError.has_value());
        if (!rank) return false;
        key = static_cast<std::int64_t>(rank.value());
        break;
    }
    case UploadSort::CreatedAt:
        key = u.createdAt.time_since_epoch().count();
        break;
    case UploadSort::CompletedAt:
        if (u.state == UploadState::Completed && u.terminalAt) key = u.terminalAt->time_since_epoch().count();
        break;
    }
    return key == c.position.key;
}
/// 按传入的条目转换器编码并核对最后一个 ID，整页有效后才可返回游标。
template <class Page, class Formatter, class GetId>
Result<Json> pageJson(const Page& page, const CursorAuthenticator& a, Formatter format, GetId getId) {
    if (page.items.size() > 200 || (page.items.empty() && page.next)) return ErrorCode::InternalError;
    Json items = Json::array(), next = nullptr;
    for (const auto& item : page.items) {
        auto j = format(item);
        if (!j) return j.error();
        items.push_back(std::move(j).value());
    }
    // 空页没有可签发的位置，前面的形状检查保证此处可以访问末项。
    if (page.next) {
        if (getId(page.items.back()) != page.next->position.id || !matches(page.items.back(), *page.next)) return ErrorCode::InternalError;
        auto cursor = encodeListingCursor(*page.next, a);
        if (!cursor) return cursor.error();
        next = cursor.value();
    }
    return Json{ { "items", std::move(items) }, { "next_cursor", std::move(next) } };
}
}  // namespace
Result<JsonResponse> browseNodesResponse(const BrowseNodePage& p, RequestId id, const CursorAuthenticator& a) {
    auto j = pageJson(p, a, internal::nodeJson, [](const auto& v) { return v.metadata.id; });
    if (!j) return j.error();
    return response(j.value(), id);
}
Result<JsonResponse> browseUsersResponse(const BrowseUserPage& p, RequestId id, const CursorAuthenticator& a) {
    auto j = pageJson(p, a, internal::userJson, [](const auto& v) { return v.id; });
    if (!j) return j.error();
    return response(j.value(), id);
}
Result<JsonResponse> browseInvitesResponse(const InviteListingPage& p, RequestId id, const CursorAuthenticator& a) {
    if (p.page.next && p.page.next->binding.inviteAsOf != p.asOf) return ErrorCode::InternalError;
    auto j = pageJson(p.page, a, internal::inviteJson, [](const auto& v) { return v.id; });
    if (!j) return j.error();
    auto time = formatUtcTimestamp(p.asOf);
    if (!time) return time.error();
    j.value()["as_of"] = time.value();
    return response(j.value(), id);
}
Result<JsonResponse> browseTrashResponse(const BrowseTrashPage& p, RequestId id, const CursorAuthenticator& a) {
    auto j = pageJson(p, a, trashJson, [](const auto& v) { return v.entry.id; });
    if (!j) return j.error();
    return response(j.value(), id);
}
Result<JsonResponse> browseUploadsResponse(const BrowseUploadPage& p, RequestId id, const CursorAuthenticator& a) {
    auto j = pageJson(p, a, uploadJson, [](const auto& v) { return v.upload.id; });
    if (!j) return j.error();
    return response(j.value(), id);
}
Result<JsonResponse> historicalTrashResponse(const HistoricalTrashView& v, RequestId id) {
    auto j = trashJson(v);
    if (!j) return j.error();
    auto out = response(j.value(), id);
    if (out) out.value().headers.addHeader("ETag", j.value()["etag"].get<std::string>());
    return out;
}
Result<JsonResponse> uploadHistoryResponse(const UploadHistoryView& v, RequestId id) {
    auto j = uploadJson(v);
    if (!j) return j.error();
    return response(j.value(), id);
}
Result<JsonResponse> uploadHistoryLookupResponse(const UploadHistoryView& v, RequestId id) {
    auto j = uploadJson(v);
    if (!j) return j.error();
    return response({ { "items", Json::array({ j.value() }) }, { "next_cursor", nullptr } }, id);
}
Result<JsonResponse> hiddenHistoryResponse(const UploadHistoryVisibility& v, RequestId id) {
    if (!v.hiddenAt) return ErrorCode::InternalError;
    auto time = formatUtcTimestamp(*v.hiddenAt);
    if (!time) return time.error();
    return response({ { "id", v.id.toString() }, { "hidden_at", time.value() } }, id);
}
}  // namespace anof::http
