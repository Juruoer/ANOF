#include <anof/infrastructure/persistence/sqlite/SqliteIdentitySql.h>
#include <anof/infrastructure/persistence/sqlite/SqliteValue.h>
#include <anof/infrastructure/persistence/sqlite/internal/HistoryDeletion.h>

namespace anof::infrastructure::sqlite {
namespace {
/// 按账户内的唯一键或上传标识取回证据。即使已经到期，也只在实际清除后允许重用。
Result<std::optional<UploadDeletion>> evidence(SqliteTransactionContext& ctx, UserId user, const std::string& key, bool byId) {
    auto q = detail::query(ctx, std::string("SELECT client_upload_id,upload_id,deleted_at,forget_after FROM upload_deletions WHERE user_id=?1 AND ") + (byId ? "upload_id=?2" : "client_upload_id=?2"), { user.toString(), key });
    if (!q) return q.error();
    auto row = q.value()->step();
    if (!row) return ctx.fail(row.error());
    if (!row.value()) return std::optional<UploadDeletion>{};
    auto client = readId<OperationId>(*q.value(), 0);
    auto id = readId<UploadId>(*q.value(), 1);
    auto deleted = readTime(*q.value(), 2);
    auto forget = readTime(*q.value(), 3);
    if (!client || !id || !deleted || !forget) return ctx.fail(ErrorCode::IntegrityError);
    return std::optional<UploadDeletion>{ { user, client.value(), id.value(), deleted.value(), forget.value() } };
}

/// 按上限探测，不把防重证据计入普通上传名额。
Result<bool> full(SqliteTransactionContext& ctx, std::size_t limit) {
    auto q = detail::query(ctx, "SELECT 1 FROM upload_deletions LIMIT 1 OFFSET ?1", { static_cast<std::int64_t>(limit - 1) });
    if (!q) return q.error();
    auto row = q.value()->step();
    if (!row) return ctx.fail(row.error());
    return row;
}
}  // namespace

Result<std::optional<UploadDeletion>> SqliteUploadRepository::deletionByKey(UserId user, OperationId key) {
    return evidence(context_, user, key.toString(), false);
}
Result<std::optional<UploadDeletion>> SqliteUploadRepository::deletionById(UserId user, UploadId id) {
    return evidence(context_, user, id.toString(), true);
}

Result<void> detail::deleteUploadHistory(SqliteTransactionContext& ctx, UserId user, UploadId id, RequestId request, UtcTime now,
                                         std::size_t limit) {
    if (!limit || limit > kMaxUploadDeletionEvidence) return ctx.fail(ErrorCode::InvalidArgument);
    SqliteUploadRepository uploads(ctx);
    auto previous = uploads.deletionById(user, id);
    if (!previous) return previous.error();
    if (previous.value()) return ctx.fail(ErrorCode::NotFound);
    auto record = uploads.find(id);
    if (!record) return record.error();
    if (!record.value() || record.value()->userId != user) return ctx.fail(ErrorCode::NotFound);
    auto deletion = UploadDeletion::from(*record.value(), now);
    if (!deletion) return ctx.fail(deletion.error());
    auto capacity = full(ctx, limit);
    if (!capacity) return capacity.error();
    if (capacity.value()) {
        auto pruned = uploads.pruneDeleted(now, PageSize::from(200).value());
        if (!pruned) return pruned.error();
        auto stillFull = full(ctx, limit);
        if (!stillFull) return stillFull.error();
        if (stillFull.value()) return ctx.fail(ErrorCode::Retryable);
    }
    const auto& d = deletion.value();
    const auto at = d.deletedAt.time_since_epoch().count();
    auto saved = one(ctx, write(ctx, "INSERT INTO upload_deletions(upload_id,user_id,client_upload_id,deleted_at,forget_after) VALUES(?1,?2,?3,?4,?5)",
                                { id.toString(), user.toString(), d.clientUploadId.toString(), at, d.forgetAfter.time_since_epoch().count() }));
    if (!saved) return saved;
    // 原代次仍是迟到清理回执的匹配条件。删除历史本身不改变文件、内容归属或预留。
    if (!record.value()->cleanupPending) {
        auto erased = one(ctx, write(ctx, "DELETE FROM uploads WHERE id=?1 AND cleanup_pending=0", { id.toString() }));
        if (!erased) return erased;
    }
    return one(ctx, write(ctx,
                          "INSERT INTO browse_audit_events(request_id,actor_id,upload_id,action,occurred_at) "
                          "VALUES(?1,?2,?3,'upload_history_deleted',?4)",
                          { request.toString(), user.toString(), id.toString(), at }));
}

Result<void> SqliteUploadRepository::deleteHistory(UserId user, UploadId id, RequestId request, UtcTime now) {
    return detail::deleteUploadHistory(context_, user, id, request, now, kMaxUploadDeletionEvidence);
}

Result<std::size_t> SqliteUploadRepository::pruneDeleted(UtcTime now, PageSize batch) {
    // 清理确认与移除残行同事务完成。仍有主行的键不能因时钟推进而解除。
    auto removed = detail::write(context_,
                                 "DELETE FROM upload_deletions WHERE upload_id IN (SELECT d.upload_id FROM upload_deletions d "
                                 "WHERE d.forget_after<=?1 AND NOT EXISTS(SELECT 1 FROM uploads WHERE id=d.upload_id) "
                                 "ORDER BY d.forget_after,d.upload_id LIMIT ?2)",
                                 { now.time_since_epoch().count(), batch.value() });
    if (!removed) return removed.error();
    return static_cast<std::size_t>(removed.value());
}

Result<std::size_t> SqliteUploadRepository::forgetDeletedByUser(UserId user, PageSize batch) {
    auto removed = detail::write(context_,
                                 "DELETE FROM upload_deletions WHERE upload_id IN (SELECT d.upload_id FROM upload_deletions d "
                                 "JOIN users a ON a.id=d.user_id WHERE a.id=?1 AND a.lifecycle=1 "
                                 "AND NOT EXISTS(SELECT 1 FROM uploads WHERE user_id=?1 AND (state<5 OR cleanup_pending=1)) "
                                 "ORDER BY d.upload_id LIMIT ?2)",
                                 { user.toString(), batch.value() });
    if (!removed) return removed.error();
    return static_cast<std::size_t>(removed.value());
}
}  // namespace anof::infrastructure::sqlite
