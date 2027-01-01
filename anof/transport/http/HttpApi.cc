#include <anof/transport/http/AccountRequest.h>
#include <anof/transport/http/AccountResponse.h>
#include <anof/transport/http/BrowseHandlers.h>
#include <anof/transport/http/BrowserSecurity.h>
#include <anof/transport/http/DownloadResponse.h>
#include <anof/transport/http/DownloadStream.h>
#include <anof/transport/http/DriveHandlers.h>
#include <anof/transport/http/HttpApi.h>
#include <anof/transport/http/IdentityResponse.h>
#include <anof/transport/http/IdentityStream.h>
#include <anof/transport/http/RequestCredentials.h>
#include <anof/transport/http/TransferRequest.h>
#include <anof/transport/http/TransferResponse.h>
#include <anof/transport/http/UploadStream.h>
#include <anof/transport/http/internal/AccountDeletionHandler.h>
#include <anof/transport/http/internal/ActivityHandler.h>
#include <anof/transport/http/internal/AdminResourceHandler.h>
#include <anof/transport/http/internal/BatchHandler.h>
#include <anof/transport/http/internal/Sharing.h>
#include <anof/transport/http/internal/TransferPolicyHandler.h>
#include <muduox/net/EventLoop.h>
#include <muduox/net/middleware/AdmissionLimits.h>
#include <muduox/net/router/RouterHttpAdapter.h>

#include <chrono>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace anof::http {
using namespace muduox::net;
namespace {
/// 启动时拒绝重叠或无效注册，避免留下部分可用的路由表。
void registered(const Router::RegisterResult& result) {
    if (result.code != Router::RegisterCode::Success) throw std::logic_error("HTTP route registration failed");
}
/// 在未收完整个请求前拒绝处理，关闭连接以隔离未消费的字节。
HttpRequestDecision reject(ProtocolError error, RequestId id) {
    return HttpRequestDecision::respond(errorResponse(error, id).buffered(true),
                                        HttpRequestDecision::BodyDisposition::Close);
}
/// 将已验证的无正文命令移入流回调，等输入结束后再投递。
template <typename Command, typename Value, typename Formatter, typename Dispatcher>
HttpRequestDecision bodylessDecision(Parsed<Command> parsed, Dispatcher& dispatcher, RequestContext context,
                                     Formatter formatter, const std::function<bool()>& ready) {
    if (const auto* error = std::get_if<ProtocolError>(&parsed)) return reject(*error, context.requestId);
    // 选择阶段结束后只保留自有类型化命令，不借用 route params 或 query。
    return HttpRequestDecision::streaming(makeIdentityStream<Command, Value>(
        dispatcher, context, RequestBody::None,
        [command = std::get<Command>(std::move(parsed))](std::string_view) -> Parsed<Command> { return command; },
        formatter, ready));
}
}  // namespace

HttpApi::HttpApi(const SessionTokenCodec& codec, const RequestIdentity& identity, std::function<bool()> ready,
                 CreateDirectoryStream stream, IdentityDispatcher& identityDispatcher,
                 InviteHistoryDispatcher& inviteHistory, AccountDeletionDispatcher& accountDeletionDispatcher,
                 TransferDispatcher& transferDispatcher, DriveDispatcher& driveDispatcher,
                 BrowseDispatcher& browseDispatcher, ManagementBatchDispatcher& managementBatch,
                 DriveBatchDispatcher& driveBatch, TransferPolicyDispatcher& policyDispatcher,
                 TransferCapacityDispatcher& capacityDispatcher, AdminResourceDispatcher& resources,
                 ShareDispatcher& shares, ShareActionDispatcher& actions, HistoryDeletionDispatcher& deletion,
                 OverviewDispatcher& overview, const CursorAuthenticator& cursorAuthenticator,
                 const InstanceConfiguration& configuration, SessionManagementDispatcher& sessions,
                 ActivityDispatcher& activity, ServerInfo capabilities, HttpObservation observation, HttpApiOptions options)
    : identityDispatcher_(identityDispatcher),
      transferDispatcher_(transferDispatcher),
      driveDispatcher_(driveDispatcher),
      trace_(identity, std::move(observation)) {
    if (!ready || !stream || options.maxInFlight == 0 || options.maxInFlight > 128 ||
        !std::isfinite(options.bodySeconds) || options.bodySeconds <= 0 || options.bodySeconds > 15 ||
        !std::isfinite(options.responseSeconds) || options.responseSeconds <= 0 || options.responseSeconds > 30 ||
        !std::isfinite(options.patchBodySeconds) || options.patchBodySeconds <= 0 || options.patchBodySeconds > 300 ||
        !std::isfinite(options.patchResponseSeconds) || options.patchResponseSeconds <= 0 ||
        options.patchResponseSeconds > 60 || !std::isfinite(options.contentResponseSeconds) ||
        options.contentResponseSeconds <= 0 || options.contentResponseSeconds > 21600) {
        throw std::invalid_argument("Invalid HTTP API configuration");
    }
    const BrowserSecurity security(configuration);
    auto router = std::make_shared<Router>();
    // 端点策略将 metadata 绑定到实际 callable；注册占位 callable 不应被执行。
    const auto unbound = [](const HttpRequest&, const Router::RouteParams&, HttpResponse*) {
        throw std::logic_error("Unbound HTTP endpoint");
    };
    registered(router->addRoute(HttpRequest::kGet, "/api/v1/server/info", unbound, 0));
    registered(router->addRoute(HttpRequest::kGet, "/health/live", unbound, 0));
    registered(router->addRoute(HttpRequest::kGet, "/health/ready", unbound, 0));
    registered(router->addStreamRoute(
        HttpRequest::kPost, "/api/v1/nodes",
        [](const HttpRequest&, const Router::RouteParams&, const auto&) -> HttpStreamCallbacks {
            throw std::logic_error("Unbound HTTP stream");
        },
        kMaxJsonBytes));
    for (const auto* path : { "/api/v1/auth/sessions",
                              "/api/v1/admin/quota-defaults",
                              "/api/v1/admin/overview",
                              "/api/v1/admin/runtime",
                              "/api/v1/users/me/security-events",
                              "/api/v1/admin/users/:user_id/security-events",
                              "/api/v1/admin/audit-events",
                              "/api/v1/admin/storage/statistics",
                              "/api/v1/shares",
                              "/api/v1/shares/:share_id",
                              "/api/v1/shared/:share_id",
                              "/api/v1/shared/:share_id/nodes/:node_id/children",
                              "/api/v1/users/me/upload-capacity",
                              "/api/v1/users/me/download-concurrency",
                              "/api/v1/admin/users/:user_id/download-concurrency",
                              "/api/v1/users/me/upload-concurrency",
                              "/api/v1/admin/users/:user_id/upload-concurrency",
                              "/api/v1/users/me/transfer-rates",
                              "/api/v1/admin/transfer-rate-defaults",
                              "/api/v1/admin/users/:user_id/transfer-rates",
                              "/api/v1/admin/user-deletions",
                              "/api/v1/users/me",
                              "/api/v1/spaces",
                              "/api/v1/nodes/:node_id",
                              "/api/v1/nodes/:node_id/children",
                              "/api/v1/admin/users",
                              "/api/v1/admin/users/:user_id",
                              "/api/v1/admin/users/:user_id/deletion",
                              "/api/v1/admin/spaces/:space_id/quota",
                              "/api/v1/admin/spaces/:space_id/contributions/:user_id/quota" }) {
        registered(router->addStreamRoute(
            HttpRequest::kGet, path,
            [](const HttpRequest&, const Router::RouteParams&, const auto&) -> HttpStreamCallbacks {
                throw std::logic_error("Unbound HTTP read stream");
            },
            0));
    }
    for (const auto* path :
         { "/api/v1/auth/register", "/api/v1/auth/sessions", "/api/v1/admin/user-deletions/batch",
           "/api/v1/admin/users/batch/disable", "/api/v1/admin/invites/batch/revoke",
           "/api/v1/admin/invites/batch/delete", "/api/v1/shares", "/api/v1/shares/:share_id/reveal",
           "/api/v1/shared/:share_id/access", "/api/v1/shared/:share_id/save", "/api/v1/shares/batch/revoke",
           "/api/v1/shares/batch/delete", "/api/v1/admin/invites/:invite_id/reveal", "/api/v1/nodes/batch/move",
           "/api/v1/nodes/batch/trash", "/api/v1/trash/batch/restore", "/api/v1/trash/batch/purge",
           "/api/v1/admin/invites" }) {
        registered(router->addStreamRoute(
            HttpRequest::kPost, path,
            [](const HttpRequest&, const Router::RouteParams&, const auto&) -> HttpStreamCallbacks {
                throw std::logic_error("Unbound HTTP identity stream");
            },
            kMaxJsonBytes));
    }
    registered(router->addStreamRoute(
        HttpRequest::kGet, "/api/v1/admin/invites",
        [](const HttpRequest&, const Router::RouteParams&, const auto&) -> HttpStreamCallbacks {
            throw std::logic_error("Unbound HTTP invites stream");
        },
        0));
    for (const auto* path : { "/api/v1/auth/session", "/api/v1/auth/sessions/:session_id", "/api/v1/admin/invites/:invite_id/history",
                              "/api/v1/shares/:share_id/history", "/api/v1/uploads/:upload_id/history" }) {
        registered(router->addStreamRoute(
            HttpRequest::kDelete, path,
            [](const HttpRequest&, const Router::RouteParams&, const auto&) -> HttpStreamCallbacks {
                throw std::logic_error("Unbound HTTP delete stream");
            },
            0));
    }
    for (auto path : { "/api/v1/auth/sessions/revoke-others", "/api/v1/shares/:share_id/revoke", "/api/v1/admin/invites/:invite_id/revoke" })
        registered(router->addStreamRoute(
            HttpRequest::kPost, path,
            [](const HttpRequest&, const Router::RouteParams&, const auto&) -> HttpStreamCallbacks {
                throw std::logic_error("Unbound revoke stream");
            },
            0));
    for (const auto& route :
         { std::pair{ HttpRequest::kPatch, "/api/v1/users/me" },
           std::pair{ HttpRequest::kPost, "/api/v1/users/me/password" },

           { HttpRequest::kPut, "/api/v1/admin/users/:user_id/download-concurrency" },
           { HttpRequest::kPut, "/api/v1/admin/users/:user_id/upload-concurrency" },
           { HttpRequest::kPut, "/api/v1/admin/quota-defaults" },
           { HttpRequest::kPut, "/api/v1/admin/transfer-rate-defaults" },
           { HttpRequest::kPut, "/api/v1/admin/users/:user_id/transfer-rates" },
           { HttpRequest::kPost, "/api/v1/users/me/deletion" },
           { HttpRequest::kPost, "/api/v1/admin/users/:user_id/deletion" },
           std::pair{ HttpRequest::kPatch, "/api/v1/admin/users/:user_id" },
           std::pair{ HttpRequest::kPut, "/api/v1/admin/spaces/:space_id/quota" },
           std::pair{ HttpRequest::kPut, "/api/v1/admin/spaces/:space_id/contributions/:user_id/quota" } }) {
        registered(router->addStreamRoute(
            route.first, route.second,
            [](const HttpRequest&, const Router::RouteParams&, const auto&) -> HttpStreamCallbacks {
                throw std::logic_error("Unbound HTTP account stream");
            },
            kMaxJsonBytes));
    }
    for (const auto& route : { std::pair{ HttpRequest::kPost, "/api/v1/uploads" },
                               { HttpRequest::kGet, "/api/v1/uploads" },
                               { HttpRequest::kGet, "/api/v1/uploads/:upload_id" },
                               { HttpRequest::kHead, "/api/v1/uploads/:upload_id" },
                               { HttpRequest::kPatch, "/api/v1/uploads/:upload_id" },
                               { HttpRequest::kDelete, "/api/v1/uploads/:upload_id" },

                               { HttpRequest::kPost, "/api/v1/uploads/:upload_id/complete" },
                               { HttpRequest::kGet, "/api/v1/admin/storage" },
                               { HttpRequest::kPut, "/api/v1/admin/storage" } }) {
        const std::size_t limit = route.first == HttpRequest::kPatch ? static_cast<std::size_t>(kMaxPatchBytes)
                                  : (route.first == HttpRequest::kPost || route.first == HttpRequest::kPut)
                                      ? kMaxJsonBytes
                                      : 0;
        registered(router->addStreamRoute(
            route.first, route.second,
            [](const HttpRequest&, const Router::RouteParams&, const auto&) -> HttpStreamCallbacks {
                throw std::logic_error("Unbound upload stream");
            },
            limit));
    }
    for (auto path : { "/api/v1/nodes/:node_id/content", "/api/v1/shared/:share_id/nodes/:node_id/content",
                       "/api/v1/nodes/:node_id/preview", "/api/v1/shared/:share_id/nodes/:node_id/preview" })
        for (const auto method : { HttpRequest::kGet, HttpRequest::kHead }) {
            registered(router->addStreamRoute(
                method, path,
                [](const HttpRequest&, const Router::RouteParams&, const auto&) -> HttpStreamCallbacks {
                    throw std::logic_error("Unbound download stream");
                },
                0));
        }
    for (const auto& route : { std::pair{ HttpRequest::kPatch, "/api/v1/nodes/:node_id" },
                               { HttpRequest::kPost, "/api/v1/nodes/:node_id/copy" },
                               { HttpRequest::kDelete, "/api/v1/nodes/:node_id" },
                               { HttpRequest::kGet, "/api/v1/search" },
                               { HttpRequest::kGet, "/api/v1/trash" },
                               { HttpRequest::kGet, "/api/v1/trash/:node_id" },
                               { HttpRequest::kPost, "/api/v1/trash/:node_id/restore" },
                               { HttpRequest::kDelete, "/api/v1/trash/:node_id" } }) {
        registered(router->addStreamRoute(
            route.first, route.second,
            [](const HttpRequest&, const Router::RouteParams&, const auto&) -> HttpStreamCallbacks {
                throw std::logic_error("Unbound drive stream");
            },
            route.first == HttpRequest::kPatch || route.first == HttpRequest::kPost ? kMaxJsonBytes : 0));
    }
    RouterHttpOptions routing;
    routing.methodNotAllowed = true;
    RouterHttpAdapter adapter(
        router, [](const auto&, auto* response) { response->setStatusCode(HttpResponse::k404NotFound); }, routing);
    // 选择器由 server 持有。
    // 复制策略和回调，只借用由运行时维持寿命的端口。
    auto terminal = [adapter, trace = trace_, &codec, dispatcher = &identityDispatcher_, &inviteHistory,
                     &accountDeletionDispatcher, uploads = &transferDispatcher_, drive = &driveDispatcher_,
                     &browseDispatcher, &managementBatch, &driveBatch, &policyDispatcher, &capacityDispatcher,
                     &resources, &shares, &actions, &deletion, &overview, &cursorAuthenticator, &sessions, &activity, capabilities, security,
                     ready = std::move(ready), stream = std::move(stream),
                     options](const HttpRequest& request, const HttpRequestMetadata& metadata,
                              const BrowserRequest& browser) {
        const auto id = trace.requestId(metadata.exchange);
        // onMiss 无 metadata；在本次选择中把 ID 绑定到 404，保留 Router 的 405 分支。
        bool missed = false;
        auto decision = adapter.select(
            request, metadata,
            [&](const HttpRequest& head, const HttpRequestMetadata&, RouterEndpointSelectionHandle selection,
                HttpRequestDecision original) {
                HttpRequestDecision selected = [&] {
                    if (selection->match.endpoint->pattern == "/health/live") {
                        return HttpRequestDecision::buffered(
                            [id](const auto&, auto* response) { *response = liveResponse(id).buffered(false); });
                    }
                    if (selection->match.endpoint->pattern == "/health/ready") {
                        return HttpRequestDecision::buffered([id, ready](const auto&, auto* response) {
                            *response = healthResponse(ready(), id).buffered(false);
                        });
                    }
                    // 健康检查要能报告未就绪状态，其余路由此时不得接纳新工作。
                    if (!ready()) return reject(ProtocolError::TemporarilyUnavailable, id);
                    const auto& pattern = selection->match.endpoint->pattern;
                    if (pattern == "/api/v1/server/info") {
                        if (auto error = validateBodylessHeaders(head.headers())) return reject(*error, id);
                        if (auto error = validateNoQuery(head.query())) return reject(*error, id);
                        if (auto error = validateOptionalCredentials(head.headers())) return reject(*error, id);
                        return HttpRequestDecision::buffered([id, capabilities](const auto&, auto* response) {
                            *response = serverInfoResponse(capabilities, id).buffered(false);
                        });
                    }
                    if (head.method() == HttpRequest::kPost &&
                        (pattern == "/api/v1/auth/register" || pattern == "/api/v1/auth/sessions")) {
                        if (const auto error = validateNoQuery(head.query())) return reject(*error, id);
                        if (const auto error = validateJsonContentHeaders(head.headers())) return reject(*error, id);
                        if (pattern == "/api/v1/auth/register") {
                            return HttpRequestDecision::streaming(makeIdentityStream<RegisterCommand, UserProfile>(
                                *dispatcher, id, RequestBody::Json,
                                [security, browser](std::string_view body) -> Parsed<RegisterCommand> {
                                    auto parsed = parseRegisterJson(body, browser.source);
                                    if (auto* error = std::get_if<ProtocolError>(&parsed)) return *error;
                                    auto value = std::get<RegistrationRequest>(std::move(parsed));
                                    if (auto error = security.anonymousMode(value.mode, browser)) return *error;
                                    return std::move(value.command);
                                },
                                registeredUserResponse, ready));
                        }
                        return HttpRequestDecision::streaming(makeIdentityStream<LoginCommand, LoginResult>(
                            *dispatcher, id, RequestBody::Json,
                            [security, browser, client = loginClient(head.headers())](std::string_view body) -> Parsed<LoginCommand> {
                                auto parsed = parseLoginJson(body, browser.source, client);
                                if (auto* error = std::get_if<ProtocolError>(&parsed)) return *error;
                                auto command = std::get<LoginCommand>(std::move(parsed));
                                if (auto error = security.anonymousMode(command.mode, browser)) return *error;
                                // 登录模式来自收齐后的正文。
                                // 响应只共享本次交换的选择，不能从 Cookie 是否存在推断。
                                browser.response->loginMode = command.mode;
                                return command;
                            },
                            [state = browser.response](LoginResult result, RequestId requestId) {
                                if (state->loginMode != CredentialMode::Cookie)
                                    return loginResponse(std::move(result), requestId);
                                auto now = std::chrono::time_point_cast<std::chrono::microseconds>(
                                    std::chrono::system_clock::now());
                                return cookieLoginResponse(std::move(result), requestId, now);
                            },
                            ready));
                    }
                    if (pattern.find("/api/v1/shared/") == 0)
                        return internal::visitorDecision(
                            head, pattern, Router::findParam(selection->match.params, "share_id"),
                            Router::findParam(selection->match.params, "node_id"), id, browser, security, codec, shares,
                            actions, cursorAuthenticator, ready);
                    const auto credential = readRequestCredentials(head.headers(), codec);
                    if (const auto* error = std::get_if<ProtocolError>(&credential)) return reject(*error, id);
                    const auto credentials = std::get<RequestCredentials>(credential);
                    const RequestContext context{ { credentials.digest, credentials.mode }, id };
                    if (pattern == "/api/v1/users/me/security-events" ||
                        pattern == "/api/v1/admin/users/:user_id/security-events" ||
                        pattern == "/api/v1/admin/audit-events" || pattern == "/api/v1/admin/storage/statistics")
                        return internal::activityDecision(head, pattern, Router::findParam(selection->match.params, "user_id"),
                                                          context, activity, cursorAuthenticator, ready);
                    if (pattern == "/api/v1/users/me/deletion" || pattern == "/api/v1/admin/users/:user_id/deletion") {
                        std::optional<UserId> target;
                        if (pattern == "/api/v1/admin/users/:user_id/deletion") {
                            const auto raw = Router::findParam(selection->match.params, "user_id");
                            if (!raw) return reject(ProtocolError::InternalError, id);
                            auto user = UserId::parse(*raw);
                            if (!user) return reject(ProtocolError::InvalidArgument, id);
                            target = user.value();
                        }
                        return internal::accountDeletionDecision(head, context, target, browser.source,
                                                                 accountDeletionDispatcher, ready);
                    }
                    if (pattern == "/api/v1/admin/quota-defaults" || pattern == "/api/v1/admin/overview" ||
                        pattern == "/api/v1/admin/runtime")
                        return internal::adminResourceDecision(head, pattern, context, resources, overview, ready);
                    if (auto policy = internal::policyDecision(head, pattern,
                                                               Router::findParam(selection->match.params, "user_id"),
                                                               context, policyDispatcher, capacityDispatcher, ready))
                        return std::move(*policy);
                    if (auto batch = internal::batchDecision(head, pattern, context, browser.source, managementBatch,
                                                             driveBatch, deletion, shares, cursorAuthenticator, ready))
                        return std::move(*batch);
                    if (pattern.find("/api/v1/shares") == 0)
                        return internal::ownerDecision(head, pattern,
                                                       Router::findParam(selection->match.params, "share_id"), context,
                                                       shares, cursorAuthenticator, ready);
                    if (pattern == "/api/v1/uploads/:upload_id/history") {
                        if (auto e = validateNoQuery(head.query())) return reject(*e, id);
                        if (auto e = validateBodylessHeaders(head.headers())) return reject(*e, id);
                        if (head.headers().contains("If-Match")) return reject(ProtocolError::InvalidArgument, id);
                        auto raw = Router::findParam(selection->match.params, "upload_id");
                        if (!raw) return reject(ProtocolError::InternalError, id);
                        auto key = parseUploadId(*raw);
                        if (auto e = std::get_if<ProtocolError>(&key)) return reject(*e, id);
                        return bodylessDecision<DeleteUploadHistoryCommand, void>(
                            DeleteUploadHistoryCommand{ std::get<UploadId>(key) }, deletion, context, noContentResponse,
                            ready);
                    }
                    // 浏览操作先按方法和路径认领，上传 HEAD 仍须落到单项控制命令。
                    auto browseId = Router::findParam(selection->match.params, "node_id");
                    if (!browseId) browseId = Router::findParam(selection->match.params, "upload_id");
                    if (auto browseSelected = browseDecision(head, pattern, browseId, context, browseDispatcher,
                                                             cursorAuthenticator, ready))
                        return std::move(*browseSelected);
                    if (auto selectedDrive =
                            driveDecision(head, pattern, Router::findParam(selection->match.params, "node_id"), context,
                                          *drive, ready))
                        return std::move(*selectedDrive);
                    if (pattern == "/api/v1/nodes/:node_id/content" || pattern == "/api/v1/nodes/:node_id/preview") {
                        if (auto error = validateNoQuery(head.query())) return reject(*error, id);
                        if (auto error = validateBodylessHeaders(head.headers())) return reject(*error, id);
                        const auto raw = Router::findParam(selection->match.params, "node_id");
                        if (!raw) return reject(ProtocolError::InternalError, id);
                        const auto node = NodeId::parse(*raw);
                        if (!node || node.value().toString() != *raw) return reject(ProtocolError::InvalidArgument, id);
                        auto headers = copyDownloadConditions(head.headers());
                        if (auto* error = std::get_if<ProtocolError>(&headers)) return reject(*error, id);
                        return HttpRequestDecision::streaming(makeDownloadStream(
                            *uploads, context,
                            { node.value(), head.method() == HttpRequest::kHead,
                              pattern == "/api/v1/nodes/:node_id/preview" ? ContentPurpose::Preview
                                                                          : ContentPurpose::Attachment },
                            std::get<HttpHeaders>(std::move(headers)), ready));
                    }
                    if (pattern == "/api/v1/uploads" || pattern == "/api/v1/uploads/:upload_id" ||
                        pattern == "/api/v1/uploads/:upload_id/complete" || pattern == "/api/v1/admin/storage") {
                        const bool json = head.method() == HttpRequest::kPost || head.method() == HttpRequest::kPut;
                        if (auto error = validateNoQuery(head.query())) return reject(*error, id);
                        if (json) {
                            if (auto error = validateJsonContentHeaders(head.headers())) return reject(*error, id);
                        } else if (head.method() != HttpRequest::kPatch) {
                            if (auto error = validateBodylessHeaders(head.headers())) return reject(*error, id);
                        }
                        if (pattern == "/api/v1/uploads") {
                            if (head.method() == HttpRequest::kPost)
                                return HttpRequestDecision::streaming(
                                    makeIdentityStream<CreateUploadCommand, UploadCreated>(
                                        *uploads, context, RequestBody::Json, parseCreateUpload, uploadCreatedResponse,
                                        ready, transferError));
                            return reject(ProtocolError::InternalError, id);
                        }
                        if (pattern == "/api/v1/admin/storage") {
                            if (head.method() == HttpRequest::kGet)
                                return HttpRequestDecision::streaming(
                                    makeIdentityStream<GetStorageCommand, StorageView>(
                                        *uploads, context, RequestBody::None,
                                        [](auto) -> Parsed<GetStorageCommand> { return GetStorageCommand{}; },
                                        storageResponse, ready, transferError));
                            auto condition = parseStorageCondition(head.headers());
                            if (auto* error = std::get_if<ProtocolError>(&condition)) return reject(*error, id);
                            return HttpRequestDecision::streaming(
                                makeIdentityStream<SetStorageBudgetCommand, StorageView>(
                                    *uploads, context, RequestBody::Json,
                                    [condition = std::get<StorageCondition>(condition)](auto body) {
                                        return parseStorageUpdate(body, condition);
                                    },
                                    storageResponse, ready, transferError));
                        }
                        auto raw = Router::findParam(selection->match.params, "upload_id");
                        if (!raw) return reject(ProtocolError::InternalError, id);
                        auto parsed = parseUploadId(*raw);
                        if (auto* error = std::get_if<ProtocolError>(&parsed)) return reject(*error, id);
                        const auto uploadId = std::get<UploadId>(parsed);
                        if (pattern == "/api/v1/uploads/:upload_id/complete")
                            return HttpRequestDecision::streaming(
                                makeIdentityStream<CompleteUploadCommand, UploadCompletionAccepted>(
                                    *uploads, context, RequestBody::Json,
                                    [uploadId](auto body) { return parseCompleteUpload(body, uploadId); },
                                    uploadCompleteResponse, ready, transferError));
                        if (head.method() == HttpRequest::kPatch) {
                            auto command = parsePatchHeaders(head.headers(), uploadId);
                            if (auto* error = std::get_if<ProtocolError>(&command)) return reject(*error, id);
                            return HttpRequestDecision::streaming(
                                makeUploadPatchStream(*uploads, context, std::get<PreparePatchCommand>(command)));
                        }
                        if (head.method() == HttpRequest::kDelete)
                            return HttpRequestDecision::streaming(makeIdentityStream<CancelUploadCommand, void>(
                                *uploads, context, RequestBody::None,
                                [uploadId](auto) -> Parsed<CancelUploadCommand> {
                                    return CancelUploadCommand{ uploadId };
                                },
                                noContentResponse, ready, transferError));
                        if (head.method() != HttpRequest::kHead) return reject(ProtocolError::InternalError, id);
                        return HttpRequestDecision::streaming(makeIdentityStream<GetUploadCommand, UploadView>(
                            *uploads, context, RequestBody::None,
                            [uploadId](auto) -> Parsed<GetUploadCommand> { return GetUploadCommand{ uploadId }; },
                            uploadHeadResponse, ready, transferError));
                    }

                    if (pattern == "/api/v1/nodes") {
                        if (const auto error = validateJsonContentHeaders(head.headers())) return reject(*error, id);
                        return HttpRequestDecision::streaming([context, stream](const auto& req, const auto& writer) {
                            return stream(context, req, writer);
                        });
                    }
                    if (pattern == "/api/v1/admin/invites/:invite_id/reveal") {
                        if (auto error = validateNoQuery(head.query())) return reject(*error, id);
                        if (head.headers().contains("If-Match")) return reject(ProtocolError::InvalidArgument, id);
                        if (auto error = validateJsonContentHeaders(head.headers())) return reject(*error, id);
                        auto raw = Router::findParam(selection->match.params, "invite_id");
                        if (!raw) return reject(ProtocolError::InternalError, id);
                        // 请求参数只在选择时有效。保留独立 ID，交付原码前再次核对结果归属。
                        auto invite = InviteId::parse(*raw);
                        if (!invite) return reject(ProtocolError::InvalidArgument, id);
                        return HttpRequestDecision::streaming(makeIdentityStream<RevealInviteCommand, RevealedInvite>(
                            inviteHistory, context, RequestBody::Json,
                            [key = invite.value()](auto body) { return parseRevealInvite(body, key); },
                            [key = invite.value()](RevealedInvite result, RequestId requestId) -> Result<JsonResponse> {
                                if (result.invite.id != key) return ErrorCode::InternalError;
                                return revealedInviteResponse(std::move(result), requestId);
                            },
                            ready));
                    }
                    if (pattern == "/api/v1/admin/invites" && head.method() == HttpRequest::kPost) {
                        if (const auto error = validateNoQuery(head.query())) return reject(*error, id);
                        if (const auto error = validateJsonContentHeaders(head.headers())) return reject(*error, id);
                        return HttpRequestDecision::streaming(makeIdentityStream<CreateInviteCommand, CreatedInvite>(
                            *dispatcher, context, RequestBody::Json, parseCreateInviteJson, createdInviteResponse,
                            ready));
                    }
                    const bool quotaWrite = head.method() == HttpRequest::kPut &&
                                            (pattern == "/api/v1/admin/spaces/:space_id/quota" ||
                                             pattern == "/api/v1/admin/spaces/:space_id/contributions/:user_id/quota");
                    if (head.method() == HttpRequest::kPatch || pattern == "/api/v1/users/me/password" || quotaWrite) {
                        if (const auto error = validateNoQuery(head.query())) return reject(*error, id);
                        if (const auto error = validateJsonContentHeaders(head.headers())) return reject(*error, id);
                        auto condition = parseAccountCondition(head.headers());
                        if (const auto* error = std::get_if<ProtocolError>(&condition)) return reject(*error, id);
                        // 保留条件的原始资源绑定，应用取得当前权限和快照后再决定是否匹配。
                        const auto expected = std::get<AccountCondition>(std::move(condition));
                        if (pattern == "/api/v1/users/me") {
                            return HttpRequestDecision::streaming(
                                makeIdentityStream<UpdateDisplayNameCommand, UserProfile>(
                                    *dispatcher, context, RequestBody::Json,
                                    [expected](std::string_view body) {
                                        return parseUpdateDisplayNameJson(body, expected);
                                    },
                                    userProfileResponse, ready));
                        }
                        if (pattern == "/api/v1/users/me/password") {
                            return HttpRequestDecision::streaming(makeIdentityStream<ChangePasswordCommand, void>(
                                *dispatcher, context, RequestBody::Json,
                                [expected, ownedSource = browser.source](std::string_view body) {
                                    return parseChangePasswordJson(body, expected, ownedSource);
                                },
                                noContentResponse, ready));
                        }
                        if (pattern == "/api/v1/admin/users/:user_id") {
                            const auto userId = Router::findParam(selection->match.params, "user_id");
                            if (!userId) return reject(ProtocolError::InternalError, id);
                            auto user = parseGetUser(*userId);
                            if (const auto* error = std::get_if<ProtocolError>(&user)) return reject(*error, id);
                            return HttpRequestDecision::streaming(
                                makeIdentityStream<SetUserEnabledCommand, AdminUserView>(
                                    *dispatcher, context, RequestBody::Json,
                                    [expected, target = std::get<GetUserCommand>(user).id](std::string_view body) {
                                        return parseSetUserEnabledJson(body, target, expected);
                                    },
                                    adminUserResponse, ready));
                        }
                        const auto spaceId = Router::findParam(selection->match.params, "space_id");
                        const auto userId = Router::findParam(selection->match.params, "user_id");
                        if (!spaceId ||
                            (pattern == "/api/v1/admin/spaces/:space_id/contributions/:user_id/quota" && !userId))
                            return reject(ProtocolError::InternalError, id);
                        auto scope = parseQuotaScope(*spaceId, userId);
                        if (const auto* error = std::get_if<ProtocolError>(&scope)) return reject(*error, id);
                        return HttpRequestDecision::streaming(makeIdentityStream<SetQuotaLimitCommand, ManagedQuota>(
                            *dispatcher, context, RequestBody::Json,
                            [expected, target = std::get<QuotaScope>(scope)](std::string_view body) {
                                return parseSetQuotaLimitJson(body, target, expected);
                            },
                            managedQuotaResponse, ready, quotaUpdateError));
                    }
                    if (const auto error = validateBodylessHeaders(head.headers())) return reject(*error, id);
                    if (const auto error = validateNoQuery(head.query())) return reject(*error, id);
                    if (pattern == "/api/v1/users/me") {
                        return bodylessDecision<GetMeCommand, CurrentUserView>(GetMeCommand{}, *dispatcher, context,
                                                                               currentUserResponse, ready);
                    }
                    if (pattern == "/api/v1/spaces") {
                        return bodylessDecision<ListSpacesCommand, std::vector<SpaceView>>(
                            ListSpacesCommand{}, *dispatcher, context, spacesResponse, ready);
                    }
                    if (pattern == "/api/v1/auth/sessions") {
                        return bodylessDecision<ListSessionsCommand, ActiveSessionList>(
                            ListSessionsCommand{}, sessions, context, sessionListResponse, ready);
                    }
                    if (pattern == "/api/v1/auth/sessions/:session_id") {
                        const auto raw = Router::findParam(selection->match.params, "session_id");
                        if (!raw) return reject(ProtocolError::InternalError, id);
                        auto target = SessionId::parse(*raw);
                        if (!target) return reject(ProtocolError::InvalidArgument, id);
                        return bodylessDecision<RevokeSessionCommand, void>(
                            RevokeSessionCommand{ target.value() }, sessions, context, noContentResponse, ready);
                    }
                    if (pattern == "/api/v1/auth/sessions/revoke-others") {
                        return bodylessDecision<RevokeOtherSessionsCommand, void>(
                            RevokeOtherSessionsCommand{}, sessions, context, noContentResponse, ready);
                    }
                    if (pattern == "/api/v1/auth/session") {
                        return bodylessDecision<LogoutCommand, void>(LogoutCommand{}, *dispatcher, context,
                                                                     noContentResponse, ready);
                    }

                    if (pattern == "/api/v1/admin/invites/:invite_id/history" ||
                        pattern == "/api/v1/admin/invites/:invite_id/revoke") {
                        if (head.headers().contains("If-Match")) return reject(ProtocolError::InvalidArgument, id);
                        auto raw = Router::findParam(selection->match.params, "invite_id");
                        if (!raw) return reject(ProtocolError::InternalError, id);
                        if (head.method() == HttpRequest::kPost)
                            return bodylessDecision<RevokeInviteCommand, void>(parseRevokeInvite(*raw), *dispatcher,
                                                                               context, noContentResponse, ready);
                        auto key = InviteId::parse(*raw);
                        if (!key) return reject(ProtocolError::InvalidArgument, id);
                        return bodylessDecision<DeleteInviteCommand, void>(DeleteInviteCommand{ key.value() }, deletion,
                                                                           context, noContentResponse, ready);
                    }
                    if (pattern == "/api/v1/admin/users/:user_id") {
                        const auto userId = Router::findParam(selection->match.params, "user_id");
                        if (!userId) return reject(ProtocolError::InternalError, id);
                        return bodylessDecision<GetUserCommand, AdminUserView>(parseGetUser(*userId), *dispatcher,
                                                                               context, adminUserResponse, ready);
                    }
                    if (pattern == "/api/v1/admin/spaces/:space_id/quota" ||
                        pattern == "/api/v1/admin/spaces/:space_id/contributions/:user_id/quota") {
                        const auto spaceId = Router::findParam(selection->match.params, "space_id");
                        const auto userId = Router::findParam(selection->match.params, "user_id");
                        if (!spaceId ||
                            (pattern == "/api/v1/admin/spaces/:space_id/contributions/:user_id/quota" && !userId))
                            return reject(ProtocolError::InternalError, id);
                        auto scope = parseQuotaScope(*spaceId, userId);
                        if (const auto* error = std::get_if<ProtocolError>(&scope)) return reject(*error, id);
                        return bodylessDecision<GetQuotaCommand, ManagedQuota>(
                            GetQuotaCommand{ std::get<QuotaScope>(std::move(scope)) }, *dispatcher, context,
                            managedQuotaResponse, ready);
                    }
                    const auto nodeId = Router::findParam(selection->match.params, "node_id");
                    if (!nodeId) return reject(ProtocolError::InternalError, id);
                    if (pattern == "/api/v1/nodes/:node_id") {
                        return bodylessDecision<GetNodeCommand, NodeDetails>(parseGetNode(*nodeId), *dispatcher,
                                                                             context, nodeResponse, ready);
                    }

                    return reject(ProtocolError::InternalError, id);
                }();
                selected.attributes().merge(original.attributes());
                // 覆盖不同业务的等待预算时保留路由已经施加的正文上限。
                if (selection->match.endpoint->pattern != "/health/live" &&
                    selection->match.endpoint->pattern != "/health/ready") {
                    const bool patch = head.method() == HttpRequest::kPatch &&
                                       selection->match.endpoint->pattern == "/api/v1/uploads/:upload_id";
                    const bool content =
                        selection->match.endpoint->pattern == "/api/v1/nodes/:node_id/preview" ||
                        selection->match.endpoint->pattern == "/api/v1/shared/:share_id/nodes/:node_id/preview" ||
                        selection->match.endpoint->pattern == "/api/v1/nodes/:node_id/content" ||
                        selection->match.endpoint->pattern == "/api/v1/shared/:share_id/nodes/:node_id/content";
                    selected.attributes()
                        .restrictBodyTimeout(patch ? options.patchBodySeconds : options.bodySeconds)
                        .restrictResponseTimeout(content ? options.contentResponseSeconds
                                                 : patch ? options.patchResponseSeconds
                                                         : options.responseSeconds);
                }
                return selected;
            },
            [&](const auto&, const auto&, const RouterSelectionResult& selection) {
                missed = selection.kind == RouterDispatchKind::OnMiss;
            });
        // 仅替换真正未命中，不覆盖 Router 的 405/Allow。
        if (missed) {
            auto missing = reject(ProtocolError::NotFound, id);
            missing.attributes().merge(decision.attributes());
            return missing;
        }
        return decision;
    };
    InFlightLimitOptions limit;
    limit.perKey = options.maxInFlight;
    limit.total = options.maxInFlight;
    limit.admission.maxKeys = 1;
    limit.admission.rejected = [trace = trace_](const auto&, const auto& metadata, const auto&) {
        return errorResponse(ProtocolError::TemporarilyUnavailable, trace.requestId(metadata.exchange)).buffered(true);
    };
    InFlightLimiter limiter(limit);
    selector_ = [terminal = std::move(terminal), admission = limiter.middleware(), security, trace = trace_](
                    const auto& request, const auto& metadata) {
        // 来源检查也要覆盖未命中和限流响应，不能只放进各业务回调。
        auto inspected = security.inspect(request, metadata);
        if (auto* error = std::get_if<ProtocolError>(&inspected))
            return reject(*error, trace.requestId(metadata.exchange));
        const auto browser = std::get<BrowserRequest>(std::move(inspected));
        auto admitted =
            compose([&](const auto& head, const auto& info) { return terminal(head, info, browser); }, { admission });
        auto decision = admitted(request, metadata);
        decision.attributes().addResponseHeaderPolicy(BrowserSecurity::responsePolicy(browser.response));
        return decision;
    };
}

void HttpApi::configure(HttpServer& server) {
    server.getLoop()->assertInLoopThread();
    if (configured_) throw std::logic_error("HTTP API already configured");
    server.setThreadNum(0);
    // 让 writer 和调度完成通知回到同一个循环，避免跨线程推进交换。
    HttpRequestLimits limits;
    limits.bodyBytes = static_cast<std::size_t>(kMaxPatchBytes);
    server.setRequestLimits(limits);
    HttpTimeouts timeouts;
    timeouts.headers = 15;
    timeouts.idle = 60;
    timeouts.body = 300;
    timeouts.response = 21600;
    timeouts.write = 3600;
    timeouts.close = 5;
    server.setTimeouts(timeouts);
    HttpOutputLimits output;
    output.highWaterBytes = 1024 * 1024;
    server.setOutputLimits(output);
    server.setExchangeObserverFactory(trace_.observerFactory());
    server.setResponseHeaderPolicy(trace_.headerPolicy());
    server.setHttpRequestSelector(selector_);
    configured_ = true;
}
}  // namespace anof::http
