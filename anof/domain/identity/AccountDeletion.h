// 描述账户注销任务的阶段、进度与清理完成的依据。

#pragma once

#include <anof/core/Clock.h>
#include <anof/core/Id.h>
#include <anof/core/Quantity.h>

#include <variant>

namespace anof {
/// 在册身份仍由 UserProfile.enabled 区分启用与禁用；历史身份无需构造虚假的资料或密码。
enum class AccountLifecycle { Registered,
                              Deleting,
                              Deleted };

/// 指出下次清理应从传输、私有目录树还是最终收尾继续。
enum class DeletionPhase { Transfers,
                           PrivateTree,
                           Finalize };

/// 区分存储暂不可用与需要核查的数据异常。
enum class DeletionBlockReason { StorageUnavailable,
                                 IntegrityError };

/// 记录当前正在推进的注销阶段。
struct ProcessingDeletion {
    DeletionPhase phase;
};

/// 保留阻塞时的阶段，恢复后仍可从该处继续。
struct BlockedDeletion {
    DeletionPhase phase;
    DeletionBlockReason reason;
};

/// 表示注销清理已经结束。
struct CompletedDeletion {};

/// 用互斥分支表示执行中、受阻和已完成。
using DeletionProgress = std::variant<ProcessingDeletion, BlockedDeletion, CompletedDeletion>;

/// 向调用者报告一次注销的当前进度。
struct AccountDeletionStatus {
    UserId userId;
    DeletionProgress progress;
    UtcTime acceptedAt;
    UtcTime updatedAt;
};

/// 保存后台继续注销所需的进度、申请来源和修订号。对外查询仅返回 status 中的进度信息。
struct AccountDeletionTask {
    AccountDeletionStatus status;
    UserId actor;
    RequestId request;
    Revision revision;
};

/// 依据清理进度计算注销任务的下一状态。
/// 验证状态边，不判断文件责任或账目；这些前置条件由同一写事务复核。
Result<AccountDeletionTask> advanceDeletion(const AccountDeletionTask&, DeletionProgress, UtcTime observed);

/// 用于核对注销任务的预期状态，防止旧工作覆盖新进度。
struct DeletionCondition {
    UserId user;
    Revision revision;  // 任务版本，与账户资料的 revision 独立。
};
}  // namespace anof
