#include <anof/infrastructure/persistence/sqlite/SqliteIdentityAuditRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteIdentitySql.h>
#include <anof/infrastructure/persistence/sqlite/internal/LoginOrigin.h>

#include <optional>
#include <string>
#include <type_traits>

namespace anof::infrastructure::sqlite {
Result<void> SqliteIdentityAuditRepository::append(const IdentityEvent& event) {
    auto ready = context_.requireOpen();
    if (!ready) return ready.error();
    const char* action = nullptr;
    std::optional<std::string> actor, subject, invite, instance, space, user, scope;
    // 绑定参数时访问器已返回，先保存标识字符串。事件未涉及的列保持为空。
    std::visit([&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, InstanceInitialized>) {
            action = "instance_initialized";
            subject = value.administrator.toString();
            instance = value.instance.toString();
        } else if constexpr (std::is_same_v<T, InviteCreated> || std::is_same_v<T, InviteRevoked>) {
            action = std::is_same_v<T, InviteCreated> ? "invite_created" : "invite_revoked";
            actor = value.actor.toString();
            invite = value.invite.toString();
        } else if constexpr (std::is_same_v<T, UserRegistered>) {
            action = "user_registered";
            subject = value.subject.toString();
            invite = value.invite.toString();
        } else if constexpr (std::is_same_v<T, UserEnabled> || std::is_same_v<T, UserDisabled>) {
            action = std::is_same_v<T, UserEnabled> ? "user_enabled" : "user_disabled";
            actor = value.actor.toString();
            subject = value.subject.toString();
        } else if constexpr (std::is_same_v<T, AdministratorPasswordReset>) {
            action = "administrator_password_reset";
            subject = value.subject.toString();
        } else if constexpr (std::is_same_v<T, QuotaDefaultsChanged>) {
            action = "quota_defaults_changed";
            actor = value.actor.toString();
            instance = value.instance.toString();
        } else if constexpr (std::is_same_v<T, QuotaChanged>) {
            action = "quota_changed";
            actor = value.actor.toString();
            std::visit([&](const auto& q) {
                space = q.spaceId.toString();
                if constexpr (std::is_same_v<std::decay_t<decltype(q)>, PublicContributionQuota>) {
                    scope = "contribution";
                    user = q.userId.toString();
                } else {
                    scope = "space";
                }
            },
                       value.scope);
        } else {
            if constexpr (std::is_same_v<T, SessionCreated>)
                action = "session_created";
            else if constexpr (std::is_same_v<T, SessionRevoked>)
                action = "session_revoked";
            else if constexpr (std::is_same_v<T, PasswordChanged>)
                action = "password_changed";
            else if constexpr (std::is_same_v<T, DisplayNameChanged>)
                action = "display_name_changed";
            actor = value.subject.toString();
            subject = value.subject.toString();
        }
    },
               event.action);
    auto parameter = [](const std::optional<std::string>& value) -> detail::Parameter {
        return value ? detail::Parameter(*value) : detail::Parameter(nullptr);
    };
    using P = detail::Parameter;
    if (!validActivityTime(event.occurredAt)) return context_.fail(ErrorCode::InvalidArgument);
    const LoginFact* login = nullptr;
    auto revoke = std::get_if<SessionRevoked>(&event.action);
    std::optional<QuotaChangeDetail> primary, contribution;
    if (auto session = std::get_if<SessionCreated>(&event.action)) {
        login = &session->login;
    }
    if (revoke && !revoke->count.value()) return {};
    if (auto delta = std::get_if<QuotaChanged>(&event.action)) {
        if (delta->subject) subject = delta->subject->toString();
        auto q = detail::query(context_, "SELECT 1 FROM spaces WHERE id=?1 AND ((?2='space' AND owner_id IS ?3) OR (?2='contribution' AND kind=1 AND ?3=?4))",
                               { *space, *scope, parameter(subject), parameter(user) });
        if (!q) return q.error();
        auto row = q.value()->step();
        if (!row || !row.value()) return context_.fail(ErrorCode::IntegrityError);
        primary = delta->limits;
        if (primary->before.bytes == primary->after.bytes && primary->before.nodes == primary->after.nodes) return {};
    }
    if (auto defaults = std::get_if<QuotaDefaultsChanged>(&event.action)) {
        const auto& limits = defaults->limits;
        if (limits.before == limits.after) return {};
        primary = QuotaChangeDetail{ limits.before.privateSpace(), limits.after.privateSpace() };
        contribution = QuotaChangeDetail{ limits.before.contribution(), limits.after.contribution() };
    }
    return detail::one(context_, detail::write(context_,
                                               "INSERT INTO identity_audit_events(actor_id,subject_user_id,invite_id,instance_id,space_id,user_id,quota_scope,request_id,action,occurred_at,"
                                               "mode,source_ip,client_name,platform,revoke_kind,revoked_count,old_bytes,old_nodes,new_bytes,new_nodes,old_public_bytes,old_public_nodes,new_public_bytes,new_public_nodes)"
                                               " VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,?17,?18,?19,?20,?21,?22,?23,?24)",
                                               { parameter(actor), parameter(subject), parameter(invite), parameter(instance), parameter(space), parameter(user), parameter(scope), event.requestId.toString(), action, event.occurredAt.time_since_epoch().count(),
                                                 login ? P(static_cast<std::int64_t>(login->mode)) : P(nullptr), login ? detail::address(login->origin) : P(nullptr),
                                                 login ? detail::clientName(login->origin) : P(nullptr), login ? detail::platform(login->origin) : P(nullptr),
                                                 revoke ? P(static_cast<std::int64_t>(revoke->kind)) : P(nullptr), revoke ? P(revoke->count.value()) : P(nullptr),
                                                 primary ? P(primary->before.bytes.value()) : P(nullptr), primary ? P(primary->before.nodes.value()) : P(nullptr),
                                                 primary ? P(primary->after.bytes.value()) : P(nullptr), primary ? P(primary->after.nodes.value()) : P(nullptr),
                                                 contribution ? P(contribution->before.bytes.value()) : P(nullptr), contribution ? P(contribution->before.nodes.value()) : P(nullptr),
                                                 contribution ? P(contribution->after.bytes.value()) : P(nullptr), contribution ? P(contribution->after.nodes.value()) : P(nullptr) }));
}
Result<bool> SqliteIdentityAuditRepository::appendIfCurrent(const FailedLoginSample& sample) {
    if (!validActivityTime(sample.occurredAt)) return context_.fail(ErrorCode::InvalidArgument);
    auto& login = sample.login;
    auto& expected = sample.expected;
    auto rows = detail::write(context_,
                              "INSERT INTO identity_audit_events(subject_user_id,request_id,action,occurred_at,mode,source_ip,client_name,platform) "
                              "SELECT id,?2,'login_failed',?3,?4,?5,?6,?7 FROM users WHERE id=?1 AND enabled=1 AND lifecycle=0 AND password_version=?8 AND auth_epoch=?9 AND revision=?10",
                              { sample.subject.toString(), sample.request.toString(), sample.occurredAt.time_since_epoch().count(), static_cast<std::int64_t>(login.mode),
                                detail::address(login.origin), detail::clientName(login.origin), detail::platform(login.origin),
                                expected.passwordVersion.value(), expected.authEpoch.value(), expected.userRevision.value() });
    if (!rows) return rows.error();
    return rows.value() == 1;
}
}  // namespace anof::infrastructure::sqlite
