#include <anof/domain/drive/DirectoryPolicy.h>
#include <anof/transport/http/IdentityResponse.h>
#include <anof/transport/http/internal/FlatJson.h>
#include <anof/transport/http/internal/IdentityJson.h>
#include <anof/transport/http/internal/JsonOutput.h>
#include <anof/transport/http/internal/NodeJson.h>

#include <set>

namespace anof::http {
namespace {
using Json = nlohmann::json;
using internal::quotaJson;
using internal::userJson;
using internal::userTag;
/// 将节点身份和版本绑定为强条件。
std::string nodeTag(const DirectorySnapshot& node) {
    return "\"node-" + node.id.toString() + "-" + std::to_string(node.revision.value()) + "\"";
}
/// 校验邀请时间和计数，仅保留非秘密元信息。
Result<Json> inviteJsonValue(const InviteInfo& invite) {
    auto created = formatUtcTimestamp(invite.createdAt);
    auto expires = formatUtcTimestamp(invite.expiresAt);
    if (!created || !expires || invite.usedCount.value() > invite.maxUses.value()) return ErrorCode::InternalError;
    Json revoked = nullptr;
    if (invite.revokedAt) {
        auto time = formatUtcTimestamp(*invite.revokedAt);
        if (!time) return ErrorCode::InternalError;
        revoked = time.value();
    }
    return Json{ { "id", invite.id.toString() },
                 { "created_by", invite.createdBy.toString() },
                 { "created_at", created.value() },
                 { "expires_at", expires.value() },
                 { "max_uses", invite.maxUses.value() },
                 { "used_count", invite.usedCount.value() },
                 { "revoked_at", std::move(revoked) } };
}
/// 根据节点类型验证文件专属字段后生成详情。
Result<Json> nodeJsonValue(const NodeDetails& node) {
    const auto& metadata = node.metadata;
    const auto* file = std::get_if<FileContentMetadata>(&node.content);
    if (metadata.parentId ? !validateDirectoryName(metadata.name) : (!metadata.name.empty() || file)) return ErrorCode::InternalError;
    auto created = formatUtcTimestamp(metadata.createdAt);
    auto updated = formatUtcTimestamp(metadata.updatedAt);
    if (!created || !updated) return ErrorCode::InternalError;
    Json json{ { "id", metadata.id.toString() },
               { "space_id", metadata.spaceId.toString() },
               { "parent_id", metadata.parentId ? Json(metadata.parentId->toString()) : Json(nullptr) },
               { "name", metadata.name },
               { "created_by", metadata.createdBy.toString() },
               { "created_at", created.value() },
               { "updated_at", updated.value() },
               { "etag", nodeTag(metadata) },
               { "kind", file ? "file" : "directory" } };
    if (file) {
        constexpr char digits[] = "0123456789abcdef";
        std::string hash;
        hash.reserve(64);
        for (const auto byte : file->sha256) {
            hash += digits[byte >> 4];
            hash += digits[byte & 15];
        }
        json["size"] = std::to_string(file->size.value());
        json["sha256"] = std::move(hash);
    }
    return json;
}
/// 为身份表示应用独立的响应容量上限。
JsonResponse response(int status, RequestId id, const Json& json) {
    return internal::jsonResponse(status, status == 201 ? "Created" : "OK", id, json, kMaxIdentityResponseBytes);
}
/// 将会话令牌或邀请码追加到已序列化的响应对象，避免将秘密放入 JSON 树。
/// 调用方须先验证其他字段，传入固定键名和领域已验证、无需 JSON 转义的令牌。
void appendSecret(JsonResponse& output, std::string_view key, std::string_view token) {
    output.body.reserve(output.body.size() + key.size() + token.size() + 6);
    output.body.pop_back();
    output.body += ",\"";
    output.body.append(key);
    output.body += "\":\"";
    output.body.append(token);
    output.body += "\"}";
}
}  // namespace

Result<JsonResponse> registeredUserResponse(const UserProfile& user, RequestId id) {
    auto json = userJson(user);
    if (!json) return json.error();
    return response(201, id, json.value());
}
Result<JsonResponse> userProfileResponse(const UserProfile& user, RequestId id) {
    auto json = userJson(user);
    if (!json) return json.error();
    auto output = response(200, id, json.value());
    output.headers.addHeader("ETag", userTag(user));
    return output;
}
Result<JsonResponse> currentUserResponse(const CurrentUserView& current, RequestId id) {
    auto json = userJson(current.user);
    if (!json) return json.error();
    json.value()["instance_id"] = current.instanceId.toString();
    auto output = response(200, id, json.value());
    output.headers.addHeader("ETag", userTag(current.user));
    return output;
}
JsonResponse serverInfoResponse(ServerInfo info, RequestId id) {
    Json capabilities{ { "sharing", info.sharing },
                       { "share_save", info.shareSave },
                       { "preview", info.preview },
                       { "preview_utf16", info.previewUtf16 },
                       { "preview_quicktime", info.previewQuickTime },
                       { "session_management", info.sessionManagement },
                       { "security_events", info.securityEvents },
                       { "admin_audit_events", info.adminAuditEvents },
                       { "storage_statistics", info.storageStatistics },
                       { "cookie_login", info.cookieLogin } };
    return response(200, id, { { "api_version", "v1" }, { "capabilities", std::move(capabilities) } });
}

Result<JsonResponse> sessionListResponse(const ActiveSessionList& list, RequestId id) {
    // 调低签发上限不驱逐旧登录，实际列表只受硬上限约束。
    if (list.items.size() > kSessionListLimit) return ErrorCode::InternalError;
    Json items = Json::array();
    std::set<std::string> seen;
    const ActiveSession* previous = nullptr;
    bool current = false;
    for (const auto& item : list.items) {
        const auto key = item.id.toString();
        if (!seen.insert(key).second || (current && item.current) || item.createdAt >= item.expiresAt ||
            (item.mode != CredentialMode::Cookie && item.mode != CredentialMode::Bearer))
            return ErrorCode::InternalError;
        if (previous && (item.createdAt > previous->createdAt ||
                         (item.createdAt == previous->createdAt && key < previous->id.toString())))
            return ErrorCode::InternalError;
        previous = &item;
        current = current || item.current;
        auto created = formatUtcTimestamp(item.createdAt);
        auto expires = formatUtcTimestamp(item.expiresAt);
        if (!created || !expires) return ErrorCode::InternalError;
        if (!item.origin) return ErrorCode::InternalError;
        auto origin = internal::originJson(item.origin);
        if (!origin) return origin.error();
        items.push_back({ { "session_id", key },
                          { "credential_mode", item.mode == CredentialMode::Cookie ? "cookie" : "bearer" },
                          { "created_at", created.value() },
                          { "expires_at", expires.value() },
                          { "current", item.current } });
        items.back().update(origin.value());
    }
    if (!current) return ErrorCode::InternalError;
    return response(200, id, { { "items", std::move(items) }, { "max_active_sessions", list.maxActiveSessions.value() } });
}

Result<JsonResponse> cookieLoginResponse(LoginResult result, RequestId id, UtcTime now) {
    auto user = userJson(result.user);
    auto expires = formatUtcTimestamp(result.expiresAt);
    if (!user || !expires || !SecretToken::session(result.accessToken.view())) return ErrorCode::InternalError;
    auto output = response(201, id, { { "user", user.value() }, { "expires_at", expires.value() }, { "credential_mode", "cookie" } });
    // 秘密只进入最终 Set-Cookie，不进入 JSON DOM 或日志。
    std::string cookie;
    struct ClearCookie {
        std::string& value;
        ~ClearCookie() { internal::clearText(value); }
    } clear{ cookie };
    cookie.reserve(128);
    cookie = "__Host-anof_session=";
    cookie.append(result.accessToken.view());
    cookie += "; Path=/; Secure; HttpOnly; SameSite=Strict; Max-Age=" + std::to_string(result.remainingSeconds(now));
    output.headers.addHeader("Set-Cookie", cookie);
    return output;
}
Result<JsonResponse> loginResponse(LoginResult result, RequestId id) {
    auto user = userJson(result.user);
    auto expires = formatUtcTimestamp(result.expiresAt);
    if (!user || !expires || !SecretToken::session(result.accessToken.view())) return ErrorCode::InternalError;
    auto output = response(201, id, { { "user", user.value() }, { "expires_at", expires.value() }, { "token_type", "Bearer" } });
    appendSecret(output, "access_token", result.accessToken.view());
    return output;
}
namespace {
/// 创建和回看共用令牌编码，调用方提供对应的成功状态。
Result<JsonResponse> inviteWithToken(const InviteInfo& info, const SecretToken& token, int status, RequestId id) {
    auto invite = inviteJsonValue(info);
    if (!invite || !SecretToken::invite(token.view())) return ErrorCode::InternalError;
    auto output = response(status, id, { { "invite", invite.value() } });
    appendSecret(output, "token", token.view());
    return output;
}
}  // namespace
Result<JsonResponse> createdInviteResponse(CreatedInvite result, RequestId id) {
    return inviteWithToken(result.invite, result.token, 201, id);
}
Result<JsonResponse> revealedInviteResponse(RevealedInvite result, RequestId id) {
    return inviteWithToken(result.invite, result.token, 200, id);
}
JsonResponse noContentResponse(RequestId id) {
    JsonResponse output;
    output.headers.setStatusCode(static_cast<muduox::net::HttpResponse::HttpStatusCode>(204));
    output.headers.setStatusMessage("No Content");
    output.headers.addHeader("Cache-Control", "no-store");
    output.headers.addHeader("X-Request-ID", id.toString());
    return output;
}
Result<JsonResponse> spacesResponse(const std::vector<SpaceView>& spaces, RequestId id) {
    if (spaces.size() != 2 || spaces[0].space.id == spaces[1].space.id || spaces[0].space.kind == spaces[1].space.kind)
        return ErrorCode::InternalError;
    const SpaceView* ordered[] = { &spaces[0], &spaces[1] };
    if (ordered[1]->space.id < ordered[0]->space.id) std::swap(ordered[0], ordered[1]);
    Json items = Json::array();
    for (const auto* item : ordered) {
        const auto& space = item->space;
        const char* kind = nullptr;
        switch (space.kind) {
        case SpaceKind::Private:
            if (!space.ownerId || item->myContribution) return ErrorCode::InternalError;
            kind = "private";
            break;
        case SpaceKind::Public:
            if (space.ownerId || !item->myContribution) return ErrorCode::InternalError;
            kind = "public";
            break;
        }
        if (!kind) return ErrorCode::InternalError;
        items.push_back(
            { { "id", space.id.toString() },
              { "kind", kind },
              { "owner_id", space.ownerId ? Json(space.ownerId->toString()) : Json(nullptr) },
              { "root_node_id", space.rootNodeId.toString() },
              { "quota", quotaJson(item->quota) },
              { "my_contribution_quota", item->myContribution ? quotaJson(*item->myContribution) : Json(nullptr) } });
    }
    return response(200, id, { { "items", std::move(items) } });
}
Result<JsonResponse> nodeResponse(const NodeDetails& node, RequestId id) {
    auto json = nodeJsonValue(node);
    if (!json) return json.error();
    auto output = response(200, id, json.value());
    output.headers.addHeader("ETag", nodeTag(node.metadata));
    return output;
}
namespace internal {
Result<nlohmann::json> nodeJson(const NodeDetails& node) { return nodeJsonValue(node); }
}  // namespace internal
namespace internal {
Result<nlohmann::json> inviteJson(const InviteInfo& value) { return inviteJsonValue(value); }
}  // namespace internal
}  // namespace anof::http
