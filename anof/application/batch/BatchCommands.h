// 描述有界批次的目标、逐项结果和未执行原因。

#pragma once

#include <anof/application/identity/AccountCommands.h>
#include <anof/domain/drive/Trash.h>
#include <anof/domain/identity/DeletionListing.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <set>
#include <vector>

namespace anof {
inline constexpr std::size_t kBatchItemLimit = 100;
inline constexpr std::chrono::seconds kBatchExecutionBudget{ 5 };

/// 一组已检查数量和重复标识的目标，保持提交顺序。
template <typename Item>
class BatchItems {
public:
    /// ID 已规范化；一旦构造成功，可直接按原顺序执行。
    static Result<BatchItems> from(std::vector<Item> items) {
        if (items.empty() || items.size() > kBatchItemLimit) return ErrorCode::InvalidArgument;
        std::set<decltype(Item::id)> seen;
        for (const auto& item : items) {
            if (!seen.insert(item.id).second) return ErrorCode::InvalidArgument;
        }
        return BatchItems(std::move(items));
    }
    const std::vector<Item>& items() const noexcept { return items_; }

private:
    explicit BatchItems(std::vector<Item> items) : items_(std::move(items)) {}
    std::vector<Item> items_;
};

/// 将目标标识和读到的版本配对，每项单独检查。
template <typename Id, typename Condition>
struct ConditionalTarget {
    Id id;
    Condition expected;
};

/// 通过邀请标识定位批量隐藏或撤销的记录。
struct InviteTarget {
    InviteId id;
};

/// 逐账户附带更新条件的目标集合。
using UserTargets = BatchItems<ConditionalTarget<UserId, AccountCondition>>;

/// 逐节点附带版本的文件管理目标。
using NodeTargets = BatchItems<ConditionalTarget<NodeId, DriveCondition>>;

/// 按回收记录标识执行，不能使用原节点标识。
using TrashTargets = BatchItems<ConditionalTarget<TrashId, DriveCondition>>;

/// transport 保留一个副本；断连/超时只阻止下一项，已取得执行权的事务自行结束。
class BatchStopSignal {
public:
    /// 请求在批次边界停止，已经提交的项目不会回滚。
    void requestStop() const noexcept { requested_->store(true); }
    bool requested() const noexcept { return requested_->load(); }

private:
    std::shared_ptr<std::atomic<bool>> requested_ = std::make_shared<std::atomic<bool>>(false);
};

/// 逐项启动账户注销，复用本批的管理员验密结果。
struct DeleteUsersBatch {
    UserTargets targets;
    PasswordInput currentPassword;
    AuthenticationSource source;
    BatchStopSignal stop;
};

/// 逐账户禁用，保留先前已成功项。
struct DisableUsersBatch {
    UserTargets targets;
    BatchStopSignal stop;
};

/// 按邀请逐项隐藏历史，仍有效的邀请会被拒绝。
struct HideInvitesBatch {
    BatchItems<InviteTarget> targets;
    BatchStopSignal stop;
};

/// 逐项撤销邀请，保留可见的历史记录。
struct RevokeInvitesBatch {
    BatchItems<InviteTarget> targets;
    BatchStopSignal stop;
};

/// 将各节点移到同一父目录，分别返回执行结果。
struct MoveNodesBatch {
    NodeId parent;
    NodeTargets targets;
    BatchStopSignal stop;
};

/// 逐项把节点及其子树送入回收站。
struct TrashNodesBatch {
    NodeTargets targets;
    BatchStopSignal stop;
};

/// 逐项尝试恢复到原位置。
struct RestoreTrashBatch {
    TrashTargets targets;
    BatchStopSignal stop;
};

/// 逐项永久清除回收记录对应的子树。
struct PurgeTrashBatch {
    TrashTargets targets;
    BatchStopSignal stop;
};

/// 本项已明确失败，错误码可用于判断是否重试。
struct BatchRejected {
    ErrorCode code;
};

/// 本项的提交结果无法确认，不能把它当作失败直接重放。
struct BatchCommitUnknown {};

/// 批次提前结束的原因，传给所有未开始的项目。
enum class BatchStop { AuthorizationChanged,
                       BudgetExceeded,
                       ServiceUnavailable,
                       CommitUnknown };

/// 表示本项尚未尝试，原因沿用批次停止信号。
struct BatchUnexecuted {
    BatchStop reason;
};

/// 用原目标标识区分成功、明确拒绝、结果未知和未执行。
template <typename Id, typename Success = std::monostate>
struct BatchItemResult {
    Id id;
    std::variant<Success, BatchRejected, BatchCommitUnknown, BatchUnexecuted> outcome;
};

/// 按请求顺序返回每项结果，包括提前停止后尚未执行的项目。
template <typename Id, typename Success = std::monostate>
using BatchReply = std::vector<BatchItemResult<Id, Success>>;

/// 续页位置绑定实例、操作者、过滤条件及页大小。
struct DeletionListCursor {
    InstanceId instance;
    UserId actor;
    std::optional<DeletionState> state;
    PageSize size;
    DeletionPosition position;
};

/// 按可选状态分页读取注销任务。
struct ListDeletions {
    std::optional<DeletionState> state;
    PageSize size;
    std::optional<DeletionListCursor> after;
};

/// transport 已核验签名和集合种类；应用在已授权快照中复核游标与当前请求。
inline Result<std::optional<DeletionPosition>> deletionListAfter(const ListDeletions& command,
                                                                 InstanceId instance, UserId actor) {
    if (!command.after) return std::optional<DeletionPosition>{};
    const auto& cursor = *command.after;
    if (cursor.instance != instance || cursor.actor != actor || cursor.state != command.state || cursor.size != command.size)
        return ErrorCode::InvalidArgument;
    return std::optional<DeletionPosition>{ cursor.position };
}

/// 带下一页查询条件的注销任务列表。
using BoundDeletionPage = Page<DeletionListItem, DeletionListCursor>;
}  // namespace anof
