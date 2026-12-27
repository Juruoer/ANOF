#include <anof/transport/http/AccountRequest.h>
#include <anof/transport/http/BrowserSecurity.h>
#include <anof/transport/http/IdentityStream.h>
#include <anof/transport/http/RequestCredentials.h>
#include <anof/transport/http/internal/AccountDeletionHandler.h>
#include <anof/transport/http/internal/FlatJson.h>
#include <anof/transport/http/internal/JsonOutput.h>

namespace anof::http::internal {
namespace {
/// 输出公开的注销阶段名称。
const char* phaseName(DeletionPhase phase) {
    switch (phase) {
    case DeletionPhase::Transfers:
        return "TRANSFERS";
    case DeletionPhase::PrivateTree:
        return "PRIVATE_TREE";
    case DeletionPhase::Finalize:
        return "FINALIZE";
    }
    return nullptr;
}

}  // namespace
Result<nlohmann::json> deletionStatusJson(const AccountDeletionStatus& value, bool accepted) {
    auto start = formatUtcTimestamp(value.acceptedAt);
    auto update = formatUtcTimestamp(value.updatedAt);
    if (!start || !update || value.updatedAt < value.acceptedAt) return ErrorCode::InternalError;
    const auto* processing = std::get_if<ProcessingDeletion>(&value.progress);
    if (accepted &&
        (!processing || processing->phase != DeletionPhase::Transfers || value.updatedAt != value.acceptedAt))
        return ErrorCode::InternalError;
    const char* state;
    const char* phase;
    nlohmann::json reason = nullptr;
    if (processing) {
        state = "PROCESSING";
        phase = phaseName(processing->phase);
    } else if (const auto* blocked = std::get_if<BlockedDeletion>(&value.progress)) {
        state = "BLOCKED";
        phase = phaseName(blocked->phase);
        switch (blocked->reason) {
        case DeletionBlockReason::StorageUnavailable:
            reason = "STORAGE_UNAVAILABLE";
            break;
        case DeletionBlockReason::IntegrityError:
            reason = "INTEGRITY_ERROR";
            break;
        default:
            return ErrorCode::InternalError;
        }
    } else {
        state = "COMPLETED";
        phase = "DONE";
    }
    if (!phase) return ErrorCode::InternalError;
    return nlohmann::json{ { "user_id", value.userId.toString() },
                           { "state", state },
                           { "phase", phase },
                           { "reason", reason },
                           { "accepted_at", start.value() },
                           { "updated_at", update.value() } };
}
/// 将经过校验的任务描述封装为对应阶段的响应。
static Result<JsonResponse> statusResponse(const AccountDeletionStatus& value, RequestId id, bool accepted) {
    auto json = deletionStatusJson(value, accepted);
    if (!json) return json.error();
    return jsonResponse(accepted ? 202 : 200, accepted ? "Accepted" : "OK", id, json.value());
}

muduox::net::HttpRequestDecision accountDeletionDecision(const muduox::net::HttpRequest& request, RequestContext ctx,
                                                         std::optional<UserId> target, AuthenticationSource source,
                                                         AccountDeletionDispatcher& dispatcher,
                                                         const std::function<bool()>& ready) {
    using namespace muduox::net;
    auto reject = [&](ProtocolError e) { return HttpRequestDecision::respond(errorResponse(e, ctx.requestId).buffered(true)); };
    if (auto e = validateNoQuery(request.query())) return reject(*e);
    if (request.method() == HttpRequest::kGet) {
        if (!target) return reject(ProtocolError::InternalError);
        if (auto e = validateBodylessHeaders(request.headers())) return reject(*e);
        return HttpRequestDecision::streaming(makeIdentityStream<GetAccountDeletion, AccountDeletionStatus>(
            dispatcher, ctx, RequestBody::None,
            [user = *target](auto) -> Parsed<GetAccountDeletion> { return GetAccountDeletion{ user }; },
            [user = *target](const auto& value, RequestId id) -> Result<JsonResponse> {
                if (value.userId != user) return ErrorCode::InternalError;
                return statusResponse(value, id, false);
            },
            ready));
    }
    if (auto e = validateJsonContentHeaders(request.headers())) return reject(*e);
    auto parsed = parseAccountCondition(request.headers());
    if (auto* e = std::get_if<ProtocolError>(&parsed)) return reject(*e);
    return HttpRequestDecision::streaming(makeIdentityStream<RequestAccountDeletion, AccountDeletionStatus>(
        dispatcher, ctx, RequestBody::Json,
        [target, source, expected = std::get<AccountCondition>(std::move(parsed))](
            std::string_view body) -> Parsed<RequestAccountDeletion> {
            FlatJson json{ { "current_password" } };
            if (auto e = json.parse(body)) return *e;
            auto password = PasswordInput::parse(json[0].text);
            if (!password) return ProtocolError::InvalidArgument;
            RequestAccountDeletion command{ DeleteOwnAccount{}, expected, std::move(password).value(), source };
            if (target) command.scope = DeleteManagedAccount{ *target };
            return command;
        },
        [target, mode = ctx.credential.mode](const auto& value, RequestId id) -> Result<JsonResponse> {
            if (target && value.userId != *target) return ErrorCode::InternalError;
            auto result = statusResponse(value, id, true);
            // 只有本人注销已获确认才清除当前 Cookie，管理员代办不能使操作者退出。
            if (result && !target && mode == CredentialMode::Cookie)
                result.value().headers.addHeader("Set-Cookie", std::string(kClearSessionCookie));
            return result;
        },
        ready));
}
}  // namespace anof::http::internal
