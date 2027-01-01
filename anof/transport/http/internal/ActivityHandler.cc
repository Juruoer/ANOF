#include <anof/transport/http/IdentityStream.h>
#include <anof/transport/http/internal/ActivityHandler.h>

namespace anof::http::internal {
using namespace muduox::net;
HttpRequestDecision activityDecision(const HttpRequest& head, std::string_view pattern,
                                     std::optional<std::string_view> user, RequestContext ctx,
                                     ActivityDispatcher& dispatcher, const CursorAuthenticator& auth,
                                     const std::function<bool()>& ready) {
    auto reject = [&](ProtocolError error) {
        return HttpRequestDecision::respond(errorResponse(error, ctx.requestId).buffered(true),
                                            HttpRequestDecision::BodyDisposition::Close);
    };
    if (auto error = validateBodylessHeaders(head.headers())) return reject(*error);
    if (pattern == "/api/v1/admin/storage/statistics") {
        if (auto error = validateNoQuery(head.query())) return reject(*error);
        return HttpRequestDecision::streaming(makeIdentityStream<StorageStatisticsCommand, StorageComposition>(
            dispatcher, ctx, RequestBody::None,
            [](auto) -> Parsed<StorageStatisticsCommand> { return StorageStatisticsCommand{}; }, statisticsResponse, ready));
    }
    // 视角由静态路由确定，成员路径不能在缺少目标参数时退化为本人查询。
    const bool audit = pattern == "/api/v1/admin/audit-events";
    std::optional<UserId> target, related;
    if (pattern == "/api/v1/admin/users/:user_id/security-events") {
        if (!user) return reject(ProtocolError::InternalError);
        auto id = UserId::parse(*user);
        if (!id) return reject(ProtocolError::InvalidArgument);
        target = id.value();
    }
    auto filter = activityFilter(head.query(), audit ? ActivityScope::Admin : target ? ActivityScope::Member
                                                                                     : ActivityScope::Self,
                                 related, auth);
    if (!filter) return reject(protocolError(filter.error().code));
    if (audit) {
        AuditEventsCommand cmd{ filter.value(), related };
        return HttpRequestDecision::streaming(makeIdentityStream<AuditEventsCommand, AdminAuditPage>(
            dispatcher, ctx, RequestBody::None, [cmd](auto) -> Parsed<AuditEventsCommand> { return cmd; },
            [cmd, &auth](const AdminAuditPage& page, RequestId id) { return auditResponse(page, cmd, id, auth); }, ready));
    }
    SecurityEventsCommand cmd{ filter.value(), target };
    return HttpRequestDecision::streaming(makeIdentityStream<SecurityEventsCommand, SecurityEventPage>(
        dispatcher, ctx, RequestBody::None, [cmd](auto) -> Parsed<SecurityEventsCommand> { return cmd; },
        [cmd, &auth](const SecurityEventPage& page, RequestId id) { return securityResponse(page, cmd, id, auth); }, ready));
}
}  // namespace anof::http::internal
