#include <anof/infrastructure/persistence/sqlite/SqliteIdentitySql.h>
#include <anof/infrastructure/persistence/sqlite/SqliteInviteRepository.h>
#include <anof/infrastructure/persistence/sqlite/SqliteValue.h>
#include <anof/infrastructure/persistence/sqlite/internal/InviteEvidence.h>

namespace anof::infrastructure::sqlite::detail {
Result<void> bindInviteKey(SqliteConnection& db, const InviteKeyId& id) {
    auto q = SqliteStatement::prepare(db, "INSERT INTO invite_key VALUES(1,?1)");
    if (!q) return q.error();
    auto bound = q.value()->bindBlob(1, id.bytes.data(), id.bytes.size());
    if (!bound) return bound.error();
    auto inserted = q.value()->step();
    if (!inserted) return inserted.error();
    return {};
}

// 仅用于独占实例或私有副本。每页结束读事务后逐条认证，明文不跨行存活。
Result<void> verifyInvites(SqliteConnection& db, const InviteProtection& key, const std::atomic<bool>* cancelled) {
    constexpr std::size_t batch = 64;
    std::string after;
    for (;;) {
        std::vector<InviteHistoryRecord> page;
        {
            bool active = false;
            SqliteTransactionContext tx(db, active);
            if (auto begun = tx.beginRead(); !begun) return begun.error();
            SqliteInviteRepository invites(tx);
            auto binding = invites.inviteKeyId();
            if (!binding || binding.value().bytes != key.keyId().bytes) return ErrorCode::IntegrityError;
            auto identity = query(tx, "SELECT instance_id FROM instance_settings WHERE singleton=1");
            if (!identity) return identity.error();
            auto row = identity.value()->step();
            if (!row || !row.value()) return ErrorCode::IntegrityError;
            auto instance = readId<InstanceId>(*identity.value(), 0);
            if (!instance || instance.value() != key.instance()) return ErrorCode::IntegrityError;
            auto ids = query(tx, "SELECT id FROM invites WHERE id>?1 ORDER BY id LIMIT ?2", { after, static_cast<std::int64_t>(batch) });
            if (!ids) return ids.error();
            for (;;) {
                if (cancelled && cancelled->load()) return ErrorCode::InvalidArgument;
                auto next = ids.value()->step();
                if (!next) return next.error();
                if (!next.value()) break;
                auto id = readId<InviteId>(*ids.value(), 0);
                if (!id) return id.error();
                auto record = invites.history(id.value());
                if (!record || !record.value()) return ErrorCode::IntegrityError;
                page.push_back(*record.value());
            }
        }
        for (const auto& record : page) {
            if (cancelled && cancelled->load()) return ErrorCode::InvalidArgument;
            auto sealed = std::get_if<SealedInvite>(&record.history);
            if (sealed && !key.open(record.info.id, *sealed, record.digest)) return ErrorCode::IntegrityError;
        }
        if (page.size() < batch) return {};
        after = page.back().info.id.toString();
    }
}
}  // namespace anof::infrastructure::sqlite::detail
