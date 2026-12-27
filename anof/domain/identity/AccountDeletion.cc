#include <anof/domain/identity/AccountDeletion.h>

namespace anof {
namespace {
/// 检查注销阶段能否衔接，阻塞解除时只能回到原阶段，不能跳过未完成的责任。
bool canAdvance(const DeletionProgress& current, const DeletionProgress& next) {
    const auto* running = std::get_if<ProcessingDeletion>(&current);
    const auto* resumed = std::get_if<ProcessingDeletion>(&next);
    if (const auto* blocked = std::get_if<BlockedDeletion>(&current))
        return resumed && resumed->phase == blocked->phase;
    if (!running) return false;
    if (const auto* blocked = std::get_if<BlockedDeletion>(&next))
        return blocked->phase == running->phase;
    if (!resumed) return running->phase == DeletionPhase::Finalize;
    if (running->phase == DeletionPhase::Transfers) return resumed->phase == DeletionPhase::PrivateTree;
    // 活动树可能跨批提交，每个已提交批次都推进任务版本。
    return running->phase == DeletionPhase::PrivateTree &&
           (resumed->phase == DeletionPhase::PrivateTree || resumed->phase == DeletionPhase::Finalize);
}
}  // namespace

Result<AccountDeletionTask> advanceDeletion(const AccountDeletionTask& current, DeletionProgress next, UtcTime observed) {
    if (current.status.updatedAt < current.status.acceptedAt) return ErrorCode::IntegrityError;
    if (!canAdvance(current.status.progress, next)) return ErrorCode::PreconditionFailed;
    auto revision = current.revision.add(1);
    if (!revision) return revision.error();
    auto task = current;
    task.status.progress = next;
    task.status.updatedAt = nondecreasingEventTime(observed, current.status.acceptedAt, current.status.updatedAt);
    task.revision = revision.value();
    return task;
}
}  // namespace anof
