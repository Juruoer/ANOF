#include <anof/transport/http/internal/ActivityHandler.h>
#include <anof/transport/http/internal/CursorJson.h>
#include <muduox/net/http/HttpQueryParams.h>

#include <charconv>
#include <chrono>
#include <ctime>
#include <set>
#include <string>

namespace anof::http::internal {
std::string_view activityName(ActivityType value) {
    switch (value) {
    case ActivityType::UserRegistered:
        return "user_registered";
    case ActivityType::UserEnabled:
        return "user_enabled";
    case ActivityType::UserDisabled:
        return "user_disabled";
    case ActivityType::AdministratorPasswordReset:
        return "administrator_password_reset";
    case ActivityType::PasswordChanged:
        return "password_changed";
    case ActivityType::DisplayNameChanged:
        return "display_name_changed";
    case ActivityType::LoginSucceeded:
        return "login_succeeded";
    case ActivityType::LoginFailed:
        return "login_failed";
    case ActivityType::LoggedOut:
        return "logged_out";
    case ActivityType::SessionRevoked:
        return "session_revoked";
    case ActivityType::OtherSessionsRevoked:
        return "other_sessions_revoked";
    case ActivityType::InviteCreated:
        return "invite_created";
    case ActivityType::InviteRevealed:
        return "invite_revealed";
    case ActivityType::InviteRevoked:
        return "invite_revoked";
    case ActivityType::InviteDeleted:
        return "invite_deleted";
    case ActivityType::PrivateQuotaChanged:
        return "private_quota_changed";
    case ActivityType::ContributionQuotaChanged:
        return "contribution_quota_changed";
    case ActivityType::PublicQuotaChanged:
        return "public_quota_changed";
    case ActivityType::QuotaDefaultsChanged:
        return "quota_defaults_changed";
    case ActivityType::DeletionRequested:
        return "deletion_requested";
    case ActivityType::DeletionCompleted:
        return "deletion_completed";
    case ActivityType::UploadLimitChanged:
        return "upload_limit_changed";
    case ActivityType::RatesChanged:
        return "rates_changed";
    case ActivityType::DownloadLimitChanged:
        return "download_limit_changed";
    case ActivityType::RateDefaultsChanged:
        return "rate_defaults_changed";
    case ActivityType::StorageBudgetChanged:
        return "storage_budget_changed";
    case ActivityType::UserLimitChanged:
        return "user_limit_changed";
    case ActivityType::PlanStarted:
        return "plan_started";
    case ActivityType::ActionPrepared:
        return "action_prepared";
    case ActivityType::ActionApplied:
        return "action_applied";
    case ActivityType::ActionVerified:
        return "action_verified";
    case ActivityType::PlanCompleted:
        return "plan_completed";
    }
    return {};
}
std::string_view activityName(ActivityCategory value) {
    switch (value) {
    case ActivityCategory::Account:
        return "account";
    case ActivityCategory::Session:
        return "session";
    case ActivityCategory::Invitation:
        return "invitation";
    case ActivityCategory::Quota:
        return "quota";
    case ActivityCategory::Transfer:
        return "transfer";
    case ActivityCategory::Maintenance:
        return "maintenance";
    }
    return {};
}

namespace {
using Json = nlohmann::json;

/// 解析固定六位微秒的 UTC，反向格式化拒绝自动进位的无效公历日期。
std::optional<UtcTime> timestamp(std::string_view text) {
    if (text.size() != 27) return {};
    auto number = [&](std::size_t offset, std::size_t count) {
        int n = 0;
        for (char c : text.substr(offset, count)) {
            if (c < '0' || c > '9') return -1;
            n = n * 10 + (c - '0');
        }
        return n;
    };
    std::tm parts{};
    parts.tm_year = number(0, 4) - 1900;
    parts.tm_mon = number(5, 2) - 1;
    parts.tm_mday = number(8, 2);
    parts.tm_hour = number(11, 2);
    parts.tm_min = number(14, 2);
    parts.tm_sec = number(17, 2);
    UtcTime at = UtcTime{ std::chrono::seconds(timegm(&parts)) } + std::chrono::microseconds(number(20, 6));
    auto formatted = formatUtcTimestamp(at);
    if (!formatted || formatted.value() != text) return {};
    return at;
}

/// 查询和游标使用相同的筛选名称。可见性与分类组合在字段齐全后检查。
template <class Filter>
bool setFilter(Filter& f, std::string_view key, std::string_view value) {
    if (key == "from") return (f.from = timestamp(value)).has_value();
    if (key == "to") return (f.to = timestamp(value)).has_value();
    for (auto rule : kActivityRules) {
        if (key == "type" && value == activityName(rule.type)) {
            f.type = rule.type;
            return true;
        }
        if (key == "category" && value == activityName(rule.category)) {
            f.category = rule.category;
            return true;
        }
    }
    return false;
}

/// 签名载荷的 UUID 只能是规范小写文本。
template <class Id>
bool readId(const Json& value, std::optional<Id>& out) {
    if (value.is_null()) return true;
    if (!value.is_string()) return false;
    const auto& text = value.get_ref<const std::string&>();
    auto id = Id::parse(text);
    if (!id || id.value().toString() != text) return false;
    out = id.value();
    return true;
}

/// 从验签通过的同一份载荷恢复查询与位置。当前用户和实例仍由应用读取。
Result<ActivityCursor> decode(std::string_view token, const CursorAuthenticator& auth) {
    static const std::set<std::string> keys{ "v", "kind", "instance", "viewer", "scope", "target", "user_id",
                                             "category", "type", "from", "to", "limit", "at", "source", "sequence" };
    auto parsed = readCursor(token, auth, keys, 1);
    if (!parsed) return parsed.error();
    const auto& j = parsed.value();
    if (j["kind"] != "activity" || !j["sequence"].is_string() || !j["at"].is_string() ||
        !j["source"].is_number_unsigned() || j["source"] < 1 || j["source"] > 6 ||
        !j["limit"].is_number_unsigned() || j["limit"] < 1 || j["limit"] > 200)
        return ErrorCode::InvalidArgument;
    ActivityScope scope;
    if (j["scope"] == "self")
        scope = ActivityScope::Self;
    else if (j["scope"] == "member")
        scope = ActivityScope::Member;
    else if (j["scope"] == "admin")
        scope = ActivityScope::Admin;
    else
        return ErrorCode::InvalidArgument;
    std::optional<InstanceId> instance;
    std::optional<UserId> viewer;
    if (!readId(j["instance"], instance) || !instance || !readId(j["viewer"], viewer) || !viewer)
        return ErrorCode::InvalidArgument;
    ActivityBinding b{ *instance, *viewer, scope, {}, {}, {}, {}, {}, {} };
    if (!readId(j["target"], b.target) || !readId(j["user_id"], b.related)) return ErrorCode::InvalidArgument;
    for (auto key : { "category", "type", "from", "to" }) {
        const auto& field = j[key];
        if (!field.is_null() && (!field.is_string() || !setFilter(b, key, field.get_ref<const std::string&>())))
            return ErrorCode::InvalidArgument;
    }
    b.limit = PageSize::from(j["limit"].get<int>()).value();
    auto at = timestamp(j["at"].get_ref<const std::string&>());
    const auto& text = j["sequence"].get_ref<const std::string&>();
    std::int64_t n = 0;
    auto result = std::from_chars(text.data(), text.data() + text.size(), n);
    if (!at || result.ec != std::errc{} || n <= 0 || std::to_string(n) != text) return ErrorCode::InvalidArgument;
    ActivityCursor cursor{ b, { *at, static_cast<ActivitySource>(j["source"].get<int>()), ActivitySequence::from(n).value() } };
    if (!cursor.matches(b)) return ErrorCode::InvalidArgument;
    return cursor;
}
}  // namespace

Result<ActivityFilter> activityFilter(std::string_view query, ActivityScope scope, std::optional<UserId>& related,
                                      const CursorAuthenticator& auth) {
    related.reset();
    auto parsed = muduox::net::parseHttpQuery(query, muduox::net::HttpQueryMode::Percent, { 8192, 7, 4096 });
    auto* params = std::get_if<muduox::net::HttpQueryParams>(&parsed);
    if (!params) return ErrorCode::InvalidArgument;
    ActivityFilter f;
    std::set<std::string> seen;
    for (const auto& p : *params) {
        if (!p.hasEquals || p.value.empty() || !seen.emplace(p.name).second) return ErrorCode::InvalidArgument;
        if (p.name == "user_id" && scope == ActivityScope::Admin) {
            auto id = UserId::parse(p.value);
            if (!id) return ErrorCode::InvalidArgument;
            related = id.value();
        } else if (p.name == "limit") {
            unsigned n = 0;
            const auto* end = p.value.data() + p.value.size();
            auto read = std::from_chars(p.value.data(), end, n);
            auto limit = PageSize::from(n);
            if (read.ec != std::errc{} || read.ptr != end || !limit) return ErrorCode::InvalidArgument;
            f.limit = limit.value();
        } else if (p.name == "cursor") {
            auto cursor = decode(p.value, auth);
            if (!cursor) return cursor.error();
            f.cursor = cursor.value();
        } else if (!setFilter(f, p.name, p.value)) {
            return ErrorCode::InvalidArgument;
        }
    }
    if (f.from && f.to && *f.from >= *f.to) return ErrorCode::InvalidArgument;
    for (auto rule : kActivityRules) {
        if ((scope == ActivityScope::Admin ? rule.administrative : rule.personal) &&
            (!f.type || *f.type == rule.type) && (!f.category || *f.category == rule.category))
            return f;
    }
    return ErrorCode::InvalidArgument;
}

Result<std::string> activityToken(const ActivityCursor& cursor, const CursorAuthenticator& auth) {
    const auto& b = cursor.binding;
    if (!cursor.matches(b)) return ErrorCode::InternalError;
    const auto scope = b.scope == ActivityScope::Admin ? "admin" : b.scope == ActivityScope::Member ? "member"
                                                                                                    : "self";
    Json payload{ { "v", 1 },
                  { "kind", "activity" },
                  { "scope", scope },
                  { "instance", b.instance.toString() },
                  { "viewer", b.viewer.toString() },
                  { "target", b.target ? Json(b.target->toString()) : Json(nullptr) },
                  { "user_id", b.related ? Json(b.related->toString()) : Json(nullptr) },
                  { "category", b.category ? Json(activityName(*b.category)) : Json(nullptr) },
                  { "type", b.type ? Json(activityName(*b.type)) : Json(nullptr) },
                  { "from", b.from ? Json(formatUtcTimestamp(*b.from).value()) : Json(nullptr) },
                  { "to", b.to ? Json(formatUtcTimestamp(*b.to).value()) : Json(nullptr) },
                  { "limit", b.limit.value() },
                  { "at", formatUtcTimestamp(cursor.after.at).value() },
                  { "source", static_cast<int>(cursor.after.source) },
                  { "sequence", std::to_string(cursor.after.sequence.value()) } };
    return signCursor(payload, auth);
}
}  // namespace anof::http::internal
