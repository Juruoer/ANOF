#include <anof/infrastructure/persistence/sqlite/SqliteIdentitySql.h>
#include <anof/infrastructure/persistence/sqlite/SqliteSchema.h>
#include <anof/infrastructure/persistence/sqlite/SqliteShares.h>
#include <anof/infrastructure/persistence/sqlite/SqliteValue.h>
#include <anof/infrastructure/persistence/sqlite/internal/ShareEvidence.h>
#include <anof/infrastructure/system/LinuxShareKeyStore.h>
namespace anof::infrastructure::sqlite::detail {
Result<void> bindShareKey(SqliteConnection& db, ShareKeyId id) {
    auto q = SqliteStatement::prepare(db, "INSERT INTO share_key VALUES(1,?1)");
    if (!q) return q.error();
    auto bound = q.value()->bindBlob(1, id.bytes.data(), id.bytes.size());
    if (!bound) return bound;
    auto r = q.value()->step();
    if (!r) return r.error();
    return {};
}
Result<void> verifyShares(SqliteConnection& db, const ShareProtection& key, PasswordHashLimits limits, const std::atomic<bool>* cancelled) {
    std::string cursor;
    for (;;) {
        std::vector<std::pair<ShareId, ShareCredentials>> page;
        std::size_t seen = 0;
        {
            bool active = false;
            SqliteTransactionContext tx(db, active);
            if (auto start = tx.beginRead(); !start) return start;
            ShareQueries<ShareReader> view(tx, limits);
            auto binding = view.shareKeyId();
            auto identity = query(tx, "SELECT instance_id FROM instance_settings WHERE singleton=1");
            if (!identity || !binding) return ErrorCode::IntegrityError;
            auto r = identity.value()->step();
            if (!r || !r.value()) return ErrorCode::IntegrityError;
            auto instance = readId<InstanceId>(*identity.value(), 0);
            if (!instance || !ShareBinding{ instance.value(), binding.value() }.matches(key)) return ErrorCode::IntegrityError;
            auto ids = query(tx, "SELECT id,origin FROM shares WHERE id>?1 ORDER BY id LIMIT 64", { cursor });
            if (!ids) return ids.error();
            for (;;) {
                if (cancelled && cancelled->load()) return ErrorCode::InvalidArgument;
                auto row = ids.value()->step();
                if (!row) return row.error();
                if (!row.value()) break;
                auto id = readId<ShareId>(*ids.value(), 0);
                auto origin = ids.value()->integer(1);
                if (!id || !origin || (origin.value() != 0 && origin.value() != 2)) return ErrorCode::IntegrityError;
                auto info = view.findShare(id.value());
                auto credentials = view.credentials(id.value());
                if (!info || !info.value() || !credentials) return ErrorCode::IntegrityError;
                auto& c = credentials.value();
                ShareEvidence evidence{ static_cast<ShareOrigin>(origin.value()), bool(c), bool(c), c && c->password.has_value() };
                if (!evidence.validFor(*info.value())) return ErrorCode::IntegrityError;
                if (c) page.emplace_back(id.value(), std::move(*c));
                cursor = id.value().toString();
                ++seen;
            }
        }
        for (auto& [id, c] : page) {
            if (cancelled && cancelled->load()) return ErrorCode::InvalidArgument;
            if (!key.reveal(id, c.sealed, c.digest)) return ErrorCode::IntegrityError;
        }
        if (seen < 64) return {};
    }
}
Result<void> verifyShareFile(SqliteConnection& db, const InstanceLease& lease, InstanceId instance, PasswordHashLimits limits, const std::atomic<bool>* cancelled) {
    auto keys = system::makeLinuxShareKeyStore();
    if (!keys) return keys.error();
    auto key = keys.value()->load(lease, instance);
    if (!key) return key.error();
    return verifyShares(db, *key.value(), limits, cancelled);
}
Result<void> restoreShares(SqliteTransactionContext& tx, UtcTime captured, UtcTime restored, const std::atomic<bool>& cancelled) {
    ShareQueries<ShareReader> view(tx, inspectionHashLimits);
    std::string cursor;
    for (;;) {
        // 先收完当前页再改行。不得依赖正在遍历的索引在写入后的游标位置。
        std::vector<ShareId> page;
        auto ids = query(tx, "SELECT id FROM shares WHERE id>?1 ORDER BY id LIMIT 64", { cursor });
        if (!ids) return ids.error();
        for (;;) {
            auto row = ids.value()->step();
            if (!row) return tx.fail(row.error());
            if (!row.value()) break;
            auto id = readId<ShareId>(*ids.value(), 0);
            if (!id) return tx.fail(id.error());
            page.push_back(id.value());
        }
        ids.value().reset();
        for (auto id : page) {
            if (cancelled.load()) return tx.fail(ErrorCode::InvalidArgument);
            auto info = view.findShare(id);
            if (!info || !info.value()) return tx.fail(ErrorCode::IntegrityError);
            auto credentials = view.credentials(id);
            ShareEvidence backup{ ShareOrigin::Backup, false, false, false };
            if (!credentials || credentials.value() || !backup.validFor(*info.value())) return tx.fail(ErrorCode::IntegrityError);
            auto history = restoreShareHistory(*info.value(), captured, restored);
            if (!history || !history.value().invalidation) return tx.fail(ErrorCode::IntegrityError);
            auto event = *history.value().invalidation;
            auto changed = one(tx, write(tx, "UPDATE shares SET origin=2,reason=?1,invalid_at=?2 WHERE id=?3 AND origin=1",
                                         { std::int64_t(event.reason), event.at.time_since_epoch().count(), id.toString() }));
            if (!changed) return changed;
        }
        if (page.size() < 64) return {};
        cursor = page.back().toString();
    }
}
}  // namespace anof::infrastructure::sqlite::detail
