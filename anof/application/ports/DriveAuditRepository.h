// 在文件树变更和内容回收事务中记录操作者与操作结果。

#pragma once
#include <anof/core/Clock.h>
#include <anof/core/Id.h>

#include <optional>
#include <variant>
namespace anof {
/// 用节点标识关联改名前后的同一对象。
struct NodeRenamed {
    NodeId id;
};

/// 记录节点的原父目录和新父目录。
struct NodeMoved {
    NodeId id;
    NodeId from;
    NodeId to;
};

/// 记录复制后新文件与源节点的关系。
struct FileCopied {
    NodeId source;
    NodeId result;
};

/// 一次复制只记源根和目标根，不为每个子节点产生独立复制事件。
struct DirectoryCopied {
    NodeId source;
    NodeId result;
};

/// 关联回收记录与被移除的子树根。
struct TreeTrashed {
    TrashId id;
    NodeId root;
};

/// 记录哪个回收项重新挂回目录树。
struct TreeRestored {
    TrashId id;
    NodeId root;
};

/// 记录永久清除的回收项和子树根。
struct TreePurged {
    TrashId id;
    NodeId root;
};

/// 表示对象已进入删除阶段，磁盘清理尚待确认。
struct GcMarked {
    BlobId id;
};

/// 表示对象回收已完成，区别于先前的删除标记。
struct GcFinished {
    BlobId id;
};

/// 标明操作由后台维护发起，无需虚构账户。
struct MaintenanceActor {};

/// 区分用户操作和后台清理。
using DriveActor = std::variant<UserId, MaintenanceActor>;

/// 用互斥分支保留每种文件树或回收动作所需的标识。
using DriveAction = std::variant<NodeRenamed, NodeMoved, FileCopied, TreeTrashed, TreeRestored, TreePurged, GcMarked, GcFinished, DirectoryCopied>;

/// 将请求、观察时刻与实际发起者关联到同一次变更。
struct DriveEvent {
    RequestId requestId;
    UtcTime observedAt;
    DriveActor actor;
    DriveAction action;
};

/// 在文件树变更或回收事务内追加审计。
class DriveAuditRepository {
public:
    virtual ~DriveAuditRepository() = default;

    /// 将文件操作和发起者记录到当前事务，不单独提交。
    virtual Result<void> append(const DriveEvent&) = 0;
};
}  // namespace anof
