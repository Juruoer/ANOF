#include <anof/domain/drive/DirectoryPolicy.h>
#include <anof/domain/transfer/TransferPolicy.h>

#include <algorithm>

namespace anof {
Result<void> requireUploadCapacity(const UploadCounts& counts, const UploadCapacityLimits& limits) {
    if (counts.activeUser > counts.activeGlobal || counts.retainedUser > counts.retainedGlobal ||
        counts.activeUser > counts.retainedUser || counts.activeGlobal > counts.retainedGlobal)
        return ErrorCode::IntegrityError;
    const auto full = [](std::size_t count, auto limit) {
        return limit.value() != 0 && count >= static_cast<std::size_t>(limit.value());
    };
    // 同一次登记可能碰到多个上限。先报告活动任务限制，之后才是可由历史裁剪缓解的限制。
    if (full(counts.activeUser, limits.activeUser)) return ErrorCode::UserActiveUploadLimit;
    if (full(counts.activeGlobal, limits.activeInstance)) return ErrorCode::InstanceActiveUploadLimit;
    if (full(counts.retainedUser, limits.recordsUser)) return ErrorCode::UserUploadRecordLimit;
    if (full(counts.retainedGlobal, limits.recordsInstance)) return ErrorCode::InstanceUploadRecordLimit;
    return {};
}

namespace {
/// 在可表示的时间范围内按整天推算期限，拒绝可能回绕的时刻。
Result<UtcTime> addDays(UtcTime start, UploadDays days) {
    const auto duration = std::chrono::hours(24 * days.value());
    if (start > UtcTime::max() - duration) return ErrorCode::IntegrityError;
    return start + duration;
}
}  // namespace

Result<UploadDeadline> makeUploadDeadline(UtcTime created, const UploadLifetimePolicy& policy) {
    if (!policy.valid()) return ErrorCode::InvalidArgument;
    auto absolute = addDays(created, policy.lifetime);
    if (!absolute) return absolute.error();
    return UploadDeadline{ policy.idle, absolute.value() };
}

Result<UtcTime> uploadExpiry(UtcTime created, UtcTime progress, const UploadDeadline& deadline) {
    auto first = addDays(created, deadline.idle);
    if (!first || first.value() > deadline.absolute || progress < created) return ErrorCode::IntegrityError;
    auto idle = addDays(progress, deadline.idle);
    if (!idle) return idle.error();
    return std::min(idle.value(), deadline.absolute);
}

Result<UtcTime> earliestForgetTime(UtcTime terminal, UploadDays retention) {
    return addDays(terminal, retention);
}

Result<void> validateUploadDeadlines(const Upload& u) {
    if (!u.deadline || isTerminal(u.state) != u.terminalAt.has_value() ||
        u.terminalAt.has_value() != u.forgetAfter.has_value()) return ErrorCode::IntegrityError;
    // 损坏的时间戳可能跨越时钟两端，按无符号数求差以免有符号溢出。
    const auto validDays = [](UtcTime begin, UtcTime end) {
        constexpr std::uint64_t day = 86400000000ULL;
        const auto delta = static_cast<std::uint64_t>(end.time_since_epoch().count()) -
                           static_cast<std::uint64_t>(begin.time_since_epoch().count());
        return end > begin && delta % day == 0 && delta / day <= 3650;
    };
    if (!validDays(u.createdAt, u.deadline->absolute) ||
        (u.terminalAt && !validDays(*u.terminalAt, *u.forgetAfter))) return ErrorCode::IntegrityError;
    auto expiry = uploadExpiry(u.createdAt, u.lastProgressAt, *u.deadline);
    if (!expiry || expiry.value() != u.expiresAt) return ErrorCode::IntegrityError;
    return {};
}

bool isTerminal(UploadState s) noexcept {
    return s == UploadState::Completed || s == UploadState::Cancelled || s == UploadState::Expired || s == UploadState::Failed;
}
bool mayTransition(UploadState from, UploadState to) noexcept {
    if (from == to) return true;
    if (isTerminal(from)) return false;
    if (to == UploadState::Cancelled || to == UploadState::Failed) return true;
    // 提交阶段可能已经移动了文件。必须先确认发布结果，不能让到期清理直接接管。
    if (to == UploadState::Expired) return from != UploadState::Committing;
    switch (from) {
    case UploadState::Creating:
        return to == UploadState::Open;
    case UploadState::Open:
        return to == UploadState::Verifying;
    case UploadState::Verifying:
        return to == UploadState::Ready;
    case UploadState::Ready:
        return to == UploadState::Committing;
    case UploadState::Committing:
        return to == UploadState::Ready || to == UploadState::Completed;
    default:
        return false;
    }
}
Result<UtcTime> uploadExpiry(UtcTime created, UtcTime progress) {
    auto deadline = makeUploadDeadline(created, {});
    if (!deadline) return deadline.error();
    return uploadExpiry(created, progress, deadline.value());
}
Result<void> validateUpload(const Upload& u) {
    if (u.resultDeletedAt && (u.state != UploadState::Completed || !u.terminalAt ||
                              *u.resultDeletedAt < *u.terminalAt)) return ErrorCode::IntegrityError;
    switch (u.state) {
    case UploadState::Creating:
    case UploadState::Open:
    case UploadState::Verifying:
    case UploadState::Ready:
    case UploadState::Committing:
    case UploadState::Completed:
    case UploadState::Cancelled:
    case UploadState::Expired:
    case UploadState::Failed:
        break;
    default:
        return ErrorCode::IntegrityError;
    }
    if (u.location != StagingLocation::Temporary && u.location != StagingLocation::Object)
        return ErrorCode::IntegrityError;
    if (!validateUploadDeadlines(u) || !validateDirectoryName(u.original.target.name) ||
        !validateDirectoryName(u.target.name) || u.durableOffset.value() > u.original.length.value() ||
        isTerminal(u.state) != u.terminalAt.has_value() ||
        (u.terminalAt && *u.terminalAt < u.lastProgressAt)) return ErrorCode::IntegrityError;
    // 已经算出摘要、文件已经移到对象区和节点已经发布是三个不同的事实。
    // 恢复时可能只完成其中一部分，只有最后一步才能产生结果节点。
    const bool published = u.state == UploadState::Completed;
    const bool verified = u.state == UploadState::Ready || u.state == UploadState::Committing || published;
    if (published != u.resultNodeId.has_value() || (verified && !u.actualSha256) ||
        ((u.state == UploadState::Verifying || verified) && u.durableOffset.value() != u.original.length.value()) ||
        (u.state == UploadState::Creating && u.durableOffset.value() != 0) ||
        ((u.location == StagingLocation::Object || u.state == UploadState::Committing || published) && !u.pendingBlobId) ||
        (u.cleanupPending && (!isTerminal(u.state) || published)) ||
        (verified && u.original.expectedSha256 && u.actualSha256 != u.original.expectedSha256)) return ErrorCode::IntegrityError;
    if (((u.state == UploadState::Creating || u.state == UploadState::Open || u.state == UploadState::Verifying) &&
         (u.actualSha256 || u.pendingBlobId || u.location != StagingLocation::Temporary)) ||
        (published && (u.location != StagingLocation::Object || u.cancelRequested || u.lastError)) ||
        (u.state == UploadState::Creating && !(u.target == u.original.target))) return ErrorCode::IntegrityError;
    return {};
}
Result<void> validateUploadReplacement(const Upload& before, const Upload& after) {
    if (!validateUpload(before) || !validateUpload(after)) return ErrorCode::IntegrityError;
    if ((before.resultDeletedAt && before.resultDeletedAt != after.resultDeletedAt) ||
        (!before.resultDeletedAt && after.resultDeletedAt && before.state != UploadState::Completed))
        return ErrorCode::IntegrityError;
    // 登记时固定的期限随记录保存。重启后即使配置改变，也不能借一次续写延长旧任务的寿命。
    if (before.deadline.has_value() != after.deadline.has_value() ||
        (before.deadline && (before.deadline->absolute != after.deadline->absolute ||
                             before.deadline->idle != after.deadline->idle)) ||
        (before.forgetAfter && before.forgetAfter != after.forgetAfter)) return ErrorCode::IntegrityError;
    auto next = before.generation.add(1);
    if (!next || next.value() != after.generation || before.id != after.id || before.userId != after.userId ||
        before.clientUploadId != after.clientUploadId || !(before.original == after.original) ||
        before.createdAt != after.createdAt || after.lastProgressAt < before.lastProgressAt ||
        after.durableOffset.value() < before.durableOffset.value() ||
        (before.cancelRequested && !after.cancelRequested) || !mayTransition(before.state, after.state)) return ErrorCode::IntegrityError;
    // 候选对象和摘要一旦确定就不能替换，否则中断恢复可能把旧文件关联到不同的内容。
    if ((before.pendingBlobId && before.pendingBlobId != after.pendingBlobId) ||
        (before.actualSha256 && before.actualSha256 != after.actualSha256) ||
        (before.location == StagingLocation::Object && after.location != before.location)) return ErrorCode::IntegrityError;
    if (!isTerminal(before.state) && isTerminal(after.state) && after.state != UploadState::Completed && !after.cleanupPending)
        return ErrorCode::IntegrityError;
    // 续写只能推进已打开任务的偏移。改名和另选目标发生在请求完成或重试发布时，
    // 不能让追加数据的请求顺带改变发布位置。
    if ((after.durableOffset != before.durableOffset &&
         (before.state != UploadState::Open || after.state != UploadState::Open)) ||
        (!(before.target == after.target) &&
         !((before.state == UploadState::Open && after.state == UploadState::Verifying) ||
           (before.state == UploadState::Ready && (after.state == UploadState::Ready || after.state == UploadState::Committing)))))
        return ErrorCode::IntegrityError;
    // 终态仍允许确认清理或补记结果被删除，不能重写原来的完成事实或重新挂起清理。
    if (isTerminal(before.state) && (!(before.target == after.target) || before.resultNodeId != after.resultNodeId ||
                                     before.terminalAt != after.terminalAt || before.durableOffset != after.durableOffset ||
                                     before.lastProgressAt != after.lastProgressAt || before.lastError != after.lastError ||
                                     (!before.cleanupPending && after.cleanupPending))) return ErrorCode::IntegrityError;
    return {};
}
bool mayForgetUpload(const Upload& u, UtcTime now) noexcept {
    return isTerminal(u.state) && !u.cleanupPending && u.terminalAt && u.forgetAfter && now >= *u.forgetAfter;
}
}  // namespace anof
