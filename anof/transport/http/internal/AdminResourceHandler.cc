#include <anof/transport/http/AccountRequest.h>
#include <anof/transport/http/IdentityStream.h>
#include <anof/transport/http/RequestCredentials.h>
#include <anof/transport/http/internal/AdminResourceHandler.h>
#include <anof/transport/http/internal/JsonOutput.h>

namespace anof::http::internal {
namespace {
using namespace muduox::net;
/// 将注册额度的两个计量编码为十进制字符串。
nlohmann::json quota(QuotaDelta delta) {
    return { { "bytes", std::to_string(delta.bytes.value()) }, { "nodes", std::to_string(delta.nodes.value()) } };
}
/// 用同一结果生成完整额度和强标签，不再发起读取。
Result<JsonResponse> defaultsResponse(const QuotaDefaultsView& view, RequestId id) {
    auto out = jsonResponse(
        200, "OK", id,
        { { "private", quota(view.value.privateSpace()) }, { "contribution", quota(view.value.contribution()) } });
    out.headers.addHeader(
        "ETag", "\"qd." + view.tag.instance.toString() + "." + std::to_string(view.tag.revision.value()) + "\"");
    return out;
}
/// 生成实例传输限制响应，只输出启动快照中允许公开的整数配置，保留未裁剪的账户默认并发。
nlohmann::json limitsJson(const InstanceTransferLimits& limits, const SharingSettings& s) {
    const auto capacity = limits.capacity();
    const auto time = limits.time();
    return { { "max_concurrent_anonymous_downloads", s.maxConcurrentAnonymousDownloads.value() },
             { "max_anonymous_download_rate_kib_s", s.maxAnonymousDownloadRateKibS.value() },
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
             { "upload_history_retention_days", time.retention.value() } };
}
/// 两种刷新方式都使用循环中同一次采样的计数，匿名下载已包含在总数内。
Result<nlohmann::json> usageJson(const RuntimeUsage& v) {
    auto at = formatUtcTimestamp(v.sampledAt);
    if (!v.valid() || !at) return ErrorCode::InternalError;
    return nlohmann::json{ { "concurrent_uploads", v.concurrentUploads },
                           { "concurrent_downloads", v.concurrentDownloads },
                           { "anonymous_downloads", v.anonymousDownloads },
                           { "sampled_at", at.value() } };
}
/// 只组合已授权的快照，不为聚合结果生成可写资源的条件标签。
Result<JsonResponse> overviewResponse(const AdminOverview& v, RequestId id) {
    auto usage = usageJson(v.runtime);
    auto storage = storageJson(v.storage);
    auto at = formatUtcTimestamp(v.metadataSampledAt);
    const auto& s = v.sharing;
    const auto& q = v.quotaDefaults.value;
    if (!usage || !storage || !at || !s.valid() || v.activeShares > 1000000) return ErrorCode::InternalError;
    return jsonResponse(
        200, "OK", id,
        { { "users", { { "registered", v.registered.value() }, { "limit", v.limit.value() } } },
          { "shares", { { "active", v.activeShares } } },
          { "metadata_sampled_at", at.value() },
          { "runtime", usage.value() },
          { "storage", storage.value() },
          { "quota_defaults", { { "private", quota(q.privateSpace()) }, { "contribution", quota(q.contribution()) } } },
          { "transfer_rate_defaults", defaultRatesJson(v.transferRateDefaults) },
          { "transfer_limits", limitsJson(v.transferLimits, s) },
          { "sharing_limits",
            { { "default_expiration_days", s.defaultExpirationDays.value() },
              { "max_expiration_days", s.maxExpirationDays.value() },
              { "max_active_shares_per_user", s.maxActiveSharesPerUser.value() },
              { "max_active_shares_total", s.maxActiveSharesTotal.value() },
              { "share_history_retention_days", s.shareHistoryRetentionDays.value() },
              { "access_session_lifetime_minutes", s.accessSessionLifetimeMinutes.value() } } } });
}
}  // namespace

HttpRequestDecision adminResourceDecision(const HttpRequest& head, std::string_view pattern, RequestContext ctx,
                                          AdminResourceDispatcher& dispatcher, OverviewDispatcher& overview,
                                          const std::function<bool()>& ready) {
    auto reject = [&](ProtocolError error) {
        return HttpRequestDecision::respond(errorResponse(error, ctx.requestId).buffered(true));
    };
    if (auto e = validateNoQuery(head.query())) return reject(*e);
    if (head.method() == HttpRequest::kGet) {
        if (auto e = validateBodylessHeaders(head.headers())) return reject(*e);
        auto empty = [](auto) -> Parsed<std::monostate> { return std::monostate{}; };
        if (pattern == "/api/v1/admin/overview")
            return HttpRequestDecision::streaming(makeIdentityStream<std::monostate, AdminOverview>(
                overview, ctx, RequestBody::None, empty, overviewResponse, ready, protocolError, {},
                &OverviewDispatcher::overview));
        if (pattern == "/api/v1/admin/runtime")
            return HttpRequestDecision::streaming(makeIdentityStream<std::monostate, RuntimeUsage>(
                overview, ctx, RequestBody::None, empty,
                [](const RuntimeUsage& v, RequestId id) -> Result<JsonResponse> {
                    auto j = usageJson(v);
                    if (!j) return j.error();
                    return jsonResponse(200, "OK", id, j.value());
                },
                ready, protocolError, {}, &OverviewDispatcher::runtimeUsage));
        return HttpRequestDecision::streaming(makeIdentityStream<GetQuotaDefaults, QuotaDefaultsView>(
            dispatcher, ctx, RequestBody::None, [](auto) -> Parsed<GetQuotaDefaults> { return GetQuotaDefaults{}; },
            defaultsResponse, ready));
    }
    if (auto e = validateJsonContentHeaders(head.headers())) return reject(*e);
    // 入口只检查标签语法，不能在授权前用当前实例或版本筛掉合法条件。
    auto tag = parseQuotaDefaultsCondition(head.headers());
    if (auto e = std::get_if<ProtocolError>(&tag)) return reject(*e);
    return HttpRequestDecision::streaming(makeIdentityStream<SetQuotaDefaults, QuotaDefaultsView>(
        dispatcher, ctx, RequestBody::Json,
        [expected = std::get<QuotaDefaultsTag>(tag)](auto body) { return parseQuotaDefaultsJson(body, expected); },
        defaultsResponse, ready));
}
}  // namespace anof::http::internal
