#include <anof/transport/http/BrowseHandlers.h>
#include <anof/transport/http/BrowseResponse.h>
#include <anof/transport/http/DriveRequest.h>
#include <anof/transport/http/DriveResponse.h>
#include <anof/transport/http/IdentityStream.h>
#include <anof/transport/http/RequestCredentials.h>
#include <anof/transport/http/internal/JsonOutput.h>
namespace anof::http {
namespace {
using namespace muduox::net;
/// 在投递前生成带交换标识的失败响应。
HttpRequestDecision reject(ProtocolError e, RequestId id) { return HttpRequestDecision::respond(errorResponse(e, id).buffered(true)); }
/// 把读取命令保留至无正文请求完成，再提交到浏览端口。
template <class Command, class Value, class Formatter>
HttpRequestDecision read(Result<Command> c, RequestContext ctx, BrowseDispatcher& d, Formatter f, const std::function<bool()>& ready) {
    if (!c) return reject(protocolError(c.error().code), ctx.requestId);
    return HttpRequestDecision::streaming(makeIdentityStream<Command, Value>(
        d, ctx, RequestBody::None, [command = std::move(c).value()](auto) -> Parsed<Command> { return command; }, f,
        ready));
}
}  // namespace
std::optional<HttpRequestDecision> browseDecision(const HttpRequest& r, std::string_view pattern,
                                                  std::optional<std::string_view> raw, RequestContext ctx,
                                                  BrowseDispatcher& d, const CursorAuthenticator& a,
                                                  const std::function<bool()>& ready) {
    const bool children = pattern == "/api/v1/nodes/:node_id/children";
    const bool search = pattern == "/api/v1/search";
    const bool trash = pattern == "/api/v1/trash";
    const bool users = pattern == "/api/v1/admin/users";
    const bool invites = pattern == "/api/v1/admin/invites" && r.method() == HttpRequest::kGet;
    const bool uploads = pattern == "/api/v1/uploads" && r.method() == HttpRequest::kGet;
    const bool upload = pattern == "/api/v1/uploads/:upload_id" && r.method() == HttpRequest::kGet;
    const bool historical = pattern == "/api/v1/trash/:node_id" && r.method() == HttpRequest::kGet;
    const bool restore = pattern == "/api/v1/trash/:node_id/restore";
    if (!children && !search && !trash && !users && !invites && !uploads && !upload && !historical && !restore)
        return {};
    if (auto e = restore ? validateJsonContentHeaders(r.headers()) : validateBodylessHeaders(r.headers()))
        return reject(*e, ctx.requestId);
    if (children) {
        if (!raw) return reject(ProtocolError::InternalError, ctx.requestId);
        return read<BrowseChildrenCommand, BrowseNodePage>(
            parseBrowseChildren(*raw, r.query(), a), ctx, d,
            [&a](const auto& v, auto id) { return browseNodesResponse(v, id, a); }, ready);
    }
    if (search)
        return read<BrowseSearchCommand, BrowseNodePage>(
            parseBrowseSearch(r.query(), a), ctx, d,
            [&a](const auto& v, auto id) { return browseNodesResponse(v, id, a); }, ready);
    if (trash)
        return read<BrowseTrashCommand, BrowseTrashPage>(
            parseBrowseTrash(r.query(), a), ctx, d,
            [&a](const auto& v, auto id) { return browseTrashResponse(v, id, a); }, ready);
    if (users)
        return read<BrowseUsersCommand, BrowseUserPage>(
            parseBrowseUsers(r.query(), a), ctx, d,
            [&a](const auto& v, auto id) { return browseUsersResponse(v, id, a); }, ready);
    if (invites)
        return read<BrowseInvitesCommand, InviteListingPage>(
            parseBrowseInvites(r.query(), a), ctx, d,
            [&a](const auto& v, auto id) { return browseInvitesResponse(v, id, a); }, ready);
    if (uploads) {
        auto q = parseBrowseUploads(r.query(), a);
        if (!q) return reject(protocolError(q.error().code), ctx.requestId);
        if (auto find = std::get_if<FindUploadHistoryCommand>(&q.value()))
            return HttpRequestDecision::streaming(makeIdentityStream<FindUploadHistoryCommand, UploadHistoryView, true>(
                d, ctx, RequestBody::None, [cmd = *find](auto) -> Parsed<FindUploadHistoryCommand> { return cmd; },
                [](Result<UploadHistoryView> result, RequestId id) -> Result<JsonResponse> {
                    // 精确键查询仍是列表。只转换未命中，原 ID 查询和其他业务错误保持原语义。
                    if (result) return uploadHistoryLookupResponse(result.value(), id);
                    if (result.error().code == ErrorCode::NotFound)
                        return internal::jsonResponse(
                            200, "OK", id, { { "items", nlohmann::json::array() }, { "next_cursor", nullptr } });
                    return errorResponse(protocolError(result.error().code), id);
                },
                ready));
        return read<BrowseUploadsCommand, BrowseUploadPage>(
            std::get<BrowseUploadsCommand>(q.value()), ctx, d,
            [&a](const auto& v, auto id) { return browseUploadsResponse(v, id, a); }, ready);
    }
    if (auto e = validateNoQuery(r.query())) return reject(*e, ctx.requestId);
    if (!raw) return reject(ProtocolError::InternalError, ctx.requestId);
    if (upload) {
        auto id = UploadId::parse(*raw);
        if (!id || id.value().toString() != *raw) return reject(ProtocolError::InvalidArgument, ctx.requestId);
        return read<GetUploadHistoryCommand, UploadHistoryView>(GetUploadHistoryCommand{ id.value() }, ctx, d,
                                                                uploadHistoryResponse, ready);
    }
    auto id = TrashId::parse(*raw);
    if (!id || id.value().toString() != *raw) return reject(ProtocolError::InvalidArgument, ctx.requestId);
    if (historical)
        return read<GetHistoricalTrashCommand, HistoricalTrashView>(GetHistoricalTrashCommand{ id.value() }, ctx, d,
                                                                    historicalTrashResponse, ready);
    // 保留合法的节点条件，即使类型不同也由应用先检查回收站可见性。
    auto c = parseDriveCondition(r.headers());
    if (auto e = std::get_if<ProtocolError>(&c)) return reject(*e, ctx.requestId);
    auto condition = std::get<DriveCondition>(std::move(c));
    return HttpRequestDecision::streaming(makeIdentityStream<RestoreOriginalPathCommand, NodeDetails>(
        d, ctx, RequestBody::Json,
        [id = id.value(), condition = std::move(condition)](auto body) {
            return parseRestoreOriginalPath(body, id, condition);
        },
        restoredNodeResponse, ready));
}
}  // namespace anof::http
