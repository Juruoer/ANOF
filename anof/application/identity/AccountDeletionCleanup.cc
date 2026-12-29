#include <anof/application/identity/AccountDeletionCleanup.h>
#include <anof/application/ports/HistoryDeletion.h>

namespace anof {
namespace {
/// 按任务版本只推进一个阶段或一批节点。阻塞任务本轮只恢复状态，下轮重读后再处理。
Result<void> advance(AccountDeletionStore& store, const AccountDeletionTask& task, UtcTime now, PageSize evidenceBatch) {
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
        case DeletionPhase::Transfers: {
            // 只有任务仍处于同一处理阶段时才可提前遗忘。每次只提交一批，下一轮重读任务。
            auto current = jobs.findTask(condition.user);
            if (!current) return current.error();
            if (!current.value() || current.value()->revision != task.revision) return ErrorCode::PreconditionFailed;
            const auto* phase = std::get_if<ProcessingDeletion>(&current.value()->status.progress);
            if (!phase || phase->phase != DeletionPhase::Transfers) return ErrorCode::PreconditionFailed;
            auto* history = dynamic_cast<UploadDeletionRepository*>(&tx.uploads());
            if (!history) return ErrorCode::InternalError;
            auto removed = history->forgetDeletedByUser(condition.user, evidenceBatch);
            if (!removed) return removed.error();
            if (removed.value()) return tx.commit();
        }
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
Result<void> advanceAccountDeletionBatch(AccountDeletionStore& store, const AccountDeletionTask& task, UtcTime now, Result<void> file,
                                         PageSize evidenceBatch) {
    auto result = file ? advance(store, task, now, evidenceBatch) : file;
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
