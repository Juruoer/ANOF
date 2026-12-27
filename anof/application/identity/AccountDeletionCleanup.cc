#include <anof/application/identity/AccountDeletionCleanup.h>

namespace anof {
namespace {
/// 按任务版本只推进一个阶段或一批节点。阻塞任务本轮只恢复状态，下轮重读后再处理。
Result<void> advance(AccountDeletionStore& store, const AccountDeletionTask& task, UtcTime now) {
    auto opened = store.beginDeletionWrite();
    if (!opened) return opened.error();
    auto& tx = *opened.value();
    auto& jobs = tx.deletions();
    DeletionCondition condition{ task.status.userId, task.revision };
    Result<AccountDeletionTask> changed{ ErrorCode::PreconditionFailed };
    if (std::holds_alternative<BlockedDeletion>(task.status.progress)) {
        changed = jobs.resume(condition, now);
    } else if (auto* running = std::get_if<ProcessingDeletion>(&task.status.progress)) {
        switch (running->phase) {
        case DeletionPhase::Transfers:
            changed = jobs.finishTransfers(condition, now);
            break;
        case DeletionPhase::PrivateTree:
            changed = jobs.purgePrivateBatch(condition, now);
            break;
        case DeletionPhase::Finalize:
            changed = jobs.finalize(condition, now);
            break;
        }
    }
    if (!changed) return changed.error();
    return tx.commit();
}
}  // namespace
Result<void> advanceAccountDeletionBatch(AccountDeletionStore& store, const AccountDeletionTask& task, UtcTime now, Result<void> file) {
    auto result = file ? advance(store, task, now) : file;
    if (result) return {};
    const auto error = result.error().code;
    // 并发推进或上次提交结果不明时，手里的版本可能已过期。交给下一轮重读，避免误记为阻塞。
    if (error == ErrorCode::UploadBusy || error == ErrorCode::PreconditionFailed || error == ErrorCode::Conflict ||
        error == ErrorCode::CommitOutcomeUnknown || std::holds_alternative<BlockedDeletion>(task.status.progress)) return result;
    auto opened = store.beginDeletionWrite();
    if (!opened) return opened.error();
    const auto reason = error == ErrorCode::StorageFull || error == ErrorCode::Retryable
                            ? DeletionBlockReason::StorageUnavailable
                            : DeletionBlockReason::IntegrityError;
    auto blocked = opened.value()->deletions().block({ task.status.userId, task.revision }, reason, now);
    if (!blocked) return blocked.error();
    auto committed = opened.value()->commit();
    return committed ? result : committed;
}
}  // namespace anof
