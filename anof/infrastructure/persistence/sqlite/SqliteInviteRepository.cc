#include <anof/infrastructure/persistence/sqlite/SqliteIdentitySql.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInviteRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteValue.h>

#include <limits>

namespace anof::infrastructure::sqlite {
namespace {
constexpr const char* fields = "id,created_by,created_at,expires_at,max_uses,used_count,revoked_at";
/// 从数据库读取邀请资料，拒绝使用次数和有效期等字段互相冲突的记录。
Result<InviteInfo> decode(SqliteStatement& s) {
    auto id = readId<InviteId>(s, 0);
    auto creator = readId<UserId>(s, 1);
    auto created = readTime(s, 2);
    auto expires = readTime(s, 3);
    auto maximum = readQuantity<InviteUseLimit>(s, 4);
    auto used = readQuantity<InviteUseCount>(s, 5);
    auto null = s.isNull(6);
    if (!id || !creator || !created || !expires || !maximum || !used || !null || expires.value() <= created.value() ||
        used.value().value() > maximum.value().value())
        return ErrorCode::IntegrityError;
    const auto start = created.value().time_since_epoch().count();
    if (start <= std::numeric_limits<std::int64_t>::max() - 2592000000000LL &&
        expires.value().time_since_epoch().count() > start + 2592000000000LL)
        return ErrorCode::IntegrityError;
    std::optional<UtcTime> revoked;
    if (!null.value()) {
        auto time = readTime(s, 6);
        if (!time) return time.error();
        revoked = time.value();
    }
    return InviteInfo{ id.value(), creator.value(), created.value(), expires.value(), maximum.value(), used.value(), revoked };
}
}  // namespace

Result<std::optional<InviteInfo>> SqliteInviteRepository::find(InviteId id) {
    auto q = detail::query(context_, std::string("SELECT ") + fields + " FROM invites WHERE hidden_at IS NULL AND id=?1", { id.toString() });
    if (!q) return q.error();
    auto row = q.value()->step();
    if (!row) return context_.fail(row.error());
    if (!row.value()) return std::optional<InviteInfo>{};
    auto value = decode(*q.value());
    if (!value) return context_.fail(value.error());
    return std::optional<InviteInfo>{ value.value() };
}

Result<void> SqliteInviteRepository::insert(const NewInvite& invite) {
    auto ready = context_.requireOpen();
    if (!ready) return ready.error();
    const auto& i = invite.info;
    const auto start = i.createdAt.time_since_epoch().count();
    const auto expires = i.expiresAt.time_since_epoch().count();
    // 时长上限以微秒表示。起点离整数上界不足三十天时，任何可表示的更晚时间都在上限内。
    if (!invite.sealed || i.usedCount.value() != 0 || i.revokedAt || expires <= start ||
        (start <= std::numeric_limits<std::int64_t>::max() - 2592000000000LL && expires > start + 2592000000000LL))
        return context_.fail(ErrorCode::InvalidArgument);
    const auto& bytes = invite.sealed->bytes();
    return detail::one(context_, detail::write(context_,
                                               "INSERT INTO invites(id,token_hash,created_by,created_at,expires_at,max_uses,used_count,sealed_token) "
                                               "VALUES(?1,?2,?3,?4,?5,?6,0,?7)",
                                               { i.id.toString(), detail::BlobParameter{ invite.digest.bytes().data(), invite.digest.bytes().size() },
                                                 i.createdBy.toString(), start, expires, i.maxUses.value(), detail::BlobParameter{ bytes.data(), bytes.size() } }));
}

Result<InviteInfo> SqliteInviteRepository::consume(const InviteDigest& digest, UtcTime now) {
    auto q = detail::query(
        context_,
        std::string(
            "UPDATE invites SET used_count=used_count+1 WHERE hidden_at IS NULL AND token_hash=?1 AND revoked_at IS NULL AND expires_at>?2 AND used_count<max_uses RETURNING ") +
            fields,
        { detail::BlobParameter{ digest.bytes().data(), digest.bytes().size() }, now.time_since_epoch().count() });
    if (!q) return q.error();
    auto row = q.value()->step();
    if (!row) return context_.fail(row.error());
    if (!row.value()) return context_.fail(ErrorCode::InviteUnavailable);
    auto value = decode(*q.value());
    if (!value) return context_.fail(value.error());
    row = q.value()->step();
    if (!row) return context_.fail(row.error());
    if (row.value()) return context_.fail(ErrorCode::IntegrityError);
    return value.value();
}

Result<bool> SqliteInviteRepository::revoke(InviteId id, UtcTime now) {
    auto value = find(id);
    if (!value) return value.error();
    if (!value.value()) return context_.fail(ErrorCode::NotFound);
    if (value.value()->revokedAt) return false;
    now = nondecreasingEventTime(now, value.value()->createdAt, value.value()->createdAt);
    auto result = detail::one(
        context_,
        detail::write(context_, "UPDATE invites SET revoked_at=?1 WHERE hidden_at IS NULL AND id=?2 AND revoked_at IS NULL",
                      { now.time_since_epoch().count(), id.toString() }));
    if (!result) return result.error();
    return true;
}
Result<InviteKeyId> SqliteInviteRepository::inviteKeyId() {
    auto query = detail::query(context_, "SELECT key_id FROM invite_key");
    if (!query) return query.error();
    auto row = query.value()->step();
    if (!row || !row.value()) return context_.fail(ErrorCode::IntegrityError);
    auto bytes = query.value()->blob(0);
    InviteKeyId id{};
    row = query.value()->step();
    if (!bytes || bytes.value().size() != id.bytes.size() || !row || row.value()) return context_.fail(ErrorCode::IntegrityError);
    std::copy(bytes.value().begin(), bytes.value().end(), id.bytes.begin());
    return id;
}

Result<std::optional<InviteHistoryRecord>> SqliteInviteRepository::history(InviteId id) {
    auto query = detail::query(context_, std::string("SELECT ") + fields + ",token_hash,sealed_token,hidden_at FROM invites WHERE id=?1", { id.toString() });
    if (!query) return query.error();
    auto& s = *query.value();
    auto row = s.step();
    if (!row) return context_.fail(row.error());
    if (!row.value()) return std::optional<InviteHistoryRecord>{};
    auto info = decode(s);
    auto digest = s.blob(7);
    auto visible = s.isNull(9);
    InviteDigest::Bytes bytes{};
    if (!info || !digest || digest.value().size() != bytes.size() || !visible) return context_.fail(ErrorCode::IntegrityError);
    std::copy(digest.value().begin(), digest.value().end(), bytes.begin());
    if (visible.value()) {
        auto raw = s.blob(8);
        if (!raw) return context_.fail(ErrorCode::IntegrityError);
        auto sealed = SealedInvite::decode(raw.value().data(), raw.value().size());
        if (!sealed) return context_.fail(sealed.error());
        return std::optional<InviteHistoryRecord>{ { info.value(), InviteDigest(bytes), sealed.value() } };
    }
    // 隐藏记录仍保留使用历史，但必须已经清除密文，且在隐藏时刻已不可继续使用。
    auto hidden = readTime(s, 9);
    auto cleared = s.isNull(8);
    if (!hidden || !cleared || !cleared.value() || hidden.value() < info.value().createdAt ||
        (info.value().revokedAt && hidden.value() < *info.value().revokedAt) ||
        /// 把邀请状态映射为列表排序使用的稳定顺序。
        inviteStatusRank(info.value(), hidden.value()) == InviteStatusRank::Valid)
        return context_.fail(ErrorCode::IntegrityError);
    return std::optional<InviteHistoryRecord>{ { info.value(), InviteDigest(bytes), HiddenInvite{ hidden.value() } } };
}

Result<InviteHideResult> SqliteInviteRepository::hide(InviteId id, UtcTime now) {
    auto record = history(id);
    if (!record) return record.error();
    if (!record.value()) return context_.fail(ErrorCode::NotFound);
    auto decision = decideInviteHide(*record.value(), now);
    if (!decision) return context_.fail(decision.error());
    if (!decision.value().changed) return decision;
    auto updated = detail::one(context_, detail::write(context_,
                                                       "UPDATE invites SET sealed_token=NULL,hidden_at=?1 WHERE id=?2 AND hidden_at IS NULL "
                                                       "AND (revoked_at IS NOT NULL OR expires_at<=?3 OR used_count=max_uses)",
                                                       { decision.value().hiddenAt.time_since_epoch().count(), id.toString(), now.time_since_epoch().count() }));
    if (!updated) return updated.error();
    return decision;
}

Result<void> SqliteInviteRepository::appendAccess(const InviteAccessEvent& event) {
    const char* action = event.action == InviteAccessAction::Revealed ? "invite_revealed" : "invite_hidden";
    return detail::one(context_, detail::write(context_,
                                               "INSERT INTO identity_audit_events(actor_id,invite_id,request_id,action,occurred_at) VALUES(?1,?2,?3,?4,?5)",
                                               { event.actor.toString(), event.invite.toString(), event.request.toString(), action, event.occurredAt.time_since_epoch().count() }));
}
}  // namespace anof::infrastructure::sqlite
