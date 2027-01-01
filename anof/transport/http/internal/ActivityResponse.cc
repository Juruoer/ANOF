#include <anof/transport/http/IdentityResponse.h>
#include <anof/transport/http/internal/ActivityHandler.h>
#include <anof/transport/http/internal/IdentityJson.h>
#include <anof/transport/http/internal/JsonOutput.h>

#include <string>
#include <type_traits>
#include <utility>
#include <variant>

namespace anof::http::internal {
namespace {
using Json = nlohmann::json;
using Type = ActivityType;

/// 设置变化统一输出十进制字符串，缺省覆盖值保留继承语义。
template <class T>
Json setting(const T& n) {
    return std::to_string(n.value());
}
template <class T>
Json setting(const std::optional<T>& n) {
    return n ? setting(*n) : Json(nullptr);
}
Json setting(QuotaDelta value) {
    return { { "bytes", setting(value.bytes) }, { "nodes", setting(value.nodes) } };
}
Json setting(const QuotaDefaults& value) {
    return { { "private", setting(value.privateSpace()) }, { "contribution", setting(value.contribution()) } };
}
Json setting(const TransferRateOverrides& value) {
    return { { "upload", setting(value.upload) }, { "download", setting(value.download) } };
}

/// 按事件要求的类型提取前后值，禁止用其他变体填补缺失详情。
template <class Change, class Detail>
Result<Json> change(const Detail& detail) {
    const auto* value = std::get_if<Change>(&detail);
    if (!value) return ErrorCode::InternalError;
    return Json{ { "before", setting(value->before) }, { "after", setting(value->after) } };
}

/// 仅处理两个视角中同形的设置详情及无详情事件。
template <class Event>
Result<Json> commonDetails(const Event& event) {
    if (event.type == Type::PrivateQuotaChanged || event.type == Type::ContributionQuotaChanged ||
        event.type == Type::PublicQuotaChanged)
        return change<QuotaChangeDetail>(event.details);
    if (event.type == Type::UploadLimitChanged || event.type == Type::DownloadLimitChanged)
        return change<ConcurrencyChangeDetail>(event.details);
    if (event.type == Type::RatesChanged || event.type == Type::RateDefaultsChanged)
        return change<RateChangeDetail>(event.details);
    if (!std::holds_alternative<std::monostate>(event.details)) return ErrorCode::InternalError;
    return Json::object();
}

/// 个人注册不公开邀请标识。注销后由应用移除历史来源，仍保留登录模式。
Result<Json> details(const SecurityEvent& event) {
    if (event.type == Type::LoginSucceeded || event.type == Type::LoginFailed) {
        const auto* login = std::get_if<LoginDetail>(&event.details);
        if (!login || (login->mode != CredentialMode::Cookie && login->mode != CredentialMode::Bearer))
            return ErrorCode::InternalError;
        auto value = originJson(login->origin);
        if (!value) return value.error();
        value.value()["credential_mode"] = login->mode == CredentialMode::Cookie ? "cookie" : "bearer";
        return value;
    }
    if (event.type == Type::LoggedOut || event.type == Type::SessionRevoked || event.type == Type::OtherSessionsRevoked) {
        const auto* count = std::get_if<SessionCount>(&event.details);
        if (!count || count->value() < 1 || count->value() > kSessionListLimit ||
            (event.type != Type::OtherSessionsRevoked && count->value() != 1))
            return ErrorCode::InternalError;
        return Json{ { "count", count->value() } };
    }
    return commonDetails(event);
}

/// 管理事件仅可展示邀请 ID、设置变化或维护结论。
Result<Json> details(const AdminAuditEvent& event) {
    if (event.type == Type::UserRegistered || event.type == Type::InviteCreated || event.type == Type::InviteRevealed ||
        event.type == Type::InviteRevoked || event.type == Type::InviteDeleted) {
        const auto* id = std::get_if<InviteId>(&event.details);
        if (!id) return ErrorCode::InternalError;
        return Json{ { "invite_id", id->toString() } };
    }
    if (event.type == Type::QuotaDefaultsChanged) return change<SettingChange<QuotaDefaults>>(event.details);
    if (event.type == Type::UserLimitChanged) return change<SettingChange<UserLimit>>(event.details);
    if (event.type == Type::StorageBudgetChanged) return change<SettingChange<ByteCount>>(event.details);
    if (event.position.source == ActivitySource::Maintenance) {
        const auto* outcome = std::get_if<RepairOutcome>(&event.details);
        if (!outcome) return ErrorCode::InternalError;
        switch (*outcome) {
        case RepairOutcome::NotStarted:
            return Json{ { "outcome", "not_started" } };
        case RepairOutcome::Confirmed:
            return Json{ { "outcome", "confirmed" } };
        case RepairOutcome::Unknown:
            return Json{ { "outcome", "unknown" } };
        }
        return ErrorCode::InternalError;
    }
    return commonDetails(event);
}

/// 校验发起者类别和成员归属。注册、后台完成及本地操作没有交互账户。
const char* actorName(const AdminAuditEvent& event) {
    if ((event.actor == ActivityActor::User) != event.actorId.has_value()) return nullptr;
    if (event.type == Type::UserRegistered) return event.actor == ActivityActor::Registration ? "registration" : nullptr;
    if (event.type == Type::DeletionCompleted) return event.actor == ActivityActor::System ? "system" : nullptr;
    if (event.type == Type::AdministratorPasswordReset || event.position.source == ActivitySource::AccountLimit ||
        event.position.source == ActivitySource::Maintenance)
        return event.actor == ActivityActor::LocalOperator ? "local_operator" : nullptr;
    return event.actor == ActivityActor::User ? "user" : nullptr;
}

/// 只接受与请求视角、筛选条件和前一位置一致的页。签名内容由应用授权快照提供。
template <class Event>
Result<JsonResponse> pageResponse(const Page<Event, ActivityCursor>& page, const ActivityFilter& f, ActivityScope scope,
                                  std::optional<UserId> target, std::optional<UserId> related, RequestId id,
                                  const CursorAuthenticator& auth) {
    constexpr bool admin = std::is_same_v<Event, AdminAuditEvent>;
    const auto limit = static_cast<std::size_t>(f.limit.value());
    if (page.items.size() > limit || (page.next && page.items.size() != limit)) return ErrorCode::InternalError;
    Json items = Json::array();
    const ActivityPosition* previous = f.cursor ? &f.cursor->after : nullptr;
    for (const auto& item : page.items) {
        const auto& pos = item.position;
        const ActivityRule* rule = nullptr;
        for (const auto& candidate : kActivityRules)
            if (candidate.type == item.type) rule = &candidate;
        if (!rule || !(admin ? rule->administrative : rule->personal) || rule->source != pos.source ||
            (f.category && rule->category != f.category) || (f.type && item.type != f.type) ||
            (f.from && pos.at < *f.from) || (f.to && pos.at >= *f.to) || (previous && !previous->precedes(pos)))
            return ErrorCode::InternalError;
        previous = &pos;
        auto at = formatUtcTimestamp(pos.at);
        auto detail = details(item);
        if (!at || !detail) return ErrorCode::InternalError;
        Json row{ { "event_id", std::to_string(static_cast<int>(pos.source)) + "-" + std::to_string(pos.sequence.value()) },
                  { "occurred_at", at.value() },
                  { "category", activityName(rule->category) },
                  { "type", activityName(item.type) },
                  { "details", std::move(detail).value() } };
        if constexpr (admin) {
            const auto* actor = actorName(item);
            if (!actor || rule->personal != item.subjectId.has_value() ||
                (related && related != item.subjectId && related != item.actorId))
                return ErrorCode::InternalError;
            row["actor"] = actor;
            row["actor_id"] = item.actorId ? Json(item.actorId->toString()) : Json(nullptr);
            row["subject_id"] = item.subjectId ? Json(item.subjectId->toString()) : Json(nullptr);
        }
        items.push_back(std::move(row));
    }
    Json next = nullptr;
    if (page.next) {
        const auto& b = page.next->binding;
        const auto& after = page.next->after;
        if (!previous || previous->precedes(after) || after.precedes(*previous) || b.scope != scope ||
            b.target != target || b.related != related || b.type != f.type || b.category != f.category ||
            b.from != f.from || b.to != f.to || b.limit != f.limit || (f.cursor && !f.cursor->matches(b)))
            return ErrorCode::InternalError;
        auto token = activityToken(*page.next, auth);
        if (!token) return token.error();
        next = std::move(token).value();
    }
    return jsonResponse(200, "OK", id, { { "items", std::move(items) }, { "next_cursor", std::move(next) } },
                        kMaxIdentityResponseBytes);
}

/// 仅计树内文件、目录和逻辑原文字节。
Json usage(TreeUsage value) {
    return { { "files", setting(value.files) }, { "directories", setting(value.directories) }, { "logical_bytes", setting(value.logicalBytes) } };
}
}  // namespace

Result<JsonResponse> securityResponse(const SecurityEventPage& page, const SecurityEventsCommand& cmd, RequestId id,
                                      const CursorAuthenticator& auth) {
    return pageResponse(page, cmd.filter, cmd.target ? ActivityScope::Member : ActivityScope::Self, cmd.target, {}, id, auth);
}
Result<JsonResponse> auditResponse(const AdminAuditPage& page, const AuditEventsCommand& cmd, RequestId id,
                                   const CursorAuthenticator& auth) {
    return pageResponse(page, cmd.filter, ActivityScope::Admin, {}, cmd.related, id, auth);
}

Result<JsonResponse> statisticsResponse(const StorageComposition& value, RequestId id) {
    auto savings = value.savings();
    auto at = formatUtcTimestamp(value.sampledAt);
    if (!savings || !at) return ErrorCode::InternalError;
    const auto& content = value.content;
    const auto& gc = value.gc;
    return jsonResponse(200, "OK", id,
                        { { "sampled_at", at.value() },
                          { "live", usage(value.live) },
                          { "trash", usage(value.trash) },
                          { "unique_objects", setting(content.uniqueObjects) },
                          { "unique_bytes", setting(content.uniqueBytes) },
                          { "shared_objects", setting(content.sharedObjects) },
                          { "extra_references", setting(savings.value().extraReferences) },
                          { "saved_bytes", setting(savings.value().savedBytes) },
                          { "envelope_bytes", setting(content.envelopeBytes) },
                          { "index_bytes", setting(content.indexBytes) },
                          { "active_uploads", setting(value.uploads.active) },
                          { "confirmed_upload_bytes", setting(value.uploads.confirmed) },
                          { "unwritten_bytes", setting(value.uploads.unwritten) },
                          { "reserved_bytes", setting(value.ledger.reserved) },
                          { "retained_bytes", setting(value.ledger.retained) },
                          { "pending_objects", setting(gc.pendingObjects) },
                          { "pending_bytes", setting(gc.pendingBytes) },
                          { "unavailable_bytes", setting(gc.unavailableBytes) },
                          { "quarantined_bytes", setting(gc.quarantinedBytes) } });
}
}  // namespace anof::http::internal
