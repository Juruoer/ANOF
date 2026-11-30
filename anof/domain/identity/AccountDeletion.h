#pragma once

#include <anof/core/Clock.h>
#include <anof/core/Id.h>
#include <anof/core/Quantity.h>

#include <variant>

namespace anof {
// 在册身份仍由 UserProfile.enabled 区分启用与禁用；历史身份无需构造虚假的资料或密码。
enum class AccountLifecycle { Registered, Deleting, Deleted };
enum class DeletionPhase { Transfers, PrivateTree, Finalize };
enum class DeletionBlockReason { StorageUnavailable, IntegrityError };
struct ProcessingDeletion {
    DeletionPhase phase;
};
struct BlockedDeletion {
    DeletionPhase phase;
    DeletionBlockReason reason;
};
struct CompletedDeletion {};
using DeletionProgress = std::variant<ProcessingDeletion, BlockedDeletion, CompletedDeletion>;

struct AccountDeletionStatus {
    UserId userId;
    DeletionProgress progress;
    UtcTime acceptedAt;
    UtcTime updatedAt;
};
// 持久任务独有数据，HTTP 只接收上面的快照。
struct AccountDeletionTask {
    AccountDeletionStatus status;
    UserId actor;
    RequestId request;
    Revision revision;
};
// 验证状态边，不判断文件责任或账目；这些前置条件由同一写事务复核。
Result<AccountDeletionTask> advanceDeletion(const AccountDeletionTask&, DeletionProgress, UtcTime observed);

struct DeletionCondition {
    UserId user;
    Revision revision;  // 任务版本，与账户资料的 revision 独立。
};
}  // namespace anof
