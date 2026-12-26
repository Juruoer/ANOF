#include <anof/transport/http/AccountRequest.h>
#include <anof/transport/http/IdentityStream.h>
#include <anof/transport/http/RequestCredentials.h>
#include <anof/transport/http/internal/AdminResourceHandler.h>
#include <anof/transport/http/internal/JsonOutput.h>

namespace anof::http::internal {
namespace {
using namespace muduox::net;
nlohmann::json quota(QuotaDelta delta) {
    return { { "bytes", std::to_string(delta.bytes.value()) }, { "nodes", std::to_string(delta.nodes.value()) } };
}
Result<JsonResponse> defaultsResponse(const QuotaDefaultsView& view, RequestId id) {
    auto out = jsonResponse(200, "OK", id, { { "private", quota(view.value.privateSpace()) }, { "contribution", quota(view.value.contribution()) } });
    out.headers.addHeader("ETag", "\"qd." + view.tag.instance.toString() + "." + std::to_string(view.tag.revision.value()) + "\"");
    return out;
}
Result<JsonResponse> limitsResponse(const InstanceTransferLimits& limits, RequestId id) {
    const auto capacity = limits.capacity();
    const auto time = limits.time();
    return jsonResponse(200, "OK", id, {
        { "max_upload_rate_kib_s_total", limits.totalRates().upload.value() },
        { "max_download_rate_kib_s_total", limits.totalRates().download.value() },
        { "max_concurrent_uploads_total", limits.instanceUploads().value() },
        { "max_concurrent_downloads_total", limits.instanceDownloads().value() },
        { "default_concurrent_uploads", limits.defaultUploads().value() },
        { "default_concurrent_downloads", limits.defaultDownloads().value() },
        { "max_active_uploads_per_user", capacity.activeUser.value() },
        { "max_active_uploads_total", capacity.activeInstance.value() },
        { "max_upload_records_per_user", capacity.recordsUser.value() },
        { "max_upload_records_total", capacity.recordsInstance.value() },
        { "upload_idle_timeout_days", time.idle.value() },
        { "upload_max_lifetime_days", time.lifetime.value() },
        { "upload_history_retention_days", time.retention.value() }
    });
}
}  // namespace

HttpRequestDecision adminResourceDecision(const HttpRequest& head, std::string_view pattern, RequestContext ctx,
                                          AdminResourceDispatcher& dispatcher, const std::function<bool()>& ready) {
    auto reject = [&](ProtocolError error) { return HttpRequestDecision::respond(errorResponse(error, ctx.requestId).buffered(true)); };
    if (auto e = validateNoQuery(head.query())) return reject(*e);
    if (head.method() == HttpRequest::kGet) {
        if (auto e = validateBodylessHeaders(head.headers())) return reject(*e);
        if (pattern == "/api/v1/admin/transfer-limits")
            return HttpRequestDecision::streaming(makeIdentityStream<GetInstanceTransferLimits, InstanceTransferLimits>(
                dispatcher, ctx, RequestBody::None, [](auto) -> Parsed<GetInstanceTransferLimits> { return GetInstanceTransferLimits{}; }, limitsResponse, ready));
        return HttpRequestDecision::streaming(makeIdentityStream<GetQuotaDefaults, QuotaDefaultsView>(
            dispatcher, ctx, RequestBody::None, [](auto) -> Parsed<GetQuotaDefaults> { return GetQuotaDefaults{}; }, defaultsResponse, ready));
    }
    if (auto e = validateJsonContentHeaders(head.headers())) return reject(*e);
    auto tag = parseQuotaDefaultsCondition(head.headers());
    if (auto e = std::get_if<ProtocolError>(&tag)) return reject(*e);
    return HttpRequestDecision::streaming(makeIdentityStream<SetQuotaDefaults, QuotaDefaultsView>(
        dispatcher, ctx, RequestBody::Json, [expected = std::get<QuotaDefaultsTag>(tag)](auto body) { return parseQuotaDefaultsJson(body, expected); },
        defaultsResponse, ready));
}
}  // namespace anof::http::internal
