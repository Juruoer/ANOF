#include <anof/infrastructure/persistence/sqlite/internal/ActivityRead.h>
#include <anof/infrastructure/persistence/sqlite/internal/LoginOrigin.h>

#include <algorithm>
#include <type_traits>

namespace anof::infrastructure::sqlite::detail {
namespace {
using namespace activity;
using Source = ActivitySource;
using Type = ActivityType;
using Row = SqliteStatement;
/// 只拼接静态白名单表达式。登录来源不进入管理投影，内部操作不进入候选。
struct Stream {
    Source source;
    const char* table;
    const char* actor;
    const char* subject;
    const char* fields;
};
constexpr Stream streams[] = {
    { Source::Identity, "identity_audit_events", "actor_id", "subject_user_id", "" },
    { Source::Deletion, "deletion_audit_events", "CASE WHEN kind=0 THEN actor_id END", "user_id", "" },
    { Source::Policy, "transfer_policy_audit_events", "actor_id", "user_id", ",old_up,old_down,new_up,new_down" },
    { Source::Transfer, "transfer_audit_events", "actor_id", "NULL", ",old_budget,new_budget" },
    { Source::AccountLimit, "user_limit_audit_events", "NULL", "NULL", ",old_limit,new_limit" },
    { Source::Maintenance, "maintenance_audit_events", "NULL", "NULL", ",outcome" }
};
const char* predicate(Type type) {
    switch (type) {
    case Type::UserRegistered:
        return "action='user_registered'";
    case Type::UserEnabled:
        return "action='user_enabled'";
    case Type::UserDisabled:
        return "action='user_disabled'";
    case Type::AdministratorPasswordReset:
        return "action='administrator_password_reset'";
    case Type::PasswordChanged:
        return "action='password_changed'";
    case Type::DisplayNameChanged:
        return "action='display_name_changed'";
    case Type::LoginSucceeded:
        return "action='session_created'";
    case Type::LoginFailed:
        return "action='login_failed'";
    case Type::LoggedOut:
        return "action='session_revoked' AND revoke_kind=0";
    case Type::SessionRevoked:
        return "action='session_revoked' AND revoke_kind=1";
    case Type::OtherSessionsRevoked:
        return "action='session_revoked' AND revoke_kind=2";
    case Type::InviteCreated:
        return "action='invite_created'";
    case Type::InviteRevealed:
        return "action='invite_revealed'";
    case Type::InviteRevoked:
        return "action='invite_revoked'";
    case Type::InviteDeleted:
        return "action='invite_deleted'";
    case Type::PrivateQuotaChanged:
        return "action='quota_changed' AND quota_scope='space' AND subject_user_id IS NOT NULL";
    case Type::PublicQuotaChanged:
        return "action='quota_changed' AND quota_scope='space' AND subject_user_id IS NULL";
    case Type::ContributionQuotaChanged:
        return "action='quota_changed' AND quota_scope='contribution'";
    case Type::QuotaDefaultsChanged:
        return "action='quota_defaults_changed'";
    case Type::DeletionRequested:
    case Type::UploadLimitChanged:
    case Type::PlanStarted:
        return "kind=0";
    case Type::DeletionCompleted:
    case Type::RateDefaultsChanged:
    case Type::ActionPrepared:
        return "kind=1";
    case Type::RatesChanged:
    case Type::ActionApplied:
        return "kind=2";
    case Type::DownloadLimitChanged:
    case Type::ActionVerified:
        return "kind=3";
    case Type::PlanCompleted:
        return "kind=4";
    case Type::StorageBudgetChanged:
        return "kind=6";
    case Type::UserLimitChanged:
        return "1";
    }
    throw Error{ ErrorCode::IntegrityError };
}
/// 同一微秒的边界按来源编号分三种情况。游标不需要引用仍然存在的行。
std::unique_ptr<Row> selectStream(SqliteConnection& db, const Stream& stream, const ActivityQuery& q) {
    auto& b = q.binding;
    bool admin = b.scope == ActivityScope::Admin;
    if (b.related && stream.source >= Source::AccountLimit) return {};
    std::string cases, where;
    for (auto rule : kActivityRules) {
        if (rule.source != stream.source || !(admin ? rule.administrative : rule.personal) ||
            (b.type && rule.type != *b.type) || (b.category && rule.category != *b.category)) continue;
        auto condition = predicate(rule.type);
        cases += " WHEN " + std::string(condition) + " THEN " + std::to_string(static_cast<int>(rule.type));
        if (!where.empty()) where += " OR ";
        where += "(" + std::string(condition) + ")";
    }
    if (where.empty()) return {};
    std::string sql = "SELECT occurred_at,sequence,CASE" + cases + " END,";
    sql += admin ? std::string(stream.actor) + "," + stream.subject : "NULL,NULL";
    sql += stream.fields;
    if (stream.source == Source::Identity) {
        sql += ",old_bytes,old_nodes,new_bytes,new_nodes";
        sql += admin ? ",old_public_bytes,old_public_nodes,new_public_bytes,new_public_nodes,invite_id" : ",mode,CASE WHEN length(source_ip)=16 THEN source_ip END,client_name,platform,revoked_count,(SELECT lifecycle FROM users WHERE id=subject_user_id)";
    }
    sql += " FROM " + std::string(stream.table) + " WHERE (" + where + ") AND occurred_at>=?1 AND occurred_at<?2";
    if (!admin)
        sql += " AND " + std::string(stream.subject) + "=?3";
    else if (b.related)
        sql += " AND (" + std::string(stream.actor) + "=?3 OR " + stream.subject + "=?3)";
    if (q.after) {
        if (stream.source == q.after->source)
            sql += " AND (occurred_at,sequence)<(?4,?5)";
        else
            sql += stream.source < q.after->source ? " AND occurred_at<?4" : " AND occurred_at<=?4";
    }
    sql += " ORDER BY occurred_at DESC,sequence DESC LIMIT ?6";
    auto stmt = take(Row::prepare(db, sql));
    take(stmt->bindInt64(1, std::max(q.cutoff, b.from.value_or(UtcTime::min())).time_since_epoch().count()));
    take(stmt->bindInt64(2, b.to.value_or(UtcTime::max()).time_since_epoch().count()));
    if (!admin || b.related) take(stmt->bindText(3, admin ? b.related->toString() : b.target.value_or(b.viewer).toString()));
    if (q.after) {
        take(stmt->bindInt64(4, q.after->at.time_since_epoch().count()));
        if (stream.source == q.after->source) take(stmt->bindInt64(5, q.after->sequence.value()));
    }
    take(stmt->bindInt64(6, b.limit.value() + 1));
    return stmt;
}
template <class T>
std::optional<T> optionalQuantity(Row& r, int i) {
    if (take(r.isNull(i))) return {};
    return take(readQuantity<T>(r, i));
}
QuotaDelta quota(Row& r, int i) {
    return { take(readQuantity<ByteCount>(r, i)), take(readQuantity<NodeCount>(r, i + 1)) };
}
template <class Detail>
void setting(Row& r, Type type, Detail& detail) {
    switch (type) {
    case Type::PrivateQuotaChanged:
    case Type::ContributionQuotaChanged:
    case Type::PublicQuotaChanged: {
        auto before = quota(r, 5), after = quota(r, 7);
        ensure(before.bytes != after.bytes || before.nodes != after.nodes);
        detail = QuotaChangeDetail{ before, after };
    } break;
    case Type::UploadLimitChanged:
    case Type::DownloadLimitChanged: {
        int col = type == Type::UploadLimitChanged ? 5 : 6;
        auto other = col == 5 ? 6 : 5;
        ensure(take(r.isNull(other)) && take(r.isNull(other + 2)));
        auto before = optionalQuantity<TransferCount>(r, col), after = optionalQuantity<TransferCount>(r, col + 2);
        ensure(before != after);
        detail = ConcurrencyChangeDetail{ before, after };
        break;
    }
    case Type::RatesChanged:
    case Type::RateDefaultsChanged: {
        RateChangeDetail change{ { optionalQuantity<TransferRate>(r, 5), optionalQuantity<TransferRate>(r, 6) },
                                 { optionalQuantity<TransferRate>(r, 7), optionalQuantity<TransferRate>(r, 8) } };
        ensure(change.before.upload != change.after.upload || change.before.download != change.after.download);
        detail = change;
    } break;
    default:
        break;
    }
}
void decode(Row& r, SecurityEvent& e) {
    setting(r, e.type, e.details);
    if (e.type == Type::LoginSucceeded || e.type == Type::LoginFailed) {
        auto mode = take(r.integer(9)), lifecycle = take(r.integer(14));
        ensure((mode == 0 || mode == 1) && lifecycle >= 0 && lifecycle <= 2);
        LoginDetail login{ static_cast<CredentialMode>(mode), take(readOrigin(r, 10)) };
        if (lifecycle != 0) login.origin.reset();
        e.details = std::move(login);
    } else if (e.type == Type::LoggedOut || e.type == Type::SessionRevoked || e.type == Type::OtherSessionsRevoked) {
        auto n = take(readQuantity<SessionCount>(r, 13));
        ensure(n.value() > 0 && n.value() <= 128 && (e.type == Type::OtherSessionsRevoked || n.value() == 1));
        e.details = n;
    }
}
void decode(Row& r, AdminAuditEvent& e) {
    if (!take(r.isNull(3))) e.actorId = take(readId<UserId>(r, 3));
    if (!take(r.isNull(4))) e.subjectId = take(readId<UserId>(r, 4));
    if (e.type == Type::UserRegistered)
        e.actor = ActivityActor::Registration;
    else if (e.type == Type::DeletionCompleted)
        e.actor = ActivityActor::System;
    else if (e.type == Type::AdministratorPasswordReset || e.position.source >= Source::AccountLimit)
        e.actor = ActivityActor::LocalOperator;
    else
        e.actor = ActivityActor::User;
    ensure((e.actor == ActivityActor::User) == e.actorId.has_value());
    // 同时向个人开放的管理事实均有唯一目标，其余管理事实不含个人目标。
    for (auto rule : kActivityRules)
        if (rule.type == e.type) ensure(rule.personal == e.subjectId.has_value());
    setting(r, e.type, e.details);
    switch (e.type) {
    case Type::UserRegistered:
    case Type::InviteCreated:
    case Type::InviteRevoked:
    case Type::InviteDeleted:
    case Type::InviteRevealed:
        e.details = take(readId<InviteId>(r, 13));
        break;
    case Type::QuotaDefaultsChanged: {
        auto before = QuotaDefaults::from(quota(r, 5), quota(r, 9)), after = QuotaDefaults::from(quota(r, 7), quota(r, 11));
        ensure(before && after && !(before.value() == after.value()));
        e.details = SettingChange<QuotaDefaults>{ before.value(), after.value() };
        break;
    }
    case Type::UserLimitChanged:
        ensure(take(r.integer(5)) != take(r.integer(6)));
        e.details = SettingChange<UserLimit>{ take(readQuantity<UserLimit>(r, 5)), take(readQuantity<UserLimit>(r, 6)) };
        break;
    case Type::StorageBudgetChanged:
        ensure(take(r.integer(5)) != take(r.integer(6)));
        e.details = SettingChange<ByteCount>{ take(readQuantity<ByteCount>(r, 5)), take(readQuantity<ByteCount>(r, 6)) };
        break;
    default:
        if (e.position.source == Source::Maintenance) {
            auto outcome = take(r.integer(5));
            ensure(outcome >= 0 && outcome <= 2);
            e.details = static_cast<RepairOutcome>(outcome);
        }
    }
}
template <class Event>
Result<Page<Event, ActivityPosition>> readPage(SqliteTransactionContext& ctx, const ActivityQuery& q) {
    const auto& b = q.binding;
    if ((b.scope == ActivityScope::Admin) != std::is_same_v<Event, AdminAuditEvent> || !b.valid() ||
        (q.after && (!b.valid(q.after->source) || !b.includes(q.after->at, UtcTime::min())))) return ErrorCode::InvalidArgument;
    return bounded<Page<Event, ActivityPosition>>(ctx, q.budget, [&](auto consume) {
        Page<Event, ActivityPosition> page;
        for (const auto& stream : streams) {
            auto stmt = selectStream(ctx.connection(), stream, q);
            if (!stmt) continue;
            while (take(stmt->step())) {
                consume();
                Event event{};
                event.position = { take(readTime(*stmt, 0)), stream.source, take(readQuantity<ActivitySequence>(*stmt, 1)) };
                ensure(b.includes(event.position.at, q.cutoff));
                event.type = static_cast<Type>(take(stmt->integer(2)));
                decode(*stmt, event);
                page.items.push_back(std::move(event));
            }
        }
        auto limit = static_cast<std::size_t>(b.limit.value());
        std::sort(page.items.begin(), page.items.end(), [](auto& a, auto& other) { return a.position.precedes(other.position); });
        if (page.items.size() > limit) {
            page.items.resize(limit);
            page.next = page.items.back().position;
        }
        return page;
    });
}
}  // namespace
Result<Page<SecurityEvent, ActivityPosition>> securityEvents(SqliteTransactionContext& c, const ActivityQuery& q) { return readPage<SecurityEvent>(c, q); }
Result<Page<AdminAuditEvent, ActivityPosition>> auditEvents(SqliteTransactionContext& c, const ActivityQuery& q) { return readPage<AdminAuditEvent>(c, q); }
}  // namespace anof::infrastructure::sqlite::detail
