#include <anof/domain/identity/SessionSettings.h>
#include <anof/infrastructure/crypto/internal/RandomUuid.h>
#include <anof/infrastructure/persistence/sqlite/SqliteAuthorizationReader.h>
#include <anof/infrastructure/persistence/sqlite/SqliteIdentitySql.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSessionRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteValue.h>
#include <anof/infrastructure/persistence/sqlite/internal/LoginOrigin.h>
#include <sys/random.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <set>

namespace anof::infrastructure::sqlite {
Result<SessionCount> SqliteSessionRepository::countActive(UserId user, UtcTime now) {
    auto q = detail::query(
        context_,
        "SELECT count(*) FROM sessions s JOIN users u ON u.id=s.user_id WHERE s.user_id=?1 AND u.enabled=1 AND s.revoked=0 AND s.expires_at>?2 AND s.auth_epoch=u.auth_epoch",
        { user.toString(), now.time_since_epoch().count() });
    if (!q) return q.error();
    auto row = q.value()->step();
    if (!row) return context_.fail(row.error());
    if (!row.value()) return context_.fail(ErrorCode::IntegrityError);
    auto count = readQuantity<SessionCount>(*q.value(), 0);
    if (!count) return context_.fail(count.error());
    return count.value();
}

namespace {
/// 在调用者的快照中复用登录校验，禁止用其他账户的有效凭据管理指定用户。
Result<AuthEpoch> requireOwner(SqliteTransactionContext& context, UserId user, const SessionCredential& current, UtcTime now) {
    auto principal = SqliteAuthorizationReader(context).requireActiveSession(current, now);
    if (!principal) return principal.error();
    if (principal.value().userId != user) return context.fail(ErrorCode::Unauthenticated);
    return principal.value().authEpoch;
}
}  // namespace

Result<std::vector<ActiveSession>> SqliteSessionRepository::listActive(UserId user, const SessionCredential& current, UtcTime now) {
    auto epoch = requireOwner(context_, user, current, now);
    if (!epoch) return epoch.error();
    auto query = detail::query(context_,
                               "SELECT session_id,credential_mode,created_at,expires_at,token_hash=?4,"
                               "CASE WHEN length(source_ip)=16 THEN source_ip END,client_name,platform "
                               "FROM sessions WHERE user_id=?1 AND revoked=0 AND auth_epoch=?2 AND expires_at>?3 "
                               "LIMIT ?5",
                               { user.toString(), epoch.value().value(), now.time_since_epoch().count(),
                                 detail::BlobParameter{ current.digest.bytes().data(), current.digest.bytes().size() }, kSessionListLimit + 1 });
    if (!query) return query.error();
    auto& statement = *query.value();
    std::vector<ActiveSession> items;
    std::set<SessionId> seen;
    bool found = false;
    for (;;) {
        auto row = statement.step();
        if (!row) return context_.fail(row.error());
        if (!row.value()) break;
        auto id = readId<SessionId>(statement, 0);
        auto mode = statement.boundedTextView(1, 6);
        auto created = readTime(statement, 2);
        auto expires = readTime(statement, 3);
        auto self = readBoolean(statement, 4);
        if (items.size() >= kSessionListLimit || !id || !seen.insert(id.value()).second ||
            !mode || (mode.value() != "cookie" && mode.value() != "bearer") ||
            !created || !expires || created.value() >= expires.value() || !self || (found && self.value()))
            return context_.fail(ErrorCode::IntegrityError);

        auto saved = detail::readOrigin(statement, 5);
        if (!saved) return context_.fail(saved.error());

        found = found || self.value();
        items.push_back({ id.value(), mode.value() == "bearer" ? CredentialMode::Bearer : CredentialMode::Cookie,
                          created.value(), expires.value(), self.value(), std::move(saved).value() });
    }
    if (!found) return context_.fail(ErrorCode::IntegrityError);
    // 先按索引取至多上限加一行，再按展示顺序排序，避免对异常账户的全部记录排序。
    std::sort(items.begin(), items.end(), [](const ActiveSession& a, const ActiveSession& b) {
        return a.createdAt != b.createdAt ? a.createdAt > b.createdAt : a.id < b.id;
    });
    return items;
}

Result<void> SqliteSessionRepository::revokeOther(UserId user, const SessionCredential& current, SessionId target, UtcTime now) {
    auto epoch = requireOwner(context_, user, current, now);
    if (!epoch) return epoch.error();
    // 同一写事务内区分当前行与不可见目标，其他账户和失效登录均不返回标识。
    auto q = detail::query(context_, "SELECT session_id FROM sessions WHERE token_hash=?1",
                           { detail::BlobParameter{ current.digest.bytes().data(), current.digest.bytes().size() } });
    if (!q) return q.error();
    auto row = q.value()->step();
    if (!row) return context_.fail(row.error());
    if (!row.value()) return context_.fail(ErrorCode::IntegrityError);
    auto id = readId<SessionId>(*q.value(), 0);
    if (!id) return context_.fail(id.error());
    if (id.value() == target) return context_.fail(ErrorCode::InvalidArgument);
    q.value().reset();
    auto count = detail::write(context_,
                               "UPDATE sessions SET revoked=1 WHERE user_id=?1 AND revoked=0 AND auth_epoch=?2 AND expires_at>?3 AND session_id=?4",
                               { user.toString(), epoch.value().value(), now.time_since_epoch().count(), target.toString() });
    if (count && count.value() == 0) return context_.fail(ErrorCode::NotFound);
    return detail::one(context_, count);
}

Result<SessionCount> SqliteSessionRepository::revokeOthers(UserId user, const SessionCredential& current, UtcTime now) {
    auto epoch = requireOwner(context_, user, current, now);
    if (!epoch) return epoch.error();
    auto count = detail::write(context_,
                               "UPDATE sessions SET revoked=1 WHERE user_id=?1 AND revoked=0 AND auth_epoch=?2 AND expires_at>?3 AND token_hash<>?4",
                               { user.toString(), epoch.value().value(), now.time_since_epoch().count(),
                                 detail::BlobParameter{ current.digest.bytes().data(), current.digest.bytes().size() } });
    if (!count) return count.error();
    auto changed = SessionCount::from(count.value());
    if (!changed) return context_.fail(changed.error());
    return changed.value();
}

Result<void> SqliteSessionRepository::insert(const NewSession& s) {
    auto ready = context_.requireOpen();
    if (!ready) return ready.error();
    if ((s.mode != CredentialMode::Bearer && s.mode != CredentialMode::Cookie) || s.expiresAt <= s.createdAt)
        return context_.fail(ErrorCode::InvalidArgument);

    // 名额和密码快照由应用在同一写事务复核。公开标识独立取随机数。
    std::array<unsigned char, 16> bytes{};
    ssize_t size;
    do {
        size = ::getrandom(bytes.data(), bytes.size(), 0);
    } while (size < 0 && errno == EINTR);
    if (size != static_cast<ssize_t>(bytes.size())) return context_.fail(ErrorCode::InternalError);
    auto id = crypto::detail::uuidFromRandomBytes<SessionId>(bytes);
    if (!id) return context_.fail(id.error());
    auto count = detail::write(context_,
                               "INSERT INTO sessions(token_hash,user_id,auth_epoch,expires_at,revoked,created_at,credential_mode,session_id,source_ip,client_name,platform) "
                               "SELECT ?1,id,?3,?4,0,?5,?6,?7,?8,?9,?10 FROM users WHERE id=?2 AND enabled=1 AND auth_epoch=?3",
                               { detail::BlobParameter{ s.digest.bytes().data(), s.digest.bytes().size() }, s.userId.toString(), s.authEpoch.value(), s.expiresAt.time_since_epoch().count(), s.createdAt.time_since_epoch().count(), s.mode == CredentialMode::Bearer ? "bearer" : "cookie", id.value().toString(), detail::address(s.origin), detail::clientName(s.origin), detail::platform(s.origin) });
    if (!count) return count.error();
    if (count.value() == 0) return context_.fail(ErrorCode::PreconditionFailed);
    return detail::one(context_, count);
}

Result<bool> SqliteSessionRepository::revoke(const SessionCredential& credential, UserId user, UtcTime) {
    auto ready = context_.requireOpen();
    if (!ready) return ready.error();
    if (credential.mode != CredentialMode::Bearer && credential.mode != CredentialMode::Cookie) return context_.fail(ErrorCode::InvalidArgument);
    auto count = detail::write(
        context_, "UPDATE sessions SET revoked=1 WHERE token_hash=?1 AND user_id=?2 AND credential_mode=?3 AND revoked=0",
        { detail::BlobParameter{ credential.digest.bytes().data(), credential.digest.bytes().size() }, user.toString(),
          credential.mode == CredentialMode::Bearer ? "bearer" : "cookie" });
    if (!count) return count.error();
    if (count.value() > 1) return context_.fail(ErrorCode::IntegrityError);
    return count.value() == 1;
}

Result<SessionCount> SqliteSessionRepository::revokeAll(UserId user, UtcTime) {
    auto count = detail::write(context_, "UPDATE sessions SET revoked=1 WHERE user_id=?1 AND revoked=0", { user.toString() });
    if (!count) return count.error();
    auto value = SessionCount::from(count.value());
    if (!value) return context_.fail(value.error());
    return value.value();
}

Result<SessionCount> SqliteSessionRepository::eraseInactive(UtcTime now, PageSize size) {
    auto count = detail::write(
        context_,
        "DELETE FROM sessions WHERE token_hash IN (SELECT s.token_hash FROM sessions s JOIN users u ON u.id=s.user_id WHERE s.revoked=1 OR s.expires_at<=?1 OR s.auth_epoch<>u.auth_epoch ORDER BY s.expires_at,s.token_hash LIMIT ?2)",
        { now.time_since_epoch().count(), size.value() });
    if (!count) return count.error();
    auto value = SessionCount::from(count.value());
    if (!value) return context_.fail(value.error());
    return value.value();
}
}  // namespace anof::infrastructure::sqlite
