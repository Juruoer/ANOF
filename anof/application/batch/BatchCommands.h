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

template <typename Item>
class BatchItems {
public:
    // ID 已规范化；一旦构造成功，可直接按原顺序执行。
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

template <typename Id, typename Condition>
struct ConditionalTarget {
    Id id;
    Condition expected;
};
struct InviteTarget {
    InviteId id;
};
using UserTargets = BatchItems<ConditionalTarget<UserId, AccountCondition>>;
using NodeTargets = BatchItems<ConditionalTarget<NodeId, DriveCondition>>;
using TrashTargets = BatchItems<ConditionalTarget<TrashId, DriveCondition>>;

// transport 保留一个副本；断连/超时只阻止下一项，已取得执行权的事务自行结束。
class BatchStopSignal {
public:
    void requestStop() const noexcept { requested_->store(true); }
    bool requested() const noexcept { return requested_->load(); }

private:
    std::shared_ptr<std::atomic<bool>> requested_ = std::make_shared<std::atomic<bool>>(false);
};

struct DeleteUsersBatch {
    UserTargets targets;
    PasswordInput currentPassword;
    AuthenticationSource source;
    BatchStopSignal stop;
};
struct DisableUsersBatch {
    UserTargets targets;
    BatchStopSignal stop;
};
struct HideInvitesBatch {
    BatchItems<InviteTarget> targets;
    BatchStopSignal stop;
};
struct RevokeInvitesBatch {
    BatchItems<InviteTarget> targets;
    BatchStopSignal stop;
};
struct MoveNodesBatch {
    NodeId parent;
    NodeTargets targets;
    BatchStopSignal stop;
};
struct TrashNodesBatch {
    NodeTargets targets;
    BatchStopSignal stop;
};
struct RestoreTrashBatch {
    TrashTargets targets;
    BatchStopSignal stop;
};
struct PurgeTrashBatch {
    TrashTargets targets;
    BatchStopSignal stop;
};

struct BatchRejected {
    ErrorCode code;
};
struct BatchCommitUnknown {};
enum class BatchStop { AuthorizationChanged, BudgetExceeded, ServiceUnavailable, CommitUnknown };
struct BatchUnexecuted {
    BatchStop reason;
};
template <typename Id, typename Success = std::monostate>
struct BatchItemResult {
    Id id;
    std::variant<Success, BatchRejected, BatchCommitUnknown, BatchUnexecuted> outcome;
};
template <typename Id, typename Success = std::monostate>
using BatchReply = std::vector<BatchItemResult<Id, Success>>;

struct DeletionListCursor {
    InstanceId instance;
    UserId actor;
    std::optional<DeletionState> state;
    PageSize size;
    DeletionPosition position;
};
struct ListDeletions {
    std::optional<DeletionState> state;
    PageSize size;
    std::optional<DeletionListCursor> after;
};
// transport 已核验签名和集合种类；应用在已授权快照中复核游标与当前请求。
inline Result<std::optional<DeletionPosition>> deletionListAfter(const ListDeletions& command,
                                                                InstanceId instance, UserId actor) {
    if (!command.after) return std::optional<DeletionPosition>{};
    const auto& cursor = *command.after;
    if (cursor.instance != instance || cursor.actor != actor || cursor.state != command.state || cursor.size != command.size)
        return ErrorCode::InvalidArgument;
    return std::optional<DeletionPosition>{ cursor.position };
}
using BoundDeletionPage = Page<DeletionListItem, DeletionListCursor>;
}  // namespace anof
