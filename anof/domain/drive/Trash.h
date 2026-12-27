// 保存回收时的来源位置和保留期，供恢复与到期删除核对。

#pragma once
#include <anof/domain/drive/NodeDetails.h>
#include <anof/domain/drive/Quota.h>

#include <variant>

namespace anof {
/// 绑定活动节点及其预期版本。
struct NodeCondition {
    NodeId id;
    Revision revision;
};

/// 绑定回收记录及其预期版本。
struct TrashCondition {
    TrashId id;
    Revision revision;
};

/// 区分面向节点与回收记录的条件更新。
using DriveCondition = std::variant<NodeCondition, TrashCondition>;

/// 决定节点是否可以作为父目录或提供文件内容。
enum class NodeKind { Directory,
                      File };

/// 记录移除时的原位置、整棵子树的计量和恢复期限。
struct TrashEntry {
    TrashId id;
    SpaceId spaceId;
    NodeId rootNodeId;
    NodeId originalParentId;
    std::string originalName;
    NodeKind kind;
    UserId deletedBy;
    UtcTime deletedAt;
    UtcTime expiresAt;
    Revision revision;
    NodeCount nodeCount;
    ByteCount logicalBytes;
    std::optional<UserId> soleCreatorId;
};

/// 按到期时间和记录标识继续清理，避免跳过同一时刻到期的项目。
struct TrashExpiryPosition {
    UtcTime expiresAt;
    TrashId id;
};
inline constexpr std::int64_t kTrashRetentionSeconds = 30LL * 86400;

/// 检查回收记录的计量和时间关系。
Result<void> validateTrashEntry(const TrashEntry&);

/// 根据删除时刻计算保留期终点。
Result<UtcTime> trashExpiry(UtcTime deletedAt);

/// 判断记录是否已经达到清理时刻。
bool trashExpired(const TrashEntry&, UtcTime now) noexcept;
}  // namespace anof
