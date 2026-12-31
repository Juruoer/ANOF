#include <anof/domain/drive/DirectoryPolicy.h>
#include <anof/transport/http/IdentityResponse.h>
#include <anof/transport/http/IdentityStream.h>
#include <anof/transport/http/RequestCredentials.h>
#include <anof/transport/http/internal/BatchHandler.h>
#include <anof/transport/http/internal/DownloadState.h>
#include <anof/transport/http/internal/FlatJson.h>
#include <anof/transport/http/internal/JsonOutput.h>
#include <anof/transport/http/internal/Sharing.h>

namespace anof::http::internal {
namespace {
using namespace muduox::net;
using Json = nlohmann::json;
using Decision = HttpRequestDecision;
using Shares = Page<ShareInfo, SharePosition>;
using Children = Page<SharedNode, ChildPosition>;

/// 在投递前拒绝请求，未消费的输入不能留给下一次交换。
Decision reject(ProtocolError e, RequestId id) {
    return Decision::respond(errorResponse(e, id).buffered(true), Decision::BodyDisposition::Close);
}
/// 区分访问会话池已满和账户登录会话上限，保留分享材料完整性错误。
ProtocolError shareError(ErrorCode e) {
    if (e == ErrorCode::SessionLimitReached) return ProtocolError::VisitLimitReached;
    if (e == ErrorCode::IntegrityError) return ProtocolError::IntegrityError;
    return protocolError(e);
}
/// 解析小写规范标识，避免同一分享形成不同的 Cookie 路径。
template <class Id>
Result<Id> canonical(std::string_view text) {
    auto id = Id::parse(text);
    if (!id || id.value().toString() != text) return ErrorCode::InvalidArgument;
    return id;
}
/// 读取可省略的密码。省略与提交空字符串含义不同。
bool password(const Field& f, std::optional<PasswordInput>& out) {
    if (!f.seen) return true;
    auto parsed = PasswordInput::parse(f.text);
    if (!parsed) return false;
    out.emplace(std::move(parsed).value());
    return true;
}
/// 创建命令只携带客户端指定的期限，缺省值和配置上限由应用判定。
Parsed<CreateShare> create(std::string_view body) {
    FlatJson j{ { "client_share_id" },
                { "node_id" },
                { "expiration_days", FieldType::Integer, false },
                { "password", FieldType::Text, false } };
    if (auto e = j.parse(body)) return *e;
    auto key = canonical<OperationId>(j[0].text);
    auto node = canonical<NodeId>(j[1].text);
    if (!key || !node) return ProtocolError::InvalidArgument;
    CreateShare cmd{ key.value(), node.value(), {}, {} };
    if (j[2].seen) {
        auto days = ShareDays::from(j[2].integer);
        if (!days) return ProtocolError::InvalidArgument;
        cmd.expirationDays = days.value();
    }
    if (!password(j[3], cmd.password)) return ProtocolError::InvalidArgument;
    return cmd;
}
/// 仅用于展示当前状态和计算 Cookie 剩余秒数，授权截止由应用复核。
UtcTime now() { return std::chrono::time_point_cast<std::chrono::microseconds>(std::chrono::system_clock::now()); }
/// 编码所有者可见的历史快照。未落库的自然到期也按原到期时间展示。
Result<Json> info(const ShareInfo& v, UtcTime at) {
    auto created = formatUtcTimestamp(v.createdAt), expires = formatUtcTimestamp(v.expiresAt);
    if (!created || !expires || !v.validLifecycle() || !validateDirectoryName(v.name)) return ErrorCode::InternalError;
    Json invalid = nullptr;
    const char* state = "active";
    switch (v.state(at)) {
    case ShareState::Active:
        break;
    case ShareState::Revoked:
        state = "revoked";
        break;
    case ShareState::Restored:
        state = "restored";
        break;
    case ShareState::Expired:
        state = "expired";
        invalid = expires.value();
        break;
    }
    if (v.invalidation) {
        auto t = formatUtcTimestamp(v.invalidation->at);
        if (!t) return t.error();
        invalid = t.value();
    }
    return Json{ { "id", v.id.toString() },
                 { "client_share_id", v.clientShareId.toString() },
                 { "node_id", v.node.toString() },
                 { "name", v.name },
                 { "kind", v.kind == NodeKind::File ? "file" : "directory" },
                 { "state", state },
                 { "invalidated_at", invalid },
                 { "created_at", created.value() },
                 { "expires_at", expires.value() },
                 { "link_available", v.linkAvailable },
                 { "password_protected", v.passwordProtected },
                 { "access_count", std::to_string(v.accessCount.value()) },
                 { "download_count", std::to_string(v.downloadCount.value()) } };
}
/// 将已验证的 Base64URL 令牌写入最终正文，避免在 JSON 树中保留秘密副本。
void addToken(JsonResponse& out, std::string_view field, std::string_view token) {
    auto& s = out.body;
    s.reserve(s.size() + field.size() + token.size() + 6);
    s.pop_back();
    s += ",\"";
    s.append(field);
    s += "\":\"";
    s.append(token);
    s += "\"}";
}
/// 创建和回看均须取得可回看的材料，校验失败时不发送令牌。
Result<JsonResponse> link(const ShareLink& value, RequestId id, bool created) {
    auto v = info(value.share, now());
    if (!v || !value.share.linkAvailable) return ErrorCode::InternalError;
    auto out = jsonResponse(created ? 201 : 200, created ? "Created" : "OK", id, { { "share", v.value() } });
    addToken(out, "token", value.token.view());
    return out;
}
/// 验证页面的所有者和末项位置，精确查找禁止生成下一页。
Result<JsonResponse> listing(const Shares& page, const ListShares& cmd, RequestId id, const CursorAuthenticator& auth) {
    if (page.items.size() > static_cast<std::size_t>(cmd.limit.value()) ||
        (cmd.clientShareId && (page.items.size() > 1 || page.next)))
        return ErrorCode::InternalError;
    Json rows = Json::array(), next = nullptr;
    auto at = now();
    for (const auto& row : page.items) {
        if (row.owner != page.items.front().owner || (cmd.cursorOwner && *cmd.cursorOwner != row.owner) ||
            (cmd.clientShareId && *cmd.clientShareId != row.clientShareId))
            return ErrorCode::InternalError;
        auto value = info(row, at);
        if (!value) return value.error();
        rows.push_back(std::move(value).value());
    }
    if (page.next) {
        if (page.items.empty() || page.items.back().id != page.next->id ||
            page.items.back().createdAt != page.next->createdAt)
            return ErrorCode::InternalError;
        auto cursor = shareCursor(page.items.back().owner, cmd.limit, *page.next, auth);
        if (!cursor) return cursor.error();
        next = cursor.value();
    }
    return jsonResponse(200, "OK", id, { { "items", rows }, { "next_cursor", next } }, kMaxIdentityResponseBytes);
}
/// 访客只看到节点标识、名称、类型和文件长度。
Result<Json> nodeJson(const SharedNode& n) {
    if ((n.kind == NodeKind::File) != bool(n.size) || !validateDirectoryName(n.name)) return ErrorCode::InternalError;
    return Json{ { "id", n.id.toString() },
                 { "name", n.name },
                 { "kind", n.size ? "file" : "directory" },
                 { "size", n.size ? Json(std::to_string(n.size->value())) : Json(nullptr) } };
}
/// 从应用返回的本次访问身份生成根信息，不能沿用兑换时的账户模式。
Result<Json> visitJson(const ShareVisit& visit) {
    auto root = nodeJson(visit.root);
    auto expires = formatUtcTimestamp(visit.expiresAt);
    if (!root || !expires) return ErrorCode::InternalError;
    return Json{ { "sharer_masked_name", visit.sharerMaskedName.value() },
                 { "viewer", visit.member ? "member" : "anonymous" },
                 { "root", root.value() },
                 { "expires_at", expires.value() } };
}
/// 只通过请求选定的渠道交付临时令牌，Cookie 路径同时覆盖根查询和原生下载。
Result<JsonResponse> grant(const ShareGrant& result, RequestId id, ShareId share, VisitMode mode) {
    auto data = visitJson(result.visit);
    if (!data) return data.error();
    if (mode == VisitMode::Cookie) data.value()["access_token"] = nullptr;
    auto out = jsonResponse(200, "OK", id, data.value());
    if (mode == VisitMode::Token)
        addToken(out, "access_token", result.token.view());
    else {
        auto seconds = std::chrono::duration_cast<std::chrono::seconds>(result.visit.expiresAt - now()).count();
        std::string value = "__Secure-anof_share=";
        value.reserve(220);
        value.append(result.token.view());
        value += "; Secure; HttpOnly; SameSite=Strict; Path=/api/v1/shared/" + share.toString() +
                 "; Max-Age=" + std::to_string(std::max<std::int64_t>(0, seconds));
        out.headers.addHeader("Set-Cookie", value);
        clearText(value);
    }
    return out;
}
/// 保存一次性命令到收体结束。回调可复制，访问令牌只随命令移动。
template <class Cmd>
auto take(Cmd cmd) {
    return [saved = std::make_shared<Cmd>(std::move(cmd))](auto) -> Parsed<Cmd> { return std::move(*saved); };
}
/// 检查返回的最后一个子项后签发游标，避免把未展示的条目跳过去。
Result<JsonResponse> children(const Children& page, ShareId share, NodeId parent, PageSize limit, RequestId id,
                              const CursorAuthenticator& auth) {
    if (page.items.size() > static_cast<size_t>(limit.value())) return ErrorCode::InternalError;
    Json rows = Json::array(), next = nullptr;
    for (const auto& n : page.items) {
        auto row = nodeJson(n);
        if (!row) return row.error();
        rows.push_back(std::move(row).value());
    }
    if (page.next) {
        if (page.items.empty() || page.items.back().id != page.next->id || page.items.back().name != page.next->name)
            return ErrorCode::InternalError;
        auto cursor = childCursor(share, parent, limit, *page.next, auth);
        if (!cursor) return cursor.error();
        next = cursor.value();
    }
    return jsonResponse(200, "OK", id, { { "items", rows }, { "next_cursor", next } }, kMaxIdentityResponseBytes);
}
}  // namespace
Decision ownerDecision(const HttpRequest& r, std::string_view path, std::optional<std::string_view> raw,
                       RequestContext ctx, ShareDispatcher& d, const CursorAuthenticator& auth,
                       const std::function<bool()>& ready) {
    const auto id = ctx.requestId;
    const bool collection = path == "/api/v1/shares", reveal = path == "/api/v1/shares/:share_id/reveal";
    const bool get = r.method() == HttpRequest::kGet;
    const bool json = reveal || (collection && !get);
    if (auto e = json ? validateJsonContentHeaders(r.headers()) : validateBodylessHeaders(r.headers()))
        return reject(*e, id);
    if (!(collection && get))
        if (auto e = validateNoQuery(r.query())) return reject(*e, id);
    if (!get && r.headers().contains("If-Match")) return reject(ProtocolError::InvalidArgument, id);
    if (collection) {
        if (!get)
            return Decision::streaming(makeIdentityStream<CreateShare, ShareLink>(
                d, ctx, RequestBody::Json, create, [](const ShareLink& v, RequestId req) { return link(v, req, true); },
                ready, shareError));
        auto list = shareQuery(r.query(), auth);
        if (!list) return reject(shareError(list.error().code), id);
        return Decision::streaming(makeIdentityStream<ListShares, Shares>(
            d, ctx, RequestBody::None, take(list.value()),
            [cmd = list.value(), &auth](const Shares& page, RequestId req) { return listing(page, cmd, req, auth); },
            ready, shareError));
    }
    auto key = canonical<ShareId>(raw.value_or(""));
    if (!key) return reject(ProtocolError::InvalidArgument, id);
    auto share = key.value();
    if (get)
        return Decision::streaming(makeIdentityStream<GetShare, ShareInfo>(
            d, ctx, RequestBody::None, take(GetShare{ share }),
            [share](const ShareInfo& v, RequestId req) -> Result<JsonResponse> {
                if (share != v.id) return ErrorCode::InternalError;
                auto data = info(v, now());
                if (!data) return data.error();
                return jsonResponse(200, "OK", req, data.value());
            },
            ready, shareError));
    if (reveal)
        return Decision::streaming(makeIdentityStream<RevealShare, ShareLink>(
            d, ctx, RequestBody::Json,
            [share](auto body) -> Parsed<RevealShare> {
                FlatJson j{};
                if (auto e = j.parse(body)) return *e;
                return RevealShare{ share };
            },
            [share](const ShareLink& v, RequestId req) -> Result<JsonResponse> {
                if (share != v.share.id) return ErrorCode::InternalError;
                return link(v, req, false);
            },
            ready, shareError));
    if (r.method() == HttpRequest::kDelete)
        return Decision::streaming(makeIdentityStream<DeleteShareHistory, void>(
            d, ctx, RequestBody::None, take(DeleteShareHistory{ share }), noContentResponse, ready, shareError));
    return Decision::streaming(makeIdentityStream<RevokeShare, void>(
        d, ctx, RequestBody::None, take(RevokeShare{ share }), noContentResponse, ready, shareError));
}
Decision visitorDecision(const HttpRequest& r, std::string_view path, std::optional<std::string_view> raw,
                         std::optional<std::string_view> node, RequestId id, const BrowserRequest& browser,
                         const BrowserSecurity& security, const SessionTokenCodec& codec, ShareDispatcher& d,
                         ShareActionDispatcher& actions, const CursorAuthenticator& auth,
                         const std::function<bool()>& ready) {
    const bool save = path == "/api/v1/shared/:share_id/save";
    const bool exchange = path == "/api/v1/shared/:share_id/access";
    const bool list = path == "/api/v1/shared/:share_id/nodes/:node_id/children";
    const auto& h = r.headers();
    if (!list)
        if (auto e = validateNoQuery(r.query())) return reject(*e, id);
    if (save && h.contains("If-Match")) return reject(ProtocolError::InvalidArgument, id);
    if (auto e = (save || exchange) ? validateJsonContentHeaders(h) : validateBodylessHeaders(h)) return reject(*e, id);
    auto key = canonical<ShareId>(raw.value_or(""));
    if (!key) return reject(ProtocolError::InvalidArgument, id);
    const auto share = key.value();
    auto parsed = readShareCookie(h);
    if (auto e = std::get_if<ProtocolError>(&parsed)) return reject(*e, id);
    auto cookie = std::get<std::optional<std::string_view>>(parsed);
    using Status = HttpHeaders::SingleStatus;
    auto header = h.getSingle("X-ANOF-Share");
    if (header.status == Status::Multiple ||
        (header.status != Status::Missing && (cookie || exchange || header.value.find(',') != std::string_view::npos)))
        return reject(ProtocolError::InvalidArgument, id);
    // 账户使用 Bearer 时，浏览器仍会自动发送分享 Cookie，保存也必须通过写保护。
    if (save && cookie) {
        if (!security.shareCookiesEnabled()) return reject(ProtocolError::CookieModeDisabled, id);
        if (!browser.sameOrigin) return reject(ProtocolError::RequestOriginRejected, id);
    }
    VisitorContext ctx{ id, {} };
    // 只有未提供账户凭据时才允许匿名，凭据解析失败不得降级。
    if (save || browser.session || h.contains("Authorization")) {
        auto account = readRequestCredentials(h, codec);
        if (auto e = std::get_if<ProtocolError>(&account)) return reject(*e, id);
        auto cred = std::get<RequestCredentials>(account);
        ctx.account = SessionCredential{ cred.digest, cred.mode };
    }
    const bool enabled = security.shareCookiesEnabled();
    if (exchange) {
        // 收体和响应共享模式，不将已有分享 Cookie 当成兑换依据。
        auto mode = std::make_shared<VisitMode>(VisitMode::Token);
        return Decision::streaming(makeIdentityStream<OpenShare, ShareExchange>(
            actions, ctx, RequestBody::Json,
            [share, source = browser.source, same = browser.sameOrigin, enabled, mode](auto body) -> Parsed<OpenShare> {
                FlatJson j{ { "token" }, { "mode" }, { "password", FieldType::Text, false } };
                if (auto e = j.parse(body)) return *e;
                if (j[1].text == "cookie") {
                    if (!enabled) return ProtocolError::CookieModeDisabled;
                    if (!same) return ProtocolError::RequestOriginRejected;
                    *mode = VisitMode::Cookie;
                } else if (j[1].text != "token")
                    return ProtocolError::InvalidArgument;
                auto token = ShareToken::parse(j[0].text);
                if (!token) return ProtocolError::InvalidArgument;
                OpenShare cmd{ share, std::move(token).value(), *mode, {}, source };
                if (!password(j[2], cmd.password)) return ProtocolError::InvalidArgument;
                return cmd;
            },
            [share, mode](const ShareExchange& v, RequestId req) -> Result<JsonResponse> {
                if (auto challenge = std::get_if<SharePasswordChallenge>(&v))
                    return shareChallengeResponse(challenge->sharerMaskedName, req);
                return grant(std::get<ShareGrant>(v), req, share, *mode);
            },
            ready, shareError));
    }
    if (cookie && !enabled) return reject(ProtocolError::CookieModeDisabled, id);
    auto token = VisitToken::parse(cookie.value_or(header.value));
    if (!token) return reject(ProtocolError::NotFound, id);
    ShareAccess access{ share, std::move(token).value() };
    if (save) return saveDecision(actions, RequestContext{ *ctx.account, id }, std::move(access), ready);
    if (!node)
        return Decision::streaming(makeIdentityStream<ShareAccess, ShareVisit>(
            d, ctx, RequestBody::None, take(std::move(access)),
            [](const ShareVisit& v, RequestId req) -> Result<JsonResponse> {
                auto j = visitJson(v);
                if (!j) return j.error();
                return jsonResponse(200, "OK", req, j.value());
            },
            ready, shareError));
    auto target = canonical<NodeId>(*node);
    if (!target) return reject(ProtocolError::InvalidArgument, id);
    if (list) {
        auto cmd = childQuery(r.query(), std::move(access), target.value(), auth);
        if (!cmd) return reject(shareError(cmd.error().code), id);
        auto size = cmd.value().limit;
        return Decision::streaming(makeIdentityStream<ListSharedChildren, Children>(
            d, ctx, RequestBody::None, take(std::move(cmd).value()),
            [share, parent = target.value(), size, &auth](const Children& page, RequestId req) {
                return children(page, share, parent, size, req, auth);
            },
            ready, shareError));
    }
    auto conditions = copyDownloadConditions(h);
    if (auto e = std::get_if<ProtocolError>(&conditions)) return reject(*e, id);
    const bool preview = path == "/api/v1/shared/:share_id/nodes/:node_id/preview";
    OpenDownloadCommand file{ target.value(), r.method() == HttpRequest::kHead,
                              preview ? ContentPurpose::Preview : ContentPurpose::Attachment };
    auto cmd = std::make_shared<OpenSharedDownload>(
        OpenSharedDownload{ std::move(access), file.id, file.metadataOnly, file.purpose });
    return Decision::streaming([&d, ctx, cmd, share, file, headers = std::get<HttpHeaders>(std::move(conditions)),
                                ready](const HttpRequest&, const auto& writer) {
        std::function<void()> started;
        if (file.purpose == ContentPurpose::Attachment) started = [&d, share] { d.downloadStarted(share); };
        return std::make_shared<DownloadState>(
                   [&d, ctx, cmd](Completion<OpenedDownload> done) {
                       return d.submit(ctx, std::move(*cmd), std::move(done));
                   },
                   ctx.request, file, headers, ready, writer, std::move(started))
            ->callbacks();
    });
}
}  // namespace anof::http::internal
