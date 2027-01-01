#include <anof/transport/http/RequestTrace.h>

#include <utility>

namespace anof::http {
namespace {
/// 从原始目标匹配静态路径模板，失败时也不返回用户提供的路径片段。
std::string_view route(const std::optional<std::string>& target) {
    if (!target) return "unmatched";
    std::string_view path = *target;
    path = path.substr(0, path.find('?'));
    static constexpr std::string_view patterns[] = {
        "/api/v1/admin/quota-defaults",
        "/api/v1/admin/overview",
        "/api/v1/admin/runtime",
        "/api/v1/uploads/:upload_id/history",
        "/api/v1/shares/batch/delete",
        "/api/v1/shares/batch/revoke",
        "/api/v1/shares",
        "/api/v1/shares/:share_id",
        "/api/v1/shares/:share_id/history",
        "/api/v1/shares/:share_id/reveal",
        "/api/v1/shares/:share_id/revoke",
        "/api/v1/shared/:share_id",
        "/api/v1/shared/:share_id/access",
        "/api/v1/shared/:share_id/save",
        "/api/v1/shared/:share_id/nodes/:node_id/children",
        "/api/v1/shared/:share_id/nodes/:node_id/content",
        "/api/v1/shared/:share_id/nodes/:node_id/preview",
        "/api/v1/users/me/upload-capacity",
        "/api/v1/users/me/download-concurrency",
        "/api/v1/admin/users/:user_id/download-concurrency",
        "/api/v1/users/me/upload-concurrency",
        "/api/v1/admin/users/:user_id/upload-concurrency",
        "/api/v1/users/me/transfer-rates",
        "/api/v1/admin/transfer-rate-defaults",
        "/api/v1/admin/users/:user_id/transfer-rates",
        "/api/v1/admin/user-deletions",
        "/api/v1/admin/user-deletions/batch",
        "/api/v1/admin/users/batch/disable",
        "/api/v1/admin/invites/batch/revoke",
        "/api/v1/admin/invites/batch/delete",
        "/api/v1/admin/invites/:invite_id/reveal",
        "/api/v1/admin/invites/:invite_id/history",
        "/api/v1/nodes/batch/move",
        "/api/v1/nodes/batch/trash",
        "/api/v1/trash/batch/restore",
        "/api/v1/trash/batch/purge",
        "/api/v1/admin/invites",
        "/api/v1/admin/invites/:invite_id/revoke",
        "/api/v1/admin/spaces/:space_id/contributions/:user_id/quota",
        "/api/v1/admin/spaces/:space_id/quota",
        "/api/v1/admin/storage",
        "/api/v1/admin/users",
        "/api/v1/admin/users/:user_id",
        "/api/v1/admin/users/:user_id/deletion",
        "/api/v1/auth/register",
        "/api/v1/auth/session",
        "/api/v1/auth/sessions",
        // 路径匹配按声明顺序进行，固定动作须先于动态会话标识。
        "/api/v1/auth/sessions/revoke-others",
        "/api/v1/auth/sessions/:session_id",
        "/api/v1/server/info",
        "/api/v1/users/me/security-events",
        "/api/v1/admin/users/:user_id/security-events",
        "/api/v1/admin/audit-events",
        "/api/v1/admin/storage/statistics",
        "/api/v1/nodes",
        "/api/v1/nodes/:node_id",
        "/api/v1/nodes/:node_id/children",
        "/api/v1/nodes/:node_id/content",
        "/api/v1/nodes/:node_id/preview",
        "/api/v1/nodes/:node_id/copy",
        "/api/v1/search",
        "/api/v1/spaces",
        "/api/v1/trash",
        "/api/v1/trash/:node_id",
        "/api/v1/trash/:node_id/restore",
        "/api/v1/uploads",
        "/api/v1/uploads/:upload_id",
        "/api/v1/uploads/:upload_id/complete",
        "/api/v1/users/me",
        "/api/v1/users/me/password",
        "/api/v1/users/me/deletion",
        "/health/live",
        "/health/ready",
    };
    for (auto pattern : patterns) {
        auto input = path, rest = pattern;
        bool matched = true;
        while (!rest.empty() || !input.empty()) {
            const auto x = input.find('/'), y = rest.find('/');
            const auto a = input.substr(0, x), b = rest.substr(0, y);
            if (b.empty() ? !a.empty() : b.front() == ':' ? a.empty()
                                                          : a != b) {
                matched = false;
                break;
            }
            if (x == std::string_view::npos || y == std::string_view::npos) {
                matched = x == y;
                break;
            }
            input.remove_prefix(x + 1);
            rest.remove_prefix(y + 1);
        }
        if (matched) return pattern;
    }
    return "unmatched";
}
/// 复制观测所需的计数和时间，不保留报告或请求缓冲的引用。
HttpTraceRecord record(RequestId id, const muduox::net::HttpExchangeReport& report) {
    std::optional<int> status;
    if (report.status) status = static_cast<int>(*report.status);
    return { id,
             report.exchange.id,
             report.method,
             status,
             report.source,
             report.input,
             report.requestBodyBytes,
             report.responseBodyBytes,
             report.exchange.started,
             report.committed,
             report.ended,
             report.outcome,
             report.reason,
             route(report.rawTarget) };
}
}  // namespace

RequestTrace::RequestTrace(const RequestIdentity& identity, HttpObservation observation)
    : identity_(&identity), observation_(std::move(observation)) {}

RequestId RequestTrace::requestId(muduox::net::HttpExchangeId exchange) const {
    return identity_->forExchange(exchange.connection, exchange.request);
}

muduox::net::HttpResponseHeaderPolicy RequestTrace::headerPolicy() const {
    return [trace = *this](const auto& request, auto, auto, auto& headers) {
        headers.set("X-Request-ID", trace.requestId(request.exchange).toString());
        // 附件和预览保留各自的 private 指令，其余响应仍强制 no-store。
        const auto cache = headers.view().getSingle("Cache-Control").value;
        if (cache != "private,no-store" && cache != "private, no-store")
            headers.set("Cache-Control", "no-store");
    };
}

muduox::net::HttpExchangeObserverFactory RequestTrace::observerFactory() const {
    return [trace = *this](const muduox::net::HttpExchangeStart& start) {
        const auto id = trace.requestId(start.id);
        muduox::net::HttpExchangeObserver observer;
        if (trace.observation_.committed) {
            observer.committed = [id, sink = trace.observation_.committed](const auto& report) {
                sink(record(id, report));
            };
        }
        if (trace.observation_.finished) {
            observer.finished = [id, sink = trace.observation_.finished](const auto& report) {
                sink(record(id, report));
            };
        }
        return observer;
    };
}
}  // namespace anof::http
